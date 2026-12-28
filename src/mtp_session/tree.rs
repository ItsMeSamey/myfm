//! Bounded, session-local tree operations. A confirmed delete plan is a
//! snapshot of exact objects, not authorization to recursively delete an
//! arbitrary association. MTP has no transactional delete-if-empty primitive;
//! external mutations can still race the final device request.
use super::*;
use std::{collections::HashSet, ops::Range, os::fd::AsRawFd};

const MAX_NODES: usize = 100_000;
const MAX_NAMES: usize = 16 * 1024 * 1024;
const MAX_DEPTH: usize = 128;
type Failure = (u32, String);
type Result<T> = std::result::Result<T, Failure>;

#[derive(Default)]
struct Counts {
    files: u64,
    folders: u64,
    bytes: u64,
    unknown: u64,
}
impl Counts {
    fn add(&mut self, folder: bool, size: u64, unknown: bool) -> Result<()> {
        if folder {
            self.folders += 1;
        } else {
            self.files += 1;
            if unknown {
                self.unknown += 1;
            } else {
                self.bytes = self
                    .bytes
                    .checked_add(size)
                    .ok_or_else(|| rejected("Tree byte size exceeds supported accounting range"))?;
            }
        }
        Ok(())
    }
    fn total(&self) -> u64 {
        self.files + self.folders
    }
    fn json(&self) -> Value {
        serde_json::json!({"files": self.files, "folders": self.folders,
            "bytes": self.bytes, "unknownSizes": self.unknown})
    }
    fn partial(&self, (status, reason): Failure) -> Failure {
        (
            status,
            format!(
                "MTP tree operation stopped after the device acknowledged {} files and {} folders ({} known bytes). The last requested operation may have changed the device; refresh before retrying. {reason}",
                self.files, self.folders, self.bytes
            ),
        )
    }
}
fn cancelled() -> Result<()> {
    if unsafe { mtp_session_cancelled() } != 0 {
        Err((
            LOST,
            "MTP device session cancelled; reopen from the device root".into(),
        ))
    } else {
        Ok(())
    }
}
fn report(progress: &mut Option<&mut Progress<'_>>, count: u64, total: u64) -> Result<()> {
    cancelled()?;
    if let Some(p) = progress.as_deref_mut() {
        if progress_emit((p as *mut Progress<'_>).cast(), count, total) != 0 {
            return Err((LOST, "MTP progress receiver disconnected".into()));
        }
    }
    Ok(())
}
fn placeholder_size(size: u64) -> bool {
    size == 0 || size == u32::MAX as u64 || size == u64::MAX
}
fn strict_listing(device: &Device, storage: u32, parent: u32) -> Result<Rows> {
    cancelled()?;
    let mut rows = device.request(storage, parent, 6, -1, None, 0)?;
    if rows.entries.len() > MAX_NODES || rows.names.len() > MAX_NAMES {
        return Err(rejected(
            "MTP tree directory exceeds the bounded object limit",
        ));
    }
    rows.entries.sort_unstable_by_key(|e| e.reserved);
    if rows.entries.first().is_some_and(|e| e.reserved == 0)
        || rows.entries.last().is_some_and(|e| e.reserved == ROOT)
        || rows
            .entries
            .windows(2)
            .any(|w| w[0].reserved == w[1].reserved)
    {
        return Err(rejected(
            "MTP tree contains duplicate or invalid object handles",
        ));
    }
    Ok(rows)
}
fn receipt_at(rows: &Rows, storage: u32, parent: u32, e: &Entry) -> Result<Receipt> {
    let name = rows.name(e);
    if name.len() > MAX_NAME {
        return Err(rejected(
            "MTP tree filename exceeds the bounded receipt limit",
        ));
    }
    Ok(Receipt {
        storage,
        parent,
        id: e.reserved,
        size: e.size,
        mtime: e.mtime,
        folder: e.flags & 1 != 0,
        name: name.to_vec(),
    })
}
fn receipt_matches(rows: &Rows, e: &Entry, r: &Receipt) -> bool {
    e.reserved == r.id
        && e.size == r.size
        && e.mtime == r.mtime
        && (e.flags & 1 != 0) == r.folder
        && rows.name(e) == r.name.as_slice()
}
fn same_folder_identity(a: &Receipt, b: &Receipt) -> bool {
    a.folder
        && b.folder
        && a.storage == b.storage
        && a.parent == b.parent
        && a.id == b.id
        && a.name == b.name
}
fn parent_receipt(
    device: &Device,
    r: &Receipt,
    allow_own_child_changes: bool,
    denied: u32,
) -> Result<Receipt> {
    cancelled()?;
    let rows = device.request_checked(r.storage, r.id, 7, -1, None, 0, r.parent, None, None)?;
    let e = rows
        .entries
        .first()
        .filter(|e| rows.entries.len() == 1 && e.reserved == r.id)
        .ok_or_else(|| rejected("MTP tree object disappeared from its parent"))?;
    if e.flags & denied != 0 {
        return Err(rejected("MTP storage does not permit this tree operation"));
    }
    let current = receipt_at(&rows, r.storage, r.parent, e)?;
    if if allow_own_child_changes {
        !same_folder_identity(r, &current)
    } else {
        r != &current
    } {
        return Err(rejected(
            "MTP tree object changed identity; refresh and plan again",
        ));
    }
    Ok(current)
}
fn check_names(rows: &Rows) -> Result<()> {
    let mut names = HashSet::new();
    names
        .try_reserve(rows.entries.len())
        .map_err(|_| rejected("MTP tree name verification exceeds capacity"))?;
    for e in &rows.entries {
        let name = std::str::from_utf8(rows.name(e))
            .map_err(|_| rejected("MTP tree contains an invalid filename"))?;
        if !names.insert(name.to_lowercase()) {
            return Err(rejected(
                "MTP tree contains ambiguous case-insensitive filenames",
            ));
        }
    }
    Ok(())
}
fn bound(names: &mut usize, name_len: usize, count: usize, depth: usize) -> Result<()> {
    if count >= MAX_NODES || depth > MAX_DEPTH || name_len > MAX_NAMES.saturating_sub(*names) {
        return Err(rejected(
            "Tree exceeds object, depth, or filename memory limit",
        ));
    }
    *names += name_len;
    Ok(())
}

// Read-only, incremental metadata walk. This is deliberately not a delete
// plan and never touches Admission's foreground listing or object tickets.
// One request visits one folder (exact identity proof + strict listing),
// then yields to the transport owner before another branch may be issued.
pub(super) struct PropertiesWalk {
    token:u64,
    storage:u32,
    root:u32,
    pending:Vec<(Receipt,usize)>,
    pending_names:usize,
    seen:HashSet<u32>,
    observed:usize,
    apparent:u64,
    items:u64,
    unknown:u64,
    skipped:u64,
    limited:bool,
}
impl PropertiesWalk {
    pub(super) fn new(root:Receipt,token:u64)->Result<Self> {
        if !root.folder {return Err(rejected("Device contents calculation requires a folder"));}
        let mut seen=HashSet::new();seen.insert(root.id);
        Ok(Self{token,storage:root.storage,root:root.id,pending_names:root.name.len(),
            pending:vec![(root,0)],seen,observed:0,apparent:0,items:0,unknown:0,skipped:0,limited:false})
    }
    pub(super) fn matches(&self,ids:&[u32],token:u64)->bool {
        token==self.token&&ids.len()==4&&ids[2]==self.storage&&ids[3]==self.root
    }
    pub(super) fn storage(&self)->u32 {self.storage}
    pub(super) fn done(&self)->bool {self.pending.is_empty()}
    pub(super) fn summary(&self)->Value {
        serde_json::json!({"version":1,"token":self.token.to_string(),"apparent":self.apparent.to_string(),
            "items":self.items,"unknown":self.unknown,"skipped":self.skipped,"limited":self.limited,
            "done":self.done(),"complete":self.done()&&self.unknown==0&&self.skipped==0&&!self.limited})
    }
    fn stop_at_limit(&mut self) {
        self.limited=true;self.pending.clear();self.pending_names=0;
    }
    fn add_children(&mut self,folder:&Receipt,depth:usize,rows:&Rows) {
        for e in &rows.entries {
            if self.observed>=MAX_NODES || self.seen.len()>=MAX_NODES || self.seen.try_reserve(1).is_err() {
                self.stop_at_limit();break;
            }
            self.observed+=1;
            // Device aliases/cycles cannot inflate totals or recurse into
            // a previously visited handle. The result remains incomplete.
            if e.reserved==0||e.reserved==ROOT||!self.seen.insert(e.reserved) {
                self.skipped+=1;continue;
            }
            self.items+=1;
            if e.flags&1!=0 {
                let len=rows.name(e).len();
                if depth>=MAX_DEPTH||len>MAX_NAME||len>MAX_NAMES.saturating_sub(self.pending_names)
                    ||self.pending.try_reserve(1).is_err() {
                    self.skipped+=1;self.limited=true;continue;
                }
                match receipt_at(rows,folder.storage,folder.id,e) {
                    Ok(child)=>{self.pending_names+=len;self.pending.push((child,depth+1));}
                    Err(_)=>{self.skipped+=1;}
                }
            }else if placeholder_size(e.size) {
                self.unknown+=1;
            }else if let Some(total)=self.apparent.checked_add(e.size) {
                self.apparent=total;
            }else{self.unknown+=1;self.limited=true;}
        }
    }
    pub(super) fn step(&mut self,device:&Device)->Result<()> {
        let Some((folder,depth))=self.pending.pop() else {return Ok(());};
        self.pending_names-=folder.name.len();
        // The exact child identity must still belong to the parent
        // discovered by this walk, not an arbitrary reused numeric handle.
        let result=parent_receipt(device,&folder,false,0)
            .and_then(|_|strict_listing(device,folder.storage,folder.id));
        match result {
            Ok(rows)=>self.add_children(&folder,depth,&rows),
            Err((LOST,reason))=>return Err((LOST,reason)),
            Err(_)=>self.skipped+=1,
        }
        Ok(())
    }
}

struct DeleteNode {
    receipt: Receipt,
    parent_index: Option<usize>,
    depth: usize,
    children: Range<usize>,
}
pub(super) struct DeletePlan {
    pub(super) token: u64,
    nodes: Vec<DeleteNode>,
    ids: HashSet<u32>,
    counts: Counts,
    denied: u32,
}
impl DeletePlan {
    pub(super) fn matches(&self, ids: &[u32], token: u64) -> bool {
        let root = &self.nodes[0].receipt;
        token == self.token && ids.len() == 4 && ids[2] == root.storage && ids[3] == root.id
    }
    pub(super) fn invalidate(&self, admission: &mut Admission) {
        let storage = self.nodes[0].receipt.storage;
        admission
            .tickets
            .retain(|_, r| r.storage != storage || !self.ids.contains(&r.id));
        admission
            .visited
            .retain(|&(s, id), _| s != storage || !self.ids.contains(&id));
        admission.invalidate_listing();
    }
    pub(super) fn summary(&self) -> Value {
        let mut value = self.counts.json();
        value["token"] = Value::String(self.token.to_string());
        value
    }
}
pub(super) fn plan_delete(device: &Device, root: Receipt, token: u64) -> Result<DeletePlan> {
    plan_snapshot(device, root, token, 4)
}
fn plan_snapshot(device: &Device, root: Receipt, token: u64, denied: u32) -> Result<DeletePlan> {
    if !root.folder {
        return Err(rejected(
            "Tree operation requires a folder; select a file for the ordinary operation",
        ));
    }
    parent_receipt(device, &root, false, denied)?;
    let mut ids = HashSet::new();
    ids.insert(root.id);
    let mut names = root.name.len();
    let mut counts = Counts::default();
    counts.add(true, 0, false)?;
    let mut nodes = vec![DeleteNode {
        receipt: root,
        parent_index: None,
        depth: 0,
        children: 0..0,
    }];
    // Breadth-first layout stores direct child ranges contiguously. Reversing
    // that order yields descendants before parents, without a recursive stack.
    let mut cursor = 0;
    while cursor < nodes.len() {
        cancelled()?;
        if nodes[cursor].receipt.folder {
            let (storage, parent, depth) = (
                nodes[cursor].receipt.storage,
                nodes[cursor].receipt.id,
                nodes[cursor].depth + 1,
            );
            let rows = strict_listing(device, storage, parent)?;
            check_names(&rows)?;
            let start = nodes.len();
            for e in &rows.entries {
                if e.flags & denied != 0 {
                    return Err(rejected(
                        "Tree includes an object restricted for this operation",
                    ));
                }
                ids.try_reserve(1)
                    .map_err(|_| rejected("MTP tree ID set exceeds capacity"))?;
                if !ids.insert(e.reserved) {
                    return Err(rejected(
                        "MTP tree repeats an object ID or contains a cycle",
                    ));
                }
                let r = receipt_at(&rows, storage, parent, e)?;
                bound(&mut names, r.name.len(), nodes.len(), depth)?;
                counts.add(r.folder, r.size, placeholder_size(r.size))?;
                nodes
                    .try_reserve(1)
                    .map_err(|_| rejected("MTP tree plan exceeds capacity"))?;
                nodes.push(DeleteNode {
                    receipt: r,
                    parent_index: Some(cursor),
                    depth,
                    children: 0..0,
                });
            }
            nodes[cursor].children = start..nodes.len();
        }
        cursor += 1;
    }
    Ok(DeletePlan {
        token,
        nodes,
        ids,
        counts,
        denied,
    })
}
fn revalidate_plan(device: &Device, plan: &DeletePlan) -> Result<()> {
    parent_receipt(device, &plan.nodes[0].receipt, false, plan.denied)?;
    // Full read-only second pass before the first deletion. A changed child
    // count, receipt, storage or name aborts the entire preflight.
    for node in &plan.nodes {
        cancelled()?;
        if !node.receipt.folder {
            continue;
        }
        let rows = strict_listing(device, node.receipt.storage, node.receipt.id)?;
        check_names(&rows)?;
        let expected = &plan.nodes[node.children.clone()];
        if expected.len() != rows.entries.len()
            || rows
                .entries
                .iter()
                .zip(expected)
                .any(|(e, n)| e.flags & plan.denied != 0 || !receipt_matches(&rows, e, &n.receipt))
        {
            return Err(rejected(
                "Folder contents changed since the deletion plan; no objects were deleted",
            ));
        }
    }
    Ok(())
}
pub(super) fn delete_tree(
    device: &Device,
    plan: DeletePlan,
    mut progress: Option<&mut Progress<'_>>,
) -> Result<Value> {
    let mut done = Counts::default();
    let total = plan.counts.total();
    revalidate_plan(device, &plan).map_err(|e| done.partial(e))?;
    for node in plan.nodes.iter().rev() {
        let result = (|| -> Result<()> {
            cancelled()?;
            let r = &node.receipt;
            // Own child deletes can change folder timestamps. Refresh that
            // folder's exact current receipt only after those verified child
            // operations, retaining its immutable object identity.
            let refreshed;
            let expected = if r.folder && !node.children.is_empty() {
                refreshed = parent_receipt(device, r, true, 4)?;
                &refreshed
            } else {
                r
            };
            // The native op verifies exact storage/parent/name/type/size/mtime
            // immediately, and never issues a folder Delete_Object unless
            // the device's fresh child listing is empty.
            device.request_checked(
                expected.storage,
                expected.id,
                5,
                -1,
                None,
                0,
                expected.parent,
                Some(expected),
                None,
            )?;
            // The device acknowledged this exact object. Each ancestor is
            // subsequently checked for emptiness; avoid O(n²) full sibling
            // rescans after every file. Verify the final root disappearance.
            done.add(r.folder, r.size, placeholder_size(r.size))?;
            report(&mut progress, done.total(), total)
        })();
        if let Err(e) = result {
            return Err(done.partial(e));
        }
    }
    let root = &plan.nodes[0].receipt;
    let remaining =
        strict_listing(device, root.storage, root.parent).map_err(|e| done.partial(e))?;
    if remaining
        .entries
        .binary_search_by_key(&root.id, |e| e.reserved)
        .is_ok()
    {
        return Err(done.partial(rejected("Device did not confirm removal of the tree root")));
    }
    Ok(done.json())
}

#[repr(C)]
struct OpenHow {
    flags: u64,
    mode: u64,
    resolve: u64,
}
const NO_XDEV: u64 = 0x01;
const NO_MAGICLINKS: u64 = 0x02;
const NO_SYMLINKS: u64 = 0x04;
const BENEATH: u64 = 0x08;
fn open_path(dir: i32, name: &CStr, flags: i32, resolve: u64) -> Result<File> {
    let how = OpenHow {
        flags: flags as u64,
        mode: if flags & libc::O_CREAT != 0 { 0o600 } else { 0 },
        resolve,
    };
    // Never fall back to a path-based traversal if the kernel cannot enforce
    // the descriptor-relative no-symlink/mount policy.
    let fd = unsafe {
        libc::syscall(
            libc::SYS_openat2,
            dir,
            name.as_ptr(),
            &how as *const OpenHow,
            std::mem::size_of::<OpenHow>(),
        )
    };
    if fd < 0 {
        return Err(rejected(format!(
            "Cannot safely open upload tree entry: {}",
            io::Error::last_os_error()
        )));
    }
    Ok(unsafe { File::from_raw_fd(fd as i32) })
}
fn child_fd(dir: &File, name: &str) -> Result<File> {
    let name = basename(name)?;
    open_path(
        dir.as_raw_fd(),
        &name,
        libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC,
        NO_XDEV | NO_MAGICLINKS | NO_SYMLINKS | BENEATH,
    )
}
#[derive(Clone, Copy, PartialEq, Eq)]
struct LocalStamp {
    dev: u64,
    ino: u64,
    mode: u32,
    size: u64,
    mtime: i64,
    mtime_ns: i64,
    ctime: i64,
    ctime_ns: i64,
}
impl LocalStamp {
    fn from(meta: &fs::Metadata) -> Self {
        Self {
            dev: meta.dev(),
            ino: meta.ino(),
            mode: meta.mode(),
            size: meta.size(),
            mtime: meta.mtime(),
            mtime_ns: meta.mtime_nsec(),
            ctime: meta.ctime(),
            ctime_ns: meta.ctime_nsec(),
        }
    }
    fn folder(self) -> bool {
        self.mode & libc::S_IFMT == libc::S_IFDIR
    }
    fn regular(self) -> bool {
        self.mode & libc::S_IFMT == libc::S_IFREG
    }
}
struct LocalNode {
    parent: Option<usize>,
    name: String,
    stamp: LocalStamp,
    depth: usize,
}
struct LocalTree {
    root: File,
    nodes: Vec<LocalNode>,
    counts: Counts,
}
fn stamp(file: &File) -> Result<LocalStamp> {
    file.metadata()
        .map(|m| LocalStamp::from(&m))
        .map_err(|e| rejected(e.to_string()))
}
impl LocalTree {
    fn open_node(&self, index: usize) -> Result<File> {
        let mut chain = Vec::new();
        let mut at = index;
        while let Some(parent) = self.nodes[at].parent {
            chain.push(at);
            at = parent;
        }
        let mut node = self.root.try_clone().map_err(|e| rejected(e.to_string()))?;
        if stamp(&node)? != self.nodes[0].stamp {
            return Err(rejected("Local upload root changed after planning"));
        }
        for i in chain.into_iter().rev() {
            node = child_fd(&node, &self.nodes[i].name)?;
            if stamp(&node)? != self.nodes[i].stamp {
                return Err(rejected("Local upload tree changed after planning"));
            }
        }
        Ok(node)
    }
}
fn scan_local(path: &Path) -> Result<LocalTree> {
    scan_local_bounded(path,MAX_NODES,MAX_NAMES)
}
fn scan_local_bounded(path:&Path,node_limit:usize,name_limit:usize)->Result<LocalTree>{
    if node_limit==0{return Err(rejected("Combined upload selection exceeds node capacity"));}
    if !path.is_absolute() {
        return Err(rejected("Upload tree source must be an absolute path"));
    }
    let name = path
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or_else(|| rejected("Invalid upload folder name"))?;
    basename(name)?;
    if name.len()>name_limit{return Err(rejected("Combined upload selection exceeds name capacity"));}
    let path_c = CString::new(path.as_os_str().as_bytes())
        .map_err(|_| rejected("Invalid upload tree path"))?;
    let root = open_path(
        libc::AT_FDCWD,
        &path_c,
        libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
        NO_MAGICLINKS | NO_SYMLINKS,
    )?;
    let root_stamp = stamp(&root)?;
    if !root_stamp.folder() {
        return Err(rejected("Upload tree source is not a directory"));
    }
    let mut counts = Counts::default();
    counts.add(true, 0, false)?;
    let mut tree = LocalTree {
        root,
        nodes: vec![LocalNode {
            parent: None,
            name: name.to_owned(),
            stamp: root_stamp,
            depth: 0,
        }],
        counts,
    };
    let mut names = name.len();
    let mut cursor = 0;
    // Preflight *every* local entry (including hidden entries) before creating
    // even the root device folder. No silently omitted symlink/special file.
    while cursor < tree.nodes.len() {
        cancelled()?;
        if tree.nodes[cursor].stamp.folder() {
            let dir = tree.open_node(cursor)?;
            let depth = tree.nodes[cursor].depth + 1;
            let mut children = Vec::new();
            for entry in fs::read_dir(format!("/proc/self/fd/{}", dir.as_raw_fd()))
                .map_err(|e| rejected(e.to_string()))?
            {
                cancelled()?;
                let name = entry
                    .map_err(|e| rejected(e.to_string()))?
                    .file_name()
                    .into_string()
                    .map_err(|_| rejected("Local upload tree contains a non-UTF-8 filename"))?;
                basename(&name)?;
                if tree.nodes.len()+children.len()>=node_limit||
                    name.len()>name_limit.saturating_sub(names){
                    return Err(rejected("Combined upload selection exceeds plan capacity"));
                }
                bound(
                    &mut names,
                    name.len(),
                    tree.nodes.len() + children.len(),
                    depth,
                )?;
                let child = child_fd(&dir, &name)?;
                let child_stamp = stamp(&child)?;
                if child_stamp.dev != root_stamp.dev
                    || (!child_stamp.folder() && !child_stamp.regular())
                {
                    return Err(rejected(
                        "Local upload tree contains a symlink, special file, or mount crossing",
                    ));
                }
                tree.counts
                    .add(child_stamp.folder(), child_stamp.size, false)?;
                children
                    .try_reserve(1)
                    .map_err(|_| rejected("Local upload tree exceeds capacity"))?;
                children.push((
                    name.to_lowercase(),
                    LocalNode {
                        parent: Some(cursor),
                        name,
                        stamp: child_stamp,
                        depth,
                    },
                ));
            }
            if stamp(&dir)? != tree.nodes[cursor].stamp {
                return Err(rejected("Local folder changed during upload preflight"));
            }
            children.sort_unstable_by(|a, b| a.0.cmp(&b.0));
            if children.windows(2).any(|w| w[0].0 == w[1].0) {
                return Err(rejected("Local tree has colliding case-insensitive names"));
            }
            tree.nodes
                .try_reserve(children.len())
                .map_err(|_| rejected("Local upload tree exceeds capacity"))?;
            tree.nodes
                .extend(children.into_iter().map(|(_, node)| node));
        }
        cursor += 1;
    }
    Ok(tree)
}

fn find_destination(device: &Device, ids: &[u32]) -> Result<Option<Receipt>> {
    let parent = Admission::parent(ids);
    if parent == ROOT {
        return Ok(None);
    }
    let rows = device.request_checked(
        ids[2],
        parent,
        7,
        -1,
        None,
        0,
        folder_parent(ids),
        None,
        None,
    )?;
    let e = rows
        .entries
        .first()
        .filter(|e| rows.entries.len() == 1 && e.reserved == parent && e.flags & 1 != 0)
        .ok_or_else(|| rejected("MTP destination folder disappeared or changed"))?;
    if e.flags & 128 != 0 {
        return Err(rejected("MTP destination storage is read-only"));
    }
    Ok(Some(receipt_at(&rows, ids[2], folder_parent(ids), e)?))
}
fn created_object(
    device: &Device,
    storage: u32,
    parent: u32,
    before: &Rows,
    created: &Rows,
    name: &str,
    folder: bool,
    size: u64,
) -> Result<Receipt> {
    let id = created
        .entries
        .first()
        .filter(|_| created.entries.len() == 1)
        .map(|e| e.reserved)
        .ok_or_else(|| rejected("Device did not report the newly created object ID"))?;
    if id == 0
        || id == ROOT
        || before
            .entries
            .binary_search_by_key(&id, |e| e.reserved)
            .is_ok()
    {
        return Err(rejected(
            "Device returned an existing or invalid object handle for a new tree entry",
        ));
    }
    let rows = device.request_checked(storage, id, 7, -1, None, 0, parent, None, None)?;
    let e = rows
        .entries
        .first()
        .filter(|e| rows.entries.len() == 1 && e.reserved == id)
        .ok_or_else(|| rejected("Device did not confirm the new tree object"))?;
    let receipt = receipt_at(&rows, storage, parent, e)?;
    if receipt.name != name.as_bytes()
        || receipt.folder != folder
        || (!folder && receipt.size != size)
    {
        return Err(rejected(
            "Device did not confirm the expected filename, type, or exact size",
        ));
    }
    Ok(receipt)
}
pub(super) fn upload_tree(
    device: &Device,
    ids: &[u32],
    path: &Path,
    progress: Option<&mut Progress<'_>>,
    attempted: &mut bool,
) -> Result<Value> {
    let tree = scan_local(path)?;
    let destination = find_destination(device, ids)?;
    upload_prepared_tree(device,ids,&tree,destination,None,progress,attempted)
}
fn upload_prepared_tree(device:&Device,ids:&[u32],tree:&LocalTree,destination:Option<Receipt>,
    volume:Option<&StorageReceipt>,mut progress:Option<&mut Progress<'_>>,attempted:&mut bool)->Result<Value>{
    let mut done = Counts::default();
    let total = tree.counts.total();
    let root_parent = Admission::parent(ids);
    // Root cannot merge/overwrite an existing remote folder. Every child
    // destination will be newly created by this operation and checked again
    // for collisions just before the individual native write.
    strict_listing(device, ids[2], root_parent)?.check_name(&tree.nodes[0].name, None)?;
    let mut remote: Vec<Option<Receipt>> = Vec::new();
    remote
        .try_reserve_exact(tree.nodes.len())
        .map_err(|_| rejected("Tree destination receipts exceed capacity"))?;
    remote.resize_with(tree.nodes.len(), || None);
    for (i, node) in tree.nodes.iter().enumerate() {
        let result = (|| -> Result<()> {
            cancelled()?;
            let local = tree.open_node(i)?;
            let target = match node.parent {
                Some(p) => Some(
                    remote[p]
                        .as_ref()
                        .ok_or_else(|| rejected("Missing verified destination parent"))?,
                ),
                None => destination.as_ref(),
            };
            let current = target
                .map(|r| parent_receipt(device,r,node.parent.is_some()||volume.is_none(),128))
                .transpose()?;
            let parent = current.as_ref().map_or(ROOT, |r| r.id);
            let expected_parent = current.as_ref().map_or(ROOT, |r| r.parent);
            let before = strict_listing(device, ids[2], parent)?;
            before.check_name(&node.name, None)?;
            let name = basename(&node.name)?;
            if node.stamp.folder() {
                *attempted = true;
                let created = device.request_checked_volume(
                    ids[2],
                    parent,
                    3,
                    -1,
                    Some(&name),
                    0,
                    expected_parent,
                    current.as_ref(),
                    volume,
                    None,
                )?;
                remote[i] = Some(created_object(
                    device, ids[2], parent, &before, &created, &node.name, true, 0,
                )?);
                done.add(true, 0, false)?;
            } else {
                // Open the exact pinned regular inode, not its former path.
                // A swapped directory or special file can never reach libmtp.
                let file = File::open(format!("/proc/self/fd/{}", local.as_raw_fd()))
                    .map_err(|e| rejected(e.to_string()))?;
                if stamp(&file)? != node.stamp {
                    return Err(rejected("Local file changed before tree upload"));
                }
                *attempted = true;
                let created = device.request_checked_volume(
                    ids[2],
                    parent,
                    2,
                    file.as_raw_fd(),
                    Some(&name),
                    node.stamp.size,
                    expected_parent,
                    current.as_ref(),
                    volume,
                    None,
                )?;
                created_object(
                    device,
                    ids[2],
                    parent,
                    &before,
                    &created,
                    &node.name,
                    false,
                    node.stamp.size,
                )?;
                if stamp(&file)? != node.stamp {
                    return Err(rejected(
                        "Local file changed during tree upload; refresh device copy",
                    ));
                }
                done.add(false, node.stamp.size, false)?;
            }
            report(&mut progress, done.total(), total)
        })();
        if let Err(e) = result {
            return Err(done.partial(e));
        }
    }
    Ok(done.json())
}


// A deferred upload retains the exact original regular inode or bounded
// local tree. Plan creation and verification are entirely read-only.
enum PreparedLocal { Regular(File,LocalStamp), Tree(LocalTree) }
struct PreparedUpload {path:PathBuf,name:String,local:PreparedLocal}
impl LocalStamp{
    fn drop_receipt(self)->String{
        format!("{}:{}:{}:{}:{}:{}",self.dev,self.ino,self.ctime,self.ctime_ns,self.size,self.mode)
    }
}
fn open_upload_root(path:&Path)->Result<File>{
    if !path.is_absolute(){return Err(rejected("Upload source must be absolute"));}
    let name=CString::new(path.as_os_str().as_bytes()).map_err(|_|rejected("Invalid upload source"))?;
    open_path(libc::AT_FDCWD,&name,libc::O_PATH|libc::O_NOFOLLOW|libc::O_CLOEXEC,NO_MAGICLINKS|NO_SYMLINKS)
}
impl PreparedUpload{
    fn prepare(path:PathBuf,identity:&str,remaining_nodes:usize,remaining_names:usize)->Result<Self>{
        let name=path.file_name().and_then(|v|v.to_str()).ok_or_else(||rejected("Invalid upload source name"))?.to_owned();
        basename(&name)?;
        if remaining_nodes==0||name.len()>remaining_names{return Err(rejected("Combined upload selection exceeds plan capacity"));}
        let pinned=open_upload_root(&path)?;
        let prior=stamp(&pinned)?;
        if prior.drop_receipt()!=identity{return Err(rejected("Upload source changed before drop preparation"));}
        let local=if prior.regular(){PreparedLocal::Regular(pinned,prior)}
            else if prior.folder(){
                let tree=scan_local_bounded(&path,remaining_nodes,remaining_names)?;
                if tree.nodes[0].stamp!=prior||stamp(&pinned)?!=prior{return Err(rejected("Upload source changed during drop preparation"));}
                PreparedLocal::Tree(tree)
            }else{return Err(rejected("Upload source is not a regular file or directory"));};
        Ok(Self{path,name,local})
    }
    fn witness(&self)->LocalStamp{
        match &self.local{PreparedLocal::Regular(_,s)=>*s,PreparedLocal::Tree(t)=>t.nodes[0].stamp}
    }
    fn counts(&self)->(usize,usize){
        match &self.local{
            PreparedLocal::Regular(..)=>(1,self.name.len()),
            PreparedLocal::Tree(t)=>(t.nodes.len(),t.nodes.iter().map(|n|n.name.len()).sum()),
        }
    }
    fn verify(&self)->Result<()>{
        if stamp(&open_upload_root(&self.path)?)?!=self.witness(){return Err(rejected("Upload source path changed while deciding"));}
        match &self.local{
            PreparedLocal::Regular(fd,witness)=>{
                if stamp(fd)?!=*witness{return Err(rejected("Upload source changed while deciding"));}
                let readable=File::open(format!("/proc/self/fd/{}",fd.as_raw_fd())).map_err(|e|rejected(e.to_string()))?;
                if stamp(&readable)?!=*witness{return Err(rejected("Upload source changed while checking access"));}
            }
            PreparedLocal::Tree(tree)=>{
                // Every original directory stamp protects its immediate
                // child set, and every original node/ancestor is reopened
                // beneath the exact retained root without following links.
                for (index,node) in tree.nodes.iter().enumerate(){
                    cancelled()?;let original=tree.open_node(index)?;
                    if node.stamp.regular(){
                        let readable=File::open(format!("/proc/self/fd/{}",original.as_raw_fd())).map_err(|e|rejected(e.to_string()))?;
                        if stamp(&readable)?!=node.stamp{return Err(rejected("Upload tree changed while checking access"));}
                    }
                }
            }
        }
        Ok(())
    }
    fn upload(&self,device:&Device,ids:&[u32],destination:Option<Receipt>,volume:&StorageReceipt,
        progress:Option<&mut Progress<'_>>,attempted:&mut bool)->Result<Value>{
        // put_next already verified every captured node and its access.
        // Recheck the visible root immediately before use; individual
        // opened files/tree ancestry continue to enforce exact stamps.
        if stamp(&open_upload_root(&self.path)?)?!=self.witness(){return Err(rejected("Upload source path changed before transfer"));}
        match &self.local{
            PreparedLocal::Regular(pinned,prior)=>{
                let file=File::open(format!("/proc/self/fd/{}",pinned.as_raw_fd())).map_err(|e|rejected(e.to_string()))?;
                let metadata=file.metadata().map_err(|e|rejected(e.to_string()))?;
                if LocalStamp::from(&metadata)!=*prior{return Err(rejected("Upload source changed before transfer"));}
                upload_opened(device,ids,&self.name,&basename(&self.name)?,&file,&metadata,destination.as_ref(),Some(volume),progress,attempted)?;
                Ok(serde_json::json!({"files":1,"folders":0,"bytes":prior.size,"unknownSizes":0}))
            }
            PreparedLocal::Tree(tree)=>upload_prepared_tree(device,ids,tree,destination,Some(volume),progress,attempted),
        }
    }
}
fn destination_ancestry(device:&Device,ids:&[u32],displayed:Option<&Receipt>)->Result<Vec<Receipt>>{
    if ids.len()<3||ids.len()>MAX_DEPTH+3{return Err(rejected("Invalid selected upload destination"));}
    let mut ancestors=Vec::new();
    ancestors.try_reserve_exact(ids.len()-3).map_err(|_|rejected("Upload destination ancestry exceeds capacity"))?;
    for length in 4..=ids.len(){
        let parent=find_destination(device,&ids[..length])?.ok_or_else(||rejected("Upload destination folder disappeared"))?;
        ancestors.push(parent);
    }
    if displayed.is_some_and(|r|ancestors.last()!=Some(r)){return Err(rejected("Displayed upload folder changed before planning"));}
    Ok(ancestors)
}
pub(super) struct PutDropPlan{
    token:u64,ids:Vec<u32>,volume:StorageReceipt,ancestors:Vec<Receipt>,items:Vec<PreparedUpload>,
    next:usize,committed:bool,
}
impl PutDropPlan{
    pub(super) fn prepare(device:&Device,ids:&[u32],displayed:Option<&Receipt>,token:u64,rows:&Value)->Result<Self>{
        if ids.len()<3||ids.len()>MAX_DEPTH+3{return Err(rejected("Invalid selected upload destination"));}
        let rows=rows.as_array().filter(|r|!r.is_empty()&&r.len()<=128).ok_or_else(||rejected("Invalid upload drop selection"))?;
        let volume=device.storage_receipt(ids[2])?;
        let ancestors=destination_ancestry(device,ids,displayed)?;
        let mut items=Vec::new();items.try_reserve_exact(rows.len()).map_err(|_|rejected("Upload selection exceeds capacity"))?;
        let mut names=HashSet::new();let(mut remaining_nodes,mut remaining_names)=(MAX_NODES,MAX_NAMES);
        for row in rows{
            cancelled()?;
            if row.as_object().map(|r|r.len())!=Some(2){return Err(rejected("Invalid upload source receipt"));}
            let path=row["path"].as_str().filter(|v|!v.contains('\0')).ok_or_else(||rejected("Invalid upload path"))?;
            let identity=row["identity"].as_str().ok_or_else(||rejected("Missing upload source receipt"))?;
            let item=PreparedUpload::prepare(PathBuf::from(path),identity,remaining_nodes,remaining_names)?;
            if !names.insert(item.name.to_lowercase()){return Err(rejected("Upload selection contains colliding names"));}
            let (nodes,name_bytes)=item.counts();remaining_nodes=remaining_nodes.checked_sub(nodes).ok_or_else(||rejected("Upload plan exceeds node capacity"))?;
            remaining_names=remaining_names.checked_sub(name_bytes).ok_or_else(||rejected("Upload plan exceeds name capacity"))?;
            items.push(item);
        }
        let result=Self{token,ids:ids.to_vec(),volume,ancestors,items,next:0,committed:false};
        result.verify(device,true)?;Ok(result)
    }
    pub(super) fn matches(&self,ids:&[u32],token:u64)->bool{self.token==token&&self.ids==ids}
    pub(super) fn count(&self)->usize{self.items.len()}
    pub(super) fn completed(&self)->usize{self.next}
    pub(super) fn done(&self)->bool{self.next==self.items.len()}
    fn verify(&self,device:&Device,all:bool)->Result<()>{
        if device.storage_receipt(self.volume.id)?!=self.volume{return Err(rejected("Upload destination storage changed"));}
        for r in &self.ancestors{parent_receipt(device,r,false,128)?;}
        let parents=strict_listing(device,self.volume.id,Admission::parent(&self.ids))?;
        let items=if all{&self.items[self.next..]}else{&self.items[self.next..self.next+1]};
        for item in items{item.verify()?;parents.check_name(&item.name,None)?;}
        Ok(())
    }
    pub(super) fn commit(&mut self,device:&Device)->Result<()>{
        if self.committed||self.done(){return Err(rejected("Upload drop plan already consumed"));}
        self.verify(device,true)?;self.committed=true;Ok(())
    }
    pub(super) fn put_next(&mut self,device:&Device,index:usize,progress:Option<&mut Progress<'_>>,attempted:&mut bool)->Result<Value>{
        if !self.committed||self.done()||index!=self.next{return Err(rejected("Unexpected or replayed upload drop index"));}
        // Recheck before every independently completed root. Any error
        // retires this plan in the session loop; no retry authority.
        self.verify(device,false)?;
        let mut result=self.items[index].upload(device,&self.ids,self.ancestors.last().cloned(),&self.volume,progress,attempted)?;
        self.next+=1;
        // Only the original direct parent may change as our own child was
        // added. Never replace any other ancestor or storage receipt.
        if let Some(parent)=self.ancestors.last_mut(){
            match parent_receipt(device,parent,true,128){
                Ok(current)=>*parent=current,
                Err((status,why))=>{
                    // This root's publication was verified. Report that
                    // exact completion, but stop rather than invent
                    // authority for a subsequent root.
                    result["warning"]=serde_json::json!(why);
                    result["sessionLost"]=serde_json::json!(status==LOST);
                }
            }
        }
        result["done"]=serde_json::json!(self.next);result["total"]=serde_json::json!(self.items.len());Ok(result)
    }
}

struct LocalTreeStage {
    destination_parent: File,
    private: File,
    root: File,
    destination_name: CString,
    stage_name: CString,
    parent_path: PathBuf,
    private_name: String,
}
impl LocalTreeStage {
    fn open_parent(path:&Path)->Result<File>{
        let name=CString::new(path.as_os_str().as_bytes())
            .map_err(|_|rejected("Invalid destination parent path"))?;
        open_path(libc::AT_FDCWD,&name,
            libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            NO_MAGICLINKS | NO_SYMLINKS)
    }
    fn create(dest: &Path, stage: &Path, expected_stage:Option<DirectoryIdentity>, expected_parent:Option<DirectoryIdentity>) -> Result<Self> {
        if !dest.is_absolute() || !stage.is_absolute() {
            return Err(rejected(
                "Tree download destination and stage must be absolute paths",
            ));
        }
        let parent = dest
            .parent()
            .ok_or_else(|| rejected("Invalid tree destination"))?;
        let private_path = stage
            .parent()
            .ok_or_else(|| rejected("Invalid tree stage"))?;
        if private_path.parent() != Some(parent)
            || !private_path
                .file_name()
                .is_some_and(|n| n.as_bytes().starts_with(b".myfm-mtp-"))
            || stage.file_name() != Some(std::ffi::OsStr::new("tree.part"))
        {
            return Err(rejected("Invalid private sibling tree stage"));
        }
        let dest_name = basename(
            dest.file_name()
                .and_then(|n| n.to_str())
                .ok_or_else(|| rejected("Invalid tree destination name"))?,
        )?;
        let destination_parent=Self::open_parent(parent)?;
        let parent_meta=destination_parent.metadata().map_err(|e|rejected(e.to_string()))?;
        if expected_parent.is_some_and(|id|!id.matches(&parent_meta)){
            return Err(rejected("Tree download destination directory changed"));
        }
        let private_name = private_path
            .file_name()
            .and_then(|n| n.to_str())
            .ok_or_else(|| rejected("Invalid private stage directory"))?;
        let private = child_fd(&destination_parent, private_name)?;
        let meta = private.metadata().map_err(|e| rejected(e.to_string()))?;
        if !meta.is_dir() || meta.mode() & 0o077 != 0 || meta.uid() != unsafe { libc::geteuid() }
            || expected_stage.is_some_and(|id|!id.matches(&meta)) {
            return Err(rejected("Tree staging directory changed or is not private"));
        }
        // Reject an existing destination before doing remote I/O. Final
        // publication is still atomic NOREPLACE, not this advisory check.
        let mut existing: libc::stat = unsafe { std::mem::zeroed() };
        if unsafe {
            libc::fstatat(
                destination_parent.as_raw_fd(),
                dest_name.as_ptr(),
                &mut existing,
                libc::AT_SYMLINK_NOFOLLOW,
            )
        } == 0
        {
            return Err(rejected("Tree download destination already exists"));
        }
        if io::Error::last_os_error().raw_os_error() != Some(libc::ENOENT) {
            return Err(rejected("Cannot verify that tree destination is absent"));
        }
        let stage_name = c"tree.part".to_owned();
        if unsafe { libc::mkdirat(private.as_raw_fd(), stage_name.as_ptr(), 0o700) } != 0 {
            return Err(rejected(format!(
                "Cannot create private download tree: {}",
                io::Error::last_os_error()
            )));
        }
        let root = child_fd(&private, "tree.part")?;
        if !stamp(&root)?.folder() {
            return Err(rejected("Private tree stage was replaced"));
        }
        // The caller owns the private sibling QTemporaryDir and cleans it
        // on any error/cancel. The worker must never recursively erase an
        // untrusted pathname or publish any partial directory.
        let result=Self {
            destination_parent,
            private,
            root,
            destination_name: dest_name,
            stage_name,
            parent_path:parent.to_path_buf(),
            private_name:private_name.to_owned(),
        };
        result.verify_visible(false)?;
        Ok(result)
    }
    // The transfer owns descriptors, but its completion promise refers
    // to the user's visible destination path. Refuse a replaced parent
    // or private stage even if the old, detached descriptor still works.
    fn verify_visible(&self,published:bool)->Result<()> {
        let changed=||rejected("Tree download destination or private staging directory changed");
        let parent=Self::open_parent(&self.parent_path).map_err(|_|changed())?;
        if !same_local_dir(stamp(&parent)?,stamp(&self.destination_parent)?) {return Err(changed());}
        let private=child_fd(&parent,&self.private_name).map_err(|_|changed())?;
        let meta=private.metadata().map_err(|_|changed())?;
        if meta.uid()!=unsafe{libc::geteuid()} || meta.mode()&0o077!=0
            || !same_local_dir(LocalStamp::from(&meta),stamp(&self.private)?) {return Err(changed());}
        let current=(if published{
            child_fd(&parent,self.destination_name.to_str().map_err(|_|changed())?)
        }else{child_fd(&private,"tree.part")}).map_err(|_|changed())?;
        if !same_local_dir(stamp(&current)?,stamp(&self.root)?) {
            return Err(rejected("Tree download staging or published root changed"));
        }
        Ok(())
    }
    fn publish(&self, published: &mut bool) -> Result<()> {
        self.verify_visible(false)?;
        if unsafe {
            libc::renameat2(
                self.private.as_raw_fd(),
                self.stage_name.as_ptr(),
                self.destination_parent.as_raw_fd(),
                self.destination_name.as_ptr(),
                libc::RENAME_NOREPLACE,
            )
        } != 0
        {
            return Err(rejected(format!(
                "Cannot publish complete download tree without overwriting: {}",
                io::Error::last_os_error()
            )));
        }
        *published = true;
        self.verify_visible(true)?;
        sync_dir(&self.destination_parent)?;
        sync_dir(&self.private)?;
        self.verify_visible(true)
    }
}
fn same_local_dir(a: LocalStamp, b: LocalStamp) -> bool {
    a.folder() && b.folder() && a.dev == b.dev && a.ino == b.ino && a.mode == b.mode
}
fn sync_dir(dir: &File) -> Result<()> {
    File::open(format!("/proc/self/fd/{}", dir.as_raw_fd()))
        .and_then(|fd| fd.sync_all())
        .map_err(|e| rejected(e.to_string()))
}
fn remote_name(node: &DeleteNode) -> Result<&str> {
    let name = std::str::from_utf8(&node.receipt.name)
        .map_err(|_| rejected("MTP tree contains a non-UTF-8 filename"))?;
    basename(name)?;
    Ok(name)
}
fn open_stage_dir(
    stage: &LocalTreeStage,
    plan: &DeletePlan,
    local: &[Option<LocalStamp>],
    index: usize,
) -> Result<File> {
    let mut chain = Vec::new();
    let mut at = index;
    while let Some(parent) = plan.nodes[at].parent_index {
        chain.push(at);
        at = parent;
    }
    let mut dir = stage
        .root
        .try_clone()
        .map_err(|e| rejected(e.to_string()))?;
    if !local[0].is_some_and(|m| stamp(&dir).is_ok_and(|current| same_local_dir(current, m))) {
        return Err(rejected("Download staging root changed"));
    }
    for i in chain.into_iter().rev() {
        dir = child_fd(&dir, remote_name(&plan.nodes[i])?)?;
        if !local[i].is_some_and(|m| stamp(&dir).is_ok_and(|current| same_local_dir(current, m))) {
            return Err(rejected("Download staging directory changed"));
        }
    }
    Ok(dir)
}
pub(super) fn download_tree(
    device: &Device,
    root: Receipt,
    dest: &Path,
    stage: &Path,
    expected_stage:Option<DirectoryIdentity>,
    expected_parent:Option<DirectoryIdentity>,
    mut progress: Option<&mut Progress<'_>>,
) -> Result<Value> {
    let plan = plan_snapshot(device, root, 0, 0)?;
    // All remote child components must be safe local names before creating
    // even the private staging directory. Full source preflight, never skip.
    for node in &plan.nodes {
        remote_name(node)?;
    }
    revalidate_plan(device, &plan)?;
    let stage = LocalTreeStage::create(dest, stage, expected_stage, expected_parent)?;
    let mut local = Vec::new();
    local
        .try_reserve_exact(plan.nodes.len())
        .map_err(|_| rejected("Tree staging identities exceed capacity"))?;
    local.resize(plan.nodes.len(), None);
    local[0] = Some(stamp(&stage.root)?);
    let mut done = Counts::default();
    done.add(true, 0, false)?;
    let total = plan.counts.total();
    let mut published = false;
    let result = (|| -> Result<Value> {
        for (i, node) in plan.nodes.iter().enumerate().skip(1) {
            let result = (|| -> Result<()> {
                cancelled()?;
                let parent = open_stage_dir(
                    &stage,
                    &plan,
                    &local,
                    node.parent_index.expect("non-root node"),
                )?;
                let name = basename(remote_name(node)?)?;
                let r = &node.receipt;
                if r.folder {
                    if unsafe { libc::mkdirat(parent.as_raw_fd(), name.as_ptr(), 0o700) } != 0 {
                        return Err(rejected(format!(
                            "Cannot create staged folder: {}",
                            io::Error::last_os_error()
                        )));
                    }
                    let dir = child_fd(&parent, remote_name(node)?)?;
                    let identity = stamp(&dir)?;
                    if !identity.folder() {
                        return Err(rejected("Staged folder was replaced"));
                    }
                    local[i] = Some(identity);
                    done.add(true, 0, false)?;
                } else {
                    let file = open_path(
                        parent.as_raw_fd(),
                        &name,
                        libc::O_WRONLY
                            | libc::O_CREAT
                            | libc::O_EXCL
                            | libc::O_NOFOLLOW
                            | libc::O_CLOEXEC,
                        NO_XDEV | NO_MAGICLINKS | NO_SYMLINKS | BENEATH,
                    )?;
                    device.request_checked(
                        r.storage,
                        r.id,
                        1,
                        file.as_raw_fd(),
                        None,
                        0,
                        r.parent,
                        Some(r),
                        None,
                    )?;
                    let received = stamp(&file)?;
                    if !received.regular() || (!placeholder_size(r.size) && received.size != r.size)
                    {
                        return Err(rejected(
                            "MTP tree download did not deliver the advertised file size",
                        ));
                    }
                    file.sync_all().map_err(|e| rejected(e.to_string()))?;
                    // The private path must still name the opened regular inode.
                    let current = child_fd(&parent, remote_name(node)?)?;
                    if stamp(&current)? != stamp(&file)? {
                        return Err(rejected("Staged download file changed"));
                    }
                    local[i] = Some(stamp(&file)?);
                    done.add(false, received.size, false)?;
                }
                report(&mut progress, done.total(), total)
            })();
            result?;
        }
        // Verify source did not gain, lose or replace any listed object during
        // copying. Sync private directories bottom-up and verify staged children
        // exactly match the original plan before atomic no-replace publication.
        revalidate_plan(device, &plan)?;
        for (i, node) in plan.nodes.iter().enumerate().rev() {
            if !node.receipt.folder {
                continue;
            }
            cancelled()?;
            let dir = open_stage_dir(&stage, &plan, &local, i)?;
            let mut expected = HashMap::new();
            expected
                .try_reserve(node.children.len())
                .map_err(|_| rejected("Tree verification exceeds capacity"))?;
            for child in node.children.clone() {
                expected.insert(remote_name(&plan.nodes[child])?, child);
            }
            let mut seen = 0usize;
            for entry in fs::read_dir(format!("/proc/self/fd/{}", dir.as_raw_fd()))
                .map_err(|e| rejected(e.to_string()))?
            {
                let name = entry
                    .map_err(|e| rejected(e.to_string()))?
                    .file_name()
                    .into_string()
                    .map_err(|_| rejected("Unexpected invalid staged filename"))?;
                let child = *expected
                    .get(name.as_str())
                    .ok_or_else(|| rejected("Unexpected extra object in private staging"))?;
                let fd = child_fd(&dir, &name)?;
                let actual = stamp(&fd)?;
                let original =
                    local[child].ok_or_else(|| rejected("Missing staged object identity"))?;
                if if plan.nodes[child].receipt.folder {
                    !same_local_dir(actual, original)
                } else {
                    actual != original
                } {
                    return Err(rejected(
                        "Private staging contents changed; refusing publication",
                    ));
                }
                seen += 1;
            }
            if seen != expected.len() {
                return Err(rejected("Private staging is missing expected entries"));
            }
            sync_dir(&dir)?;
        }
        cancelled()?;
        stage.publish(&mut published)?;
        let mut counts = done.json();
        counts["sourceUnknownSizes"] = Value::from(plan.counts.unknown);
        Ok(counts)
    })();
    result.map_err(|(status,reason)|{
        let state=if published {"The complete directory was published, but its final visible identity or durability could not be confirmed; verify the destination before retrying."}
            else {"No partial destination was published; the caller owns the private staging tree for cleanup."};
        (status,format!("MTP tree download stopped after {} files and {} folders in private staging. {state} {reason}",done.files,done.folders))
    })
}

#[cfg(test)]
mod put_drop_local_tests{
    use super::*;
    struct Owned(PathBuf);
    impl Owned{fn path(&self)->&Path{&self.0}}
    impl Drop for Owned{fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}
    fn own()->Owned{
        use std::sync::atomic::{AtomicU64,Ordering};static COUNTER:AtomicU64=AtomicU64::new(0);
        let parent=std::env::temp_dir();
        let path=parent.join(format!("myfm-put-plan-test-{}-{}",std::process::id(),COUNTER.fetch_add(1,Ordering::Relaxed)));
        fs::create_dir(&path).unwrap();Owned(path)
    }
    fn prepare(path:&Path)->PreparedUpload{
        let receipt=stamp(&open_upload_root(path).unwrap()).unwrap().drop_receipt();
        PreparedUpload::prepare(path.to_path_buf(),&receipt,MAX_NODES,MAX_NAMES).unwrap()
    }
    #[test]
    fn prepared_regular_rejects_replaced_path_and_same_length_changed_bytes(){
        let temp=own();let path=temp.path().join("file");
        fs::write(&path,b"old").unwrap();let plan=prepare(&path);plan.verify().unwrap();
        fs::rename(&path,temp.path().join("retained")).unwrap();fs::write(&path,b"new").unwrap();
        assert!(plan.verify().is_err());assert_eq!(fs::read(&path).unwrap(),b"new");
        let plan=prepare(&path);fs::write(&path,b"abc").unwrap();
        assert!(plan.verify().is_err());assert_eq!(fs::read(&path).unwrap(),b"abc");
    }
    #[test]
    fn prepared_tree_rejects_descendant_change_with_unchanged_root_and_new_child(){
        let temp=own();let root=temp.path().join("root");let sub=root.join("sub");
        fs::create_dir_all(&sub).unwrap();fs::write(sub.join("file"),b"old").unwrap();
        let plan=prepare(&root);plan.verify().unwrap();let prior=plan.witness();
        fs::write(sub.join("file"),b"new").unwrap();
        assert!(stamp(&open_upload_root(&root).unwrap()).unwrap()==prior);
        assert!(plan.verify().is_err());
        let plan=prepare(&root);fs::write(sub.join("added"),b"new").unwrap();
        assert!(plan.verify().is_err());assert!(sub.join("added").exists());
    }
    #[test]
    fn initial_drop_receipt_not_reacquired_after_source_change(){
        let temp=own();let path=temp.path().join("file");fs::write(&path,b"old").unwrap();
        let receipt=stamp(&open_upload_root(&path).unwrap()).unwrap().drop_receipt();
        fs::rename(&path,temp.path().join("retained")).unwrap();fs::write(&path,b"new").unwrap();
        assert!(PreparedUpload::prepare(path,&receipt,MAX_NODES,MAX_NAMES).is_err());
    }
    #[test]
    fn bounded_tree_refuses_unsupported_and_combined_capacity(){
        let temp=own();let root=temp.path().join("root");fs::create_dir(&root).unwrap();fs::write(root.join("hidden"),b"a").unwrap();
        let receipt=stamp(&open_upload_root(&root).unwrap()).unwrap().drop_receipt();
        assert!(PreparedUpload::prepare(root.clone(),&receipt,1,MAX_NAMES).is_err());
        assert!(PreparedUpload::prepare(root.clone(),&receipt,MAX_NODES,root.file_name().unwrap().len()).is_err());
        std::os::unix::fs::symlink(root.join("hidden"),root.join("link")).unwrap();
        let receipt=stamp(&open_upload_root(&root).unwrap()).unwrap().drop_receipt();
        assert!(PreparedUpload::prepare(root,&receipt,MAX_NODES,MAX_NAMES).is_err());
    }
}
