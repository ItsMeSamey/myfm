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
                self.bytes = self.bytes.checked_add(size)
                    .ok_or_else(|| rejected("Tree byte size exceeds supported accounting range"))?;
            }
        }
        Ok(())
    }
    fn total(&self) -> u64 { self.files + self.folders }
    fn json(&self) -> Value {
        serde_json::json!({"files": self.files, "folders": self.folders,
            "bytes": self.bytes, "unknownSizes": self.unknown})
    }
    fn partial(&self, (status, reason): Failure) -> Failure {
        (status, format!("MTP tree operation stopped after the device acknowledged {} files and {} folders ({} known bytes). The last requested operation may have changed the device; refresh before retrying. {reason}",
            self.files, self.folders, self.bytes))
    }
}
fn cancelled() -> Result<()> {
    if unsafe { mtp_session_cancelled() } != 0 {
        Err((LOST, "MTP device session cancelled; reopen from the device root".into()))
    } else { Ok(()) }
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
    let mut rows=device.request(storage,parent,6,-1,None,0)?;
    if rows.entries.len()>MAX_NODES {
        return Err(rejected("MTP tree directory exceeds the bounded object limit"));
    }
    rows.entries.sort_unstable_by_key(|e|e.reserved);
    if rows.entries.first().is_some_and(|e|e.reserved==0)
        || rows.entries.last().is_some_and(|e|e.reserved==ROOT)
        || rows.entries.windows(2).any(|w|w[0].reserved==w[1].reserved) {
        return Err(rejected("MTP tree contains duplicate or invalid object handles"));
    }
    Ok(rows)
}
fn receipt_at(rows:&Rows, storage:u32, parent:u32, e:&Entry) -> Result<Receipt> {
    let name=rows.name(e);
    if name.len()>MAX_NAME {return Err(rejected("MTP tree filename exceeds the bounded receipt limit"));}
    Ok(Receipt {storage,parent,id:e.reserved,size:e.size,mtime:e.mtime,
        folder:e.flags&1!=0,name:name.to_vec()})
}
fn receipt_matches(rows:&Rows,e:&Entry,r:&Receipt)->bool {
    e.reserved==r.id && e.size==r.size && e.mtime==r.mtime
        && (e.flags&1!=0)==r.folder && rows.name(e)==r.name.as_slice()
}
fn same_folder_identity(a:&Receipt,b:&Receipt)->bool {
    a.folder && b.folder && a.storage==b.storage && a.parent==b.parent
        && a.id==b.id && a.name==b.name
}
fn parent_receipt(device:&Device,r:&Receipt, allow_own_child_changes:bool, denied:u32)->Result<Receipt> {
    cancelled()?;
    let rows=device.request_checked(r.storage,r.id,7,-1,None,0,r.parent,None,None)?;
    let e=rows.entries.first().filter(|e|rows.entries.len()==1&&e.reserved==r.id)
        .ok_or_else(||rejected("MTP tree object disappeared from its parent"))?;
    if e.flags&denied!=0 {return Err(rejected("MTP storage does not permit this tree operation"));}
    let current=receipt_at(&rows,r.storage,r.parent,e)?;
    if if allow_own_child_changes {!same_folder_identity(r,&current)} else {r!=&current} {
        return Err(rejected("MTP tree object changed identity; refresh and plan again"));
    }
    Ok(current)
}
fn check_names(rows:&Rows)->Result<()> {
    let mut names=HashSet::new();
    names.try_reserve(rows.entries.len()).map_err(|_|rejected("MTP tree name verification exceeds capacity"))?;
    for e in &rows.entries {
        let name=std::str::from_utf8(rows.name(e)).map_err(|_|rejected("MTP tree contains an invalid filename"))?;
        if !names.insert(name.to_lowercase()) {
            return Err(rejected("MTP tree contains ambiguous case-insensitive filenames"));
        }
    }
    Ok(())
}
fn bound(names:&mut usize, name_len:usize, count:usize, depth:usize)->Result<()> {
    if count>=MAX_NODES || depth>MAX_DEPTH || name_len>MAX_NAMES.saturating_sub(*names) {
        return Err(rejected("Tree exceeds object, depth, or filename memory limit"));
    }
    *names+=name_len;
    Ok(())
}

struct DeleteNode {
    receipt: Receipt,
    depth: usize,
    children: Range<usize>,
}
pub(super) struct DeletePlan {
    pub(super) token: u64,
    nodes: Vec<DeleteNode>,
    ids: HashSet<u32>,
    counts: Counts,
}
impl DeletePlan {
    pub(super) fn matches(&self, ids:&[u32], token:u64)->bool {
        let root=&self.nodes[0].receipt;
        token==self.token && ids.len()==4 && ids[2]==root.storage && ids[3]==root.id
    }
    pub(super) fn invalidate(&self, admission:&mut Admission) {
        let storage=self.nodes[0].receipt.storage;
        admission.tickets.retain(|_,r|r.storage!=storage||!self.ids.contains(&r.id));
        admission.visited.retain(|&(s,id),_|s!=storage||!self.ids.contains(&id));
        admission.invalidate_listing();
    }
    pub(super) fn summary(&self)->Value {
        let mut value=self.counts.json();
        value["token"]=Value::String(self.token.to_string());
        value
    }
}
pub(super) fn plan_delete(device:&Device, root:Receipt, token:u64)->Result<DeletePlan> {
    if !root.folder {return Err(rejected("Tree deletion requires a folder; select a file for ordinary deletion"));}
    parent_receipt(device,&root,false,4)?;
    let mut ids=HashSet::new();
    ids.insert(root.id);
    let mut names=root.name.len();
    let mut counts=Counts::default();
    counts.add(true,0,false)?;
    let mut nodes=vec![DeleteNode{receipt:root,depth:0,children:0..0}];
    // Breadth-first layout stores direct child ranges contiguously. Reversing
    // that order yields descendants before parents, without a recursive stack.
    let mut cursor=0;
    while cursor<nodes.len() {
        cancelled()?;
        if nodes[cursor].receipt.folder {
            let (storage,parent,depth)=(nodes[cursor].receipt.storage,nodes[cursor].receipt.id,nodes[cursor].depth+1);
            let rows=strict_listing(device,storage,parent)?;
            check_names(&rows)?;
            let start=nodes.len();
            for e in &rows.entries {
                if e.flags&4!=0 {return Err(rejected("Tree includes a read-only/deletion-restricted object"));}
                ids.try_reserve(1).map_err(|_|rejected("MTP tree ID set exceeds capacity"))?;
                if !ids.insert(e.reserved) {return Err(rejected("MTP tree repeats an object ID or contains a cycle"));}
                let r=receipt_at(&rows,storage,parent,e)?;
                bound(&mut names,r.name.len(),nodes.len(),depth)?;
                counts.add(r.folder,r.size,placeholder_size(r.size))?;
                nodes.try_reserve(1).map_err(|_|rejected("MTP tree plan exceeds capacity"))?;
                nodes.push(DeleteNode{receipt:r,depth,children:0..0});
            }
            nodes[cursor].children=start..nodes.len();
        }
        cursor+=1;
    }
    Ok(DeletePlan{token,nodes,ids,counts})
}
fn revalidate_plan(device:&Device,plan:&DeletePlan)->Result<()> {
    parent_receipt(device,&plan.nodes[0].receipt,false,4)?;
    // Full read-only second pass before the first deletion. A changed child
    // count, receipt, storage or name aborts the entire preflight.
    for node in &plan.nodes {
        cancelled()?;
        if !node.receipt.folder {continue;}
        let rows=strict_listing(device,node.receipt.storage,node.receipt.id)?;
        check_names(&rows)?;
        let expected=&plan.nodes[node.children.clone()];
        if expected.len()!=rows.entries.len()
            || rows.entries.iter().zip(expected).any(|(e,n)|e.flags&4!=0||!receipt_matches(&rows,e,&n.receipt)) {
            return Err(rejected("Folder contents changed since the deletion plan; no objects were deleted"));
        }
    }
    Ok(())
}
pub(super) fn delete_tree(device:&Device,plan:DeletePlan,mut progress:Option<&mut Progress<'_>>)->Result<Value> {
    let mut done=Counts::default();
    let total=plan.counts.total();
    revalidate_plan(device,&plan).map_err(|e|done.partial(e))?;
    for node in plan.nodes.iter().rev() {
        let result=(||->Result<()>{
            cancelled()?;
            let r=&node.receipt;
            // Own child deletes can change folder timestamps. Refresh that
            // folder's exact current receipt only after those verified child
            // operations, retaining its immutable object identity.
            let refreshed;
            let expected=if r.folder && !node.children.is_empty() {
                refreshed=parent_receipt(device,r,true,4)?;
                &refreshed
            }else {r};
            // The native op verifies exact storage/parent/name/type/size/mtime
            // immediately, and never issues a folder Delete_Object unless
            // the device's fresh child listing is empty.
            device.request_checked(expected.storage,expected.id,5,-1,None,0,
                expected.parent,Some(expected),None)?;
            // The device acknowledged this exact object. Each ancestor is
            // subsequently checked for emptiness; avoid O(n²) full sibling
            // rescans after every file. Verify the final root disappearance.
            done.add(r.folder,r.size,placeholder_size(r.size))?;
            report(&mut progress,done.total(),total)
        })();
        if let Err(e)=result {return Err(done.partial(e));}
    }
    let root=&plan.nodes[0].receipt;
    let remaining=strict_listing(device,root.storage,root.parent).map_err(|e|done.partial(e))?;
    if remaining.entries.binary_search_by_key(&root.id,|e|e.reserved).is_ok() {
        return Err(done.partial(rejected("Device did not confirm removal of the tree root")));
    }
    Ok(done.json())
}

#[repr(C)]
struct OpenHow { flags:u64, mode:u64, resolve:u64 }
const NO_XDEV:u64=0x01;
const NO_MAGICLINKS:u64=0x02;
const NO_SYMLINKS:u64=0x04;
const BENEATH:u64=0x08;
fn open_path(dir:i32, name:&CStr, flags:i32, resolve:u64)->Result<File> {
    let how=OpenHow{flags:flags as u64,mode:0,resolve};
    // Never fall back to a path-based traversal if the kernel cannot enforce
    // the descriptor-relative no-symlink/mount policy.
    let fd=unsafe {libc::syscall(libc::SYS_openat2,dir,name.as_ptr(),
        &how as *const OpenHow,std::mem::size_of::<OpenHow>())};
    if fd<0 {return Err(rejected(format!("Cannot safely open upload tree entry: {}",io::Error::last_os_error())));}
    Ok(unsafe{File::from_raw_fd(fd as i32)})
}
fn child_fd(dir:&File,name:&str)->Result<File> {
    let name=basename(name)?;
    open_path(dir.as_raw_fd(),&name,libc::O_PATH|libc::O_NOFOLLOW|libc::O_CLOEXEC,
        NO_XDEV|NO_MAGICLINKS|NO_SYMLINKS|BENEATH)
}
#[derive(Clone,Copy,PartialEq,Eq)]
struct LocalStamp {
    dev:u64,ino:u64,mode:u32,size:u64,mtime:i64,mtime_ns:i64,ctime:i64,ctime_ns:i64,
}
impl LocalStamp {
    fn from(meta:&fs::Metadata)->Self {
        Self{dev:meta.dev(),ino:meta.ino(),mode:meta.mode(),size:meta.size(),
            mtime:meta.mtime(),mtime_ns:meta.mtime_nsec(),ctime:meta.ctime(),ctime_ns:meta.ctime_nsec()}
    }
    fn folder(self)->bool {self.mode&libc::S_IFMT==libc::S_IFDIR}
    fn regular(self)->bool {self.mode&libc::S_IFMT==libc::S_IFREG}
}
struct LocalNode {parent:Option<usize>, name:String, stamp:LocalStamp, depth:usize}
struct LocalTree {root:File,nodes:Vec<LocalNode>,counts:Counts}
fn stamp(file:&File)->Result<LocalStamp> {
    file.metadata().map(|m|LocalStamp::from(&m)).map_err(|e|rejected(e.to_string()))
}
impl LocalTree {
    fn open_node(&self,index:usize)->Result<File> {
        let mut chain=Vec::new();
        let mut at=index;
        while let Some(parent)=self.nodes[at].parent {
            chain.push(at);
            at=parent;
        }
        let mut node=self.root.try_clone().map_err(|e|rejected(e.to_string()))?;
        if stamp(&node)?!=self.nodes[0].stamp {return Err(rejected("Local upload root changed after planning"));}
        for i in chain.into_iter().rev() {
            node=child_fd(&node,&self.nodes[i].name)?;
            if stamp(&node)?!=self.nodes[i].stamp {
                return Err(rejected("Local upload tree changed after planning"));
            }
        }
        Ok(node)
    }
}
fn scan_local(path:&Path)->Result<LocalTree> {
    if !path.is_absolute(){return Err(rejected("Upload tree source must be an absolute path"));}
    let name=path.file_name().and_then(|n|n.to_str()).ok_or_else(||rejected("Invalid upload folder name"))?;
    basename(name)?;
    let path_c=CString::new(path.as_os_str().as_bytes()).map_err(|_|rejected("Invalid upload tree path"))?;
    let root=open_path(libc::AT_FDCWD,&path_c,libc::O_PATH|libc::O_DIRECTORY|libc::O_NOFOLLOW|libc::O_CLOEXEC,
        NO_MAGICLINKS|NO_SYMLINKS)?;
    let root_stamp=stamp(&root)?;
    if !root_stamp.folder(){return Err(rejected("Upload tree source is not a directory"));}
    let mut counts=Counts::default();
    counts.add(true,0,false)?;
    let mut tree=LocalTree{root,nodes:vec![LocalNode{parent:None,name:name.to_owned(),stamp:root_stamp,depth:0}],counts};
    let mut names=name.len();
    let mut cursor=0;
    // Preflight *every* local entry (including hidden entries) before creating
    // even the root device folder. No silently omitted symlink/special file.
    while cursor<tree.nodes.len() {
        cancelled()?;
        if tree.nodes[cursor].stamp.folder() {
            let dir=tree.open_node(cursor)?;
            let depth=tree.nodes[cursor].depth+1;
            let mut children=Vec::new();
            for entry in fs::read_dir(format!("/proc/self/fd/{}",dir.as_raw_fd()))
                .map_err(|e|rejected(e.to_string()))? {
                cancelled()?;
                let name=entry.map_err(|e|rejected(e.to_string()))?.file_name().into_string()
                    .map_err(|_|rejected("Local upload tree contains a non-UTF-8 filename"))?;
                basename(&name)?;
                bound(&mut names,name.len(),tree.nodes.len()+children.len(),depth)?;
                let child=child_fd(&dir,&name)?;
                let child_stamp=stamp(&child)?;
                if child_stamp.dev!=root_stamp.dev||(!child_stamp.folder()&&!child_stamp.regular()){
                    return Err(rejected("Local upload tree contains a symlink, special file, or mount crossing"));
                }
                tree.counts.add(child_stamp.folder(),child_stamp.size,false)?;
                children.try_reserve(1).map_err(|_|rejected("Local upload tree exceeds capacity"))?;
                children.push((name.to_lowercase(),LocalNode{parent:Some(cursor),name,stamp:child_stamp,depth}));
            }
            if stamp(&dir)?!=tree.nodes[cursor].stamp {
                return Err(rejected("Local folder changed during upload preflight"));
            }
            children.sort_unstable_by(|a,b|a.0.cmp(&b.0));
            if children.windows(2).any(|w|w[0].0==w[1].0){
                return Err(rejected("Local tree has colliding case-insensitive names"));
            }
            tree.nodes.try_reserve(children.len()).map_err(|_|rejected("Local upload tree exceeds capacity"))?;
            tree.nodes.extend(children.into_iter().map(|(_,node)|node));
        }
        cursor+=1;
    }
    Ok(tree)
}

fn find_destination(device:&Device,ids:&[u32])->Result<Option<Receipt>> {
    let parent=Admission::parent(ids);
    if parent==ROOT {return Ok(None);}
    let rows=device.request_checked(ids[2],parent,7,-1,None,0,folder_parent(ids),None,None)?;
    let e=rows.entries.first().filter(|e|rows.entries.len()==1&&e.reserved==parent&&e.flags&1!=0)
        .ok_or_else(||rejected("MTP destination folder disappeared or changed"))?;
    if e.flags&128!=0 {return Err(rejected("MTP destination storage is read-only"));}
    Ok(Some(receipt_at(&rows,ids[2],folder_parent(ids),e)?))
}
fn created_object(device:&Device,storage:u32,parent:u32,before:&Rows,created:&Rows,name:&str,folder:bool,size:u64)->Result<Receipt> {
    let id=created.entries.first().filter(|_|created.entries.len()==1).map(|e|e.reserved)
        .ok_or_else(||rejected("Device did not report the newly created object ID"))?;
    if id==0||id==ROOT||before.entries.binary_search_by_key(&id,|e|e.reserved).is_ok(){
        return Err(rejected("Device returned an existing or invalid object handle for a new tree entry"));
    }
    let rows=device.request_checked(storage,id,7,-1,None,0,parent,None,None)?;
    let e=rows.entries.first().filter(|e|rows.entries.len()==1&&e.reserved==id)
        .ok_or_else(||rejected("Device did not confirm the new tree object"))?;
    let receipt=receipt_at(&rows,storage,parent,e)?;
    if receipt.name!=name.as_bytes()||receipt.folder!=folder||(!folder&&receipt.size!=size){
        return Err(rejected("Device did not confirm the expected filename, type, or exact size"));
    }
    Ok(receipt)
}
pub(super) fn upload_tree(device:&Device,ids:&[u32],path:&Path,mut progress:Option<&mut Progress<'_>>,attempted:&mut bool)->Result<Value> {
    let tree=scan_local(path)?;
    let mut done=Counts::default();
    let total=tree.counts.total();
    let destination=find_destination(device,ids)?;
    let root_parent=Admission::parent(ids);
    // Root cannot merge/overwrite an existing remote folder. Every child
    // destination will be newly created by this operation and checked again
    // for collisions just before the individual native write.
    strict_listing(device,ids[2],root_parent)?.check_name(&tree.nodes[0].name,None)?;
    let mut remote:Vec<Option<Receipt>>=Vec::new();
    remote.try_reserve_exact(tree.nodes.len()).map_err(|_|rejected("Tree destination receipts exceed capacity"))?;
    remote.resize_with(tree.nodes.len(),||None);
    for (i,node) in tree.nodes.iter().enumerate(){
        let result=(||->Result<()>{
            cancelled()?;
            let local=tree.open_node(i)?;
            let target=match node.parent {
                Some(p)=>Some(remote[p].as_ref().ok_or_else(||rejected("Missing verified destination parent"))?),
                None=>destination.as_ref(),
            };
            let current=target.map(|r|parent_receipt(device,r,true,128)).transpose()?;
            let parent=current.as_ref().map_or(ROOT,|r|r.id);
            let expected_parent=current.as_ref().map_or(ROOT,|r|r.parent);
            let before=strict_listing(device,ids[2],parent)?;
            before.check_name(&node.name,None)?;
            let name=basename(&node.name)?;
            if node.stamp.folder(){
                *attempted=true;
                let created=device.request_checked(ids[2],parent,3,-1,Some(&name),0,
                    expected_parent,current.as_ref(),None)?;
                remote[i]=Some(created_object(device,ids[2],parent,&before,&created,&node.name,true,0)?);
                done.add(true,0,false)?;
            }else{
                // Open the exact pinned regular inode, not its former path.
                // A swapped directory or special file can never reach libmtp.
                let file=File::open(format!("/proc/self/fd/{}",local.as_raw_fd())).map_err(|e|rejected(e.to_string()))?;
                if stamp(&file)?!=node.stamp {return Err(rejected("Local file changed before tree upload"));}
                *attempted=true;
                let created=device.request_checked(ids[2],parent,2,file.as_raw_fd(),Some(&name),node.stamp.size,
                    expected_parent,current.as_ref(),None)?;
                created_object(device,ids[2],parent,&before,&created,&node.name,false,node.stamp.size)?;
                if stamp(&file)?!=node.stamp {return Err(rejected("Local file changed during tree upload; refresh device copy"));}
                done.add(false,node.stamp.size,false)?;
            }
            report(&mut progress,done.total(),total)
        })();
        if let Err(e)=result {return Err(done.partial(e));}
    }
    Ok(done.json())
}
