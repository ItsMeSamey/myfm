//! Optional source-only FUSE archive transport. No extraction or durable cache.
//! The mount is a private read-only view of one selected archive group.
use super::*;
use serde_json::Value;
use std::collections::{BTreeSet, HashMap};
use std::mem;
use std::os::unix::fs::PermissionsExt;

const NODE_LIMIT: usize = 10_000;
const OPEN_LIMIT: usize = 16;
const DECODER_LIMIT: usize = 2;
const READ_LIMIT: usize = 1024 * 1024;
const NAME_BUDGET: usize = 8 * 1024 * 1024;
const MAX_REPLAY: u64 = 256 * 1024 * 1024;
const MAX_MEMBER_REPLAY: u64 = 128 * 1024 * 1024;
const MAX_TOTAL_DECODE: u64 = 8 * 1024 * 1024 * 1024;
const MAX_RESTARTS: u64 = 64;
const MAX_INDEX_DECLARED: u64 = 512 * 1024 * 1024;

#[derive(Clone)]
struct Node {
    member: String,
    dir: bool,
    size: u64,
    time: i64,
    explicit: bool,
}
struct Handle {
    member: String,
    size: u64,
    offset: u64,
    reader: Option<Reader>,
    touched: u64,
}
struct Mount {
    source: File,
    identity: String,
    archive_name: String,
    nested: Vec<String>,
    nodes: BTreeMap<String, Node>,
    children: BTreeMap<String, Vec<CString>>,
    handles: HashMap<u64, Handle>,
    sequence: u64,
    clock: u64,
    decoded: u64,
    replayed: u64,
    served: u64,
    restarts: u64,
}

fn identity(meta: &fs::Metadata) -> String {
    format!(
        "{}:{}:{}:{}:{}:{}:{}",
        meta.dev(),
        meta.ino(),
        meta.ctime(),
        meta.ctime_nsec(),
        meta.size(),
        meta.mtime(),
        meta.mtime_nsec()
    )
}
fn check_source(source: &File, expected: &str) -> Result<(), String> {
    let meta = source.metadata().map_err(|e| e.to_string())?;
    if !meta.is_file() || identity(&meta) != expected {
        return Err("Archive changed after the drag selection".into());
    }
    Ok(())
}
fn source_reader(source: &File, name: &str, nested: &[String]) -> Result<Reader, String> {
    let mut reader = Reader::pinned(source, name)?;
    for member in nested {
        reader = reader.nested(member)?;
    }
    Ok(reader)
}
fn dir() -> Node {
    Node {
        member: String::new(),
        dir: true,
        size: 0,
        time: 0,
        explicit: false,
    }
}

fn insert_node(
    nodes: &mut BTreeMap<String, Node>,
    path: String,
    node: Node,
    names: &mut usize,
) -> Result<(), String> {
    if let Some(old) = nodes.get_mut(&path) {
        if !old.dir || !node.dir || (old.explicit && node.explicit) {
            return Err("Conflicting or duplicate archive entry".into());
        }
        if node.explicit {
            *old = node;
        }
        return Ok(());
    }
    if nodes.len() >= NODE_LIMIT || path.len() > 4096 {
        return Err("Archive streaming index exceeds its limit".into());
    }
    *names = names
        .checked_add(path.len() + node.member.len())
        .filter(|n| *n <= NAME_BUDGET)
        .ok_or("Archive streaming metadata exceeds its limit")?;
    nodes.insert(path, node);
    Ok(())
}
fn index(
    source: &File,
    name: &str,
    nested: &[String],
    selected: &BTreeMap<String, bool>,
) -> Result<BTreeMap<String, Node>, String> {
    // Solid/filtered and nested archives can require replaying an entire
    // enclosing stream for each seek. Use the existing bounded export
    // before advertising any mount for those formats.
    if !nested.is_empty() {
        return Err("Nested archive streaming requires bounded export".into());
    }
    let mut reader = source_reader(source, name, nested)?;
    reader.require_stream_metadata = true;
    let mut declared = 0u64;
    let mut nodes = BTreeMap::from([("/".into(), dir())]);
    let mut names = 0;
    let mut found = BTreeSet::new();
    while let Some(h) = reader.next()? {
        // Raw compressed streams do not necessarily have a usable stat size.
        // They retain the pre-existing extraction fallback.
        let format = unsafe { archive_format(reader.a) } & 0xff0000;
        if !matches!(format, 0x30000 | 0x50000)
            || (0..unsafe { archive_filter_count(reader.a) })
                .any(|i| unsafe { archive_filter_code(reader.a, i) } > FILTER_NONE)
        {
            return Err("Archive format requires bounded export".into());
        }
        declared = declared
            .checked_add(h.size)
            .filter(|n| *n <= MAX_INDEX_DECLARED)
            .ok_or("Archive index exceeds streaming replay limit")?;
        let mut ancestor = h.path.as_str();
        let root = loop {
            if let Some(is_dir) = selected.get(ancestor) {
                break Some((ancestor, *is_dir));
            }
            let Some((parent, _)) = ancestor.rsplit_once('/') else {
                break None;
            };
            ancestor = parent;
        };
        let Some((root, is_dir)) = root else {
            // A regular ancestor of a selected item would be an ambiguous
            // file/directory collision, regardless of archive ordering.
            if h.regular && selected.keys().any(|key| below(key, &h.path)) {
                return Err("Archive file/directory conflict".into());
            }
            continue;
        };
        let suffix = &h.path[root.len()..];
        if (!is_dir && (!suffix.is_empty() || !h.regular))
            || (is_dir && suffix.is_empty() && !h.dir)
        {
            return Err("Archive selection type changed".into());
        }
        let base = root.rsplit('/').next().ok_or("Invalid archive selection")?;
        let path = format!("/{base}{suffix}");
        let mut parent = path.as_str();
        while let Some((prefix, _)) = parent.rsplit_once('/') {
            if prefix.is_empty() {
                break;
            }
            insert_node(&mut nodes, prefix.to_owned(), dir(), &mut names)?;
            parent = prefix;
        }
        if h.regular && h.size > MAX_MEMBER_REPLAY {
            return Err("Archive streamed member exceeds size limit".into());
        }
        if h.regular && h.size == 0 {
            // The kernel never asks for bytes from a file advertised as
            // empty. Check its terminal decoder status before publishing it.
            let mut byte = [0u8; 1];
            if read_member(&mut reader, &mut byte)
                .map_err(|_| "Cannot validate empty archive member")?
                != 0
            {
                return Err("Archive member size does not match its data".into());
            }
        }
        found.insert(root.to_owned());
        insert_node(
            &mut nodes,
            path,
            Node {
                member: h.path,
                dir: h.dir,
                size: if h.dir { 0 } else { h.size },
                time: h.time,
                explicit: true,
            },
            &mut names,
        )?;
    }
    if reader.skipped > 0 {
        return Err("Archive contains unsupported or unsafe entries".into());
    }
    reader.finish()?;
    if found.len() != selected.len() {
        return Err("Archive selection is missing".into());
    }
    if nodes.values().filter(|n| !n.dir).count() > MAX_RESTARTS as usize {
        return Err("Archive group requires bounded export".into());
    }
    Ok(nodes)
}

impl Mount {
    fn new(payload: &str) -> Result<Self, String> {
        if payload.len() > 512 * 1024 {
            return Err("Archive drag metadata too large".into());
        }
        let items: Value =
            serde_json::from_str(payload).map_err(|_| "Invalid archive selection")?;
        let items = items
            .as_array()
            .filter(|v| !v.is_empty() && v.len() <= 64)
            .ok_or("Invalid archive selection count")?;
        let mut selected = BTreeMap::new();
        let mut basenames = HashSet::new();
        let mut first: Option<(Location, String)> = None;
        for item in items {
            let loc = parse(item["uri"].as_str().ok_or("Missing archive URI")?)?;
            let expected = item["identity"]
                .as_str()
                .ok_or("Missing archive identity")?;
            let is_dir = match item["kind"].as_str() {
                Some("directory") => true,
                Some("file") => false,
                _ => return Err("Invalid archive selection type".into()),
            };
            let base = loc
                .member
                .rsplit('/')
                .next()
                .filter(|s| !s.is_empty())
                .ok_or("Invalid archive entry name")?;
            if !basenames.insert(base.to_owned())
                || selected.insert(loc.member.clone(), is_dir).is_some()
            {
                return Err("Duplicate archive selection".into());
            }
            if let Some((old, old_id)) = &first {
                if old.outer != loc.outer || old.nested != loc.nested || old_id != expected {
                    return Err("One streamed mount must use a single archive".into());
                }
            } else {
                first = Some((loc, expected.to_owned()));
            }
        }
        for a in selected.keys() {
            if selected.keys().any(|b| below(a, b)) {
                return Err("Overlapping archive selection".into());
            }
        }
        let (location, identity) = first.ok_or("Missing archive")?;
        let source = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_PATH | libc::O_CLOEXEC)
            .open(&location.outer)
            .map_err(|e| e.to_string())?;
        check_source(&source, &identity)?;
        let archive_name = location
            .outer
            .file_name()
            .and_then(|v| v.to_str())
            .ok_or("Invalid archive name")?
            .to_owned();
        let nodes = index(&source, &archive_name, &location.nested, &selected)?;
        check_source(&source, &identity)?;
        let mut children = BTreeMap::<String, Vec<CString>>::new();
        for path in nodes.keys().filter(|p| p.as_str() != "/") {
            let (parent, base) = path.rsplit_once('/').ok_or("Invalid indexed path")?;
            let parent = if parent.is_empty() { "/" } else { parent };
            children
                .entry(parent.to_owned())
                .or_default()
                .push(CString::new(base).map_err(|_| "Invalid indexed name")?);
        }
        Ok(Self {
            source,
            identity,
            archive_name,
            nested: location.nested,
            nodes,
            children,
            handles: HashMap::new(),
            sequence: 0,
            clock: 0,
            decoded: 0,
            replayed: 0,
            served: 0,
            restarts: 0,
        })
    }
    fn verify(&self) -> Result<(), i32> {
        check_source(&self.source, &self.identity).map_err(|_| -libc::ESTALE)
    }
    fn reader(&self, member: &str, size: u64) -> Result<Reader, i32> {
        self.verify()?;
        let mut reader = source_reader(&self.source, &self.archive_name, &self.nested)
            .map_err(|_| -libc::EIO)?;
        let header = reader.find(member).map_err(|_| -libc::EIO)?;
        if header.size != size {
            return Err(-libc::ESTALE);
        }
        Ok(reader)
    }
    fn read(&mut self, id: u64, target: &mut [u8], offset: u64) -> Result<usize, i32> {
        self.verify()?;
        let mut handle = self.handles.remove(&id).ok_or(-libc::EBADF)?;
        self.clock = self.clock.saturating_add(1);
        handle.touched = self.clock;
        let result = (|| {
            if offset >= handle.size || target.is_empty() {
                return Ok(0);
            }
            let restart = offset < handle.offset || handle.reader.is_none();
            let skip = if restart {
                offset
            } else {
                offset - handle.offset
            };
            let len = target.len().min((handle.size - offset) as usize);
            if skip > MAX_MEMBER_REPLAY
                || self.replayed.saturating_add(skip) > MAX_REPLAY
                || self.decoded.saturating_add(skip).saturating_add(len as u64) > MAX_TOTAL_DECODE
            {
                return Err(-libc::EOVERFLOW);
            }
            if restart {
                if handle.reader.is_none()
                    && self.handles.values().filter(|h| h.reader.is_some()).count() >= DECODER_LIMIT
                {
                    if let Some(old) = self
                        .handles
                        .values_mut()
                        .filter(|h| h.reader.is_some())
                        .min_by_key(|h| h.touched)
                    {
                        old.reader = None;
                        old.offset = 0;
                    }
                }
                if self.restarts >= MAX_RESTARTS {
                    return Err(-libc::EOVERFLOW);
                }
                self.restarts += 1;
                handle.reader = Some(self.reader(&handle.member, handle.size)?);
                handle.offset = 0;
            }
            let reader = handle.reader.as_mut().ok_or(-libc::EIO)?;
            // libarchive cannot cheaply seek in every compression format.
            // Sequential consumers retain one decoder; backward seeks restart
            // it, and forward gaps are discarded into bounded scratch RAM.
            let mut scratch = [0u8; BLOCK];
            while handle.offset < offset {
                let n = (offset - handle.offset).min(BLOCK as u64) as usize;
                let got = read_member(reader, &mut scratch[..n])?;
                if got == 0 {
                    return Err(-libc::EIO);
                }
                handle.offset += got as u64;
                self.decoded += got as u64;
                self.replayed += got as u64;
            }
            let mut total = 0;
            while total < len {
                let got = read_member(reader, &mut target[total..len])?;
                if got == 0 {
                    return Err(-libc::EIO);
                }
                total += got;
                handle.offset += got as u64;
                self.decoded += got as u64;
            }
            if handle.offset == handle.size {
                if read_member(reader, &mut scratch[..1])? != 0 {
                    return Err(-libc::EIO);
                }
                if let Some(reader) = handle.reader.take() {
                    reader.finish().map_err(|_| -libc::EIO)?;
                }
            }
            self.verify()?;
            self.served += total as u64;
            Ok(total)
        })();
        if result.is_err() {
            handle.reader = None;
            handle.offset = 0;
        }
        self.handles.insert(id, handle);
        result
    }
}
fn read_member(reader: &mut Reader, output: &mut [u8]) -> Result<usize, i32> {
    check_cancel().map_err(|_| -libc::EINTR)?;
    let count = unsafe { archive_read_data(reader.a, output.as_mut_ptr().cast(), output.len()) };
    if count < 0 || count as usize > output.len() {
        Err(-libc::EIO)
    } else {
        Ok(count as usize)
    }
}
fn with_state(data: *mut c_void, action: impl FnOnce(&mut Mount) -> Result<i32, i32>) -> i32 {
    if data.is_null() {
        return -libc::EIO;
    }
    // FUSE runs in single-thread mode; no Rust reference crosses a callback.
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        action(unsafe { &mut *data.cast::<Mount>() })
    }));
    match result {
        Ok(Ok(code)) | Ok(Err(code)) => code,
        Err(_) => -libc::EIO,
    }
}
// Caller must keep the NUL-terminated FUSE request path alive for the result.
unsafe fn path<'a>(ptr: *const c_char) -> Result<&'a str, i32> {
    if ptr.is_null() {
        return Err(-libc::EINVAL);
    }
    // Used only within callback; never stored.
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .map_err(|_| -libc::ENOENT)
}
#[unsafe(no_mangle)]
extern "C" fn myfm_vfs_attr(data: *mut c_void, raw: *const c_char, out: *mut libc::stat) -> i32 {
    with_state(data, |s| {
        s.verify()?;
        let node = s.nodes.get(unsafe { path(raw)? }).ok_or(-libc::ENOENT)?;
        if out.is_null() {
            return Err(-libc::EINVAL);
        }
        let mut st: libc::stat = unsafe { mem::zeroed() };
        st.st_mode = if node.dir {
            libc::S_IFDIR | 0o500
        } else {
            libc::S_IFREG | 0o400
        };
        st.st_uid = unsafe { libc::geteuid() };
        st.st_gid = unsafe { libc::getegid() };
        st.st_nlink = if node.dir { 2 } else { 1 };
        st.st_size = node.size as libc::off_t;
        st.st_mtime = node.time as libc::time_t;
        st.st_blksize = BLOCK as _;
        st.st_blocks = ((node.size + 511) / 512) as _;
        unsafe {
            out.write(st);
        }
        Ok(0)
    })
}
type Fill =
    unsafe extern "C" fn(*mut c_void, *const c_char, *const libc::stat, libc::off_t, i32) -> i32;
#[unsafe(no_mangle)]
extern "C" fn myfm_vfs_list(
    data: *mut c_void,
    raw: *const c_char,
    buf: *mut c_void,
    fill: Option<Fill>,
    offset: libc::off_t,
) -> i32 {
    with_state(data, |s| {
        s.verify()?;
        let path = unsafe { path(raw)? };
        if !s.nodes.get(path).ok_or(-libc::ENOENT)?.dir {
            return Err(-libc::ENOTDIR);
        }
        if offset < 0 {
            return Err(-libc::EINVAL);
        }
        let fill = fill.ok_or(-libc::EINVAL)?;
        let children = s.children.get(path).map(Vec::as_slice).unwrap_or(&[]);
        let entries = [c".", c".."]
            .into_iter()
            .chain(children.iter().map(|name| name.as_c_str()));
        for (i, name) in entries.enumerate().skip(offset as usize) {
            if unsafe { fill(buf, name.as_ptr(), ptr::null(), (i + 1) as _, 0) } != 0 {
                break;
            }
        }
        Ok(0)
    })
}
#[unsafe(no_mangle)]
extern "C" fn myfm_vfs_open(data: *mut c_void, raw: *const c_char, out: *mut u64) -> i32 {
    with_state(data, |s| {
        s.verify()?;
        if out.is_null() {
            return Err(-libc::EINVAL);
        }
        let node = s.nodes.get(unsafe { path(raw)? }).ok_or(-libc::ENOENT)?;
        if node.dir {
            return Err(-libc::EISDIR);
        }
        if s.handles.len() >= OPEN_LIMIT {
            return Err(-libc::EMFILE);
        }
        let id = s.sequence.checked_add(1).ok_or(-libc::EMFILE)?;
        s.sequence = id;
        s.handles.insert(
            id,
            Handle {
                member: node.member.clone(),
                size: node.size,
                offset: 0,
                reader: None,
                touched: 0,
            },
        );
        unsafe {
            out.write(id);
        }
        Ok(0)
    })
}
#[unsafe(no_mangle)]
extern "C" fn myfm_vfs_read(
    data: *mut c_void,
    handle: u64,
    buffer: *mut c_char,
    len: usize,
    offset: libc::off_t,
) -> i32 {
    with_state(data, |s| {
        if len == 0 {
            return Ok(0);
        }
        if buffer.is_null() || offset < 0 {
            return Err(-libc::EINVAL);
        }
        if len > READ_LIMIT {
            return Err(-libc::EIO);
        }
        // The kernel's output buffer need not contain initialized bytes.
        unsafe {
            ptr::write_bytes(buffer, 0, len);
        }
        let out = unsafe { std::slice::from_raw_parts_mut(buffer.cast::<u8>(), len) };
        s.read(handle, out, offset as u64).map(|n| n as i32)
    })
}
#[unsafe(no_mangle)]
extern "C" fn myfm_vfs_release(data: *mut c_void, handle: u64) -> i32 {
    with_state(data, |s| {
        s.handles.remove(&handle).ok_or(-libc::EBADF)?;
        Ok(0)
    })
}
unsafe extern "C" {
    fn myfm_archive_fuse(mount: *const c_char, state: *mut c_void, control: i32) -> i32;
    fn myfm_archive_fuse_cancel();
    fn myfm_archive_fuse_accept();
    fn myfm_archive_fuse_available() -> i32;
}
struct EmptyDir {
    path: PathBuf,
    dev: u64,
    ino: u64,
}
impl EmptyDir {
    fn new(path: &Path) -> Result<Self, String> {
        let meta = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
        if !path.is_absolute()
            || !meta.is_dir()
            || meta.uid() != unsafe { libc::geteuid() }
            || meta.permissions().mode() & 0o777 != 0o700
        {
            return Err("Archive streaming needs a private directory".into());
        }
        Ok(Self {
            path: path.to_owned(),
            dev: meta.dev(),
            ino: meta.ino(),
        })
    }
    fn verify(&self) -> Result<(), String> {
        let meta = fs::symlink_metadata(&self.path).map_err(|e| e.to_string())?;
        if !meta.is_dir()
            || meta.uid() != unsafe { libc::geteuid() }
            || meta.permissions().mode() & 0o777 != 0o700
            || (meta.dev(), meta.ino()) != (self.dev, self.ino)
        {
            return Err("Private archive stream directory changed".into());
        }
        Ok(())
    }
}
impl Drop for EmptyDir {
    fn drop(&mut self) {
        // Only remove our original empty inode after libfuse has unmounted.
        if fs::symlink_metadata(&self.path)
            .is_ok_and(|m| m.is_dir() && (m.dev(), m.ino()) == (self.dev, self.ino))
        {
            let _ = fs::remove_dir(&self.path);
        }
    }
}
pub(super) fn mount(path: &Path, payload: &str, control: &Path) -> Result<(), String> {
    use std::io::Read;
    use std::net::Shutdown;
    use std::os::linux::net::SocketAddrExt;
    use std::os::unix::net::{SocketAddr, UnixDatagram, UnixStream};
    let parent = path.parent().ok_or("Missing private mount parent")?;
    if path.file_name().and_then(|n| n.to_str()) != Some("files")
        || control != parent.join("control")
        || !parent
            .file_name()
            .and_then(|n| n.to_str())
            .is_some_and(|n| n.starts_with("myfm-stream-"))
    {
        return Err("Invalid archive stream lease paths".into());
    }
    let _parent_guard = EmptyDir::new(parent)?;
    let _mount_guard = EmptyDir::new(path)?;
    // Only a caller-created empty private directory; never mount over data.
    if fs::read_dir(path)
        .map_err(|e| e.to_string())?
        .next()
        .is_some()
    {
        return Err("Archive streaming needs an empty private mount directory".into());
    }
    let target = CString::new(path.as_os_str().as_bytes()).map_err(|_| "Invalid mount path")?;
    let socket = UnixStream::connect(control).map_err(|e| e.to_string())?;
    let mut credential: libc::ucred = unsafe { mem::zeroed() };
    let mut credential_size = mem::size_of::<libc::ucred>() as libc::socklen_t;
    if unsafe {
        libc::getsockopt(
            socket.as_raw_fd(),
            libc::SOL_SOCKET,
            libc::SO_PEERCRED,
            (&mut credential as *mut libc::ucred).cast(),
            &mut credential_size,
        )
    } != 0
        || credential_size as usize != mem::size_of::<libc::ucred>()
        || credential.uid != unsafe { libc::geteuid() }
    {
        return Err("Archive stream controller credential mismatch".into());
    }
    if unsafe { myfm_archive_fuse_available() } == 0 {
        return Err("Optional archive FUSE helper unavailable".into());
    }
    // An abstract Unix socket is an automatically released process slot.
    // The limit covers accepted helpers even across MyFM restarts, without
    // a lock file, persistent index or a resident daemon.
    let _slot = (0..4)
        .find_map(|i| {
            let name = format!("myfm-archive-stream-{}-{i}", unsafe { libc::geteuid() });
            let addr = SocketAddr::from_abstract_name(name.as_bytes()).ok()?;
            UnixDatagram::bind_addr(&addr).ok()
        })
        .ok_or("Archive stream lease quota reached")?;
    // libarchive decoders may honor archive-specified dictionaries. A
    // separate helper must not let an unusually large dictionary consume
    // the desktop's memory. Preserve any stricter inherited limit.
    let mut limit = libc::rlimit {
        rlim_cur: 0,
        rlim_max: 0,
    };
    if unsafe { libc::getrlimit(libc::RLIMIT_AS, &mut limit) } != 0 {
        return Err("Cannot query archive helper memory limit".into());
    }
    limit.rlim_cur = limit.rlim_cur.min(384 * 1024 * 1024);
    if unsafe { libc::setrlimit(libc::RLIMIT_AS, &limit) } != 0 {
        return Err("Cannot bound archive helper memory".into());
    }
    let mut peer = socket.try_clone().map_err(|e| e.to_string())?;
    let finished = std::sync::Arc::new(AtomicBool::new(false));
    let task_done = finished.clone();
    let mount_started = std::sync::Arc::new(AtomicBool::new(false));
    let started = mount_started.clone();
    let watcher = std::thread::Builder::new()
        .name("archive-drag-control".into())
        .spawn(move || {
            let mut accepted = false;
            let mut bytes = [0u8; 8];
            let mut cancel = false;
            loop {
                match peer.read(&mut bytes) {
                    Ok(0) => {
                        cancel = !accepted;
                        break;
                    }
                    Ok(n) => {
                        for &b in &bytes[..n] {
                            if b == b'A' {
                                accepted = true;
                                unsafe {
                                    myfm_archive_fuse_accept();
                                }
                            }
                            if b == b'C' {
                                cancel = true;
                                break;
                            }
                        }
                    }
                    Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                    Err(_) => {
                        cancel = !accepted;
                        break;
                    }
                }
                if cancel {
                    break;
                }
            }
            if cancel && !task_done.load(Ordering::Acquire) {
                if !started.load(Ordering::Acquire) {
                    CANCELLED.store(true, Ordering::Relaxed);
                }
                unsafe {
                    myfm_archive_fuse_cancel();
                }
            }
        })
        .map_err(|e| e.to_string())?;
    let result = (|| {
        let mut state = Mount::new(payload)?;
        // Indexing may take time. Recheck both original inodes and mount
        // emptiness immediately before passing the path to libfuse.
        _parent_guard.verify()?;
        _mount_guard.verify()?;
        if fs::read_dir(path)
            .map_err(|e| e.to_string())?
            .next()
            .is_some()
        {
            return Err("Private archive stream mount is no longer empty".into());
        }
        mount_started.store(true, Ordering::Release);
        check_cancel()?;
        let result = unsafe {
            myfm_archive_fuse(
                target.as_ptr(),
                (&mut state as *mut Mount).cast(),
                socket.as_raw_fd(),
            )
        };
        #[cfg(any(test, feature="native-qa"))]
        if std::env::var_os("MYFM_TEST_STREAM_MOUNT").as_deref() == Some(std::ffi::OsStr::new("1"))
        {
            eprintln!(
                "STREAM_WORK decoded={} logical={} replayed={} restarts={}",
                state.decoded, state.served, state.replayed, state.restarts
            );
        }
        if result == 0 {
            Ok(())
        } else {
            Err(format!("Archive streaming unavailable ({result})"))
        }
    })();
    finished.store(true, Ordering::Release);
    let _ = socket.shutdown(Shutdown::Both);
    let _ = watcher.join();
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    fn append_tar(out: &mut File, name: &str, data: &[u8]) {
        let mut header = [0u8; 512];
        header[..name.len()].copy_from_slice(name.as_bytes());
        header[100..108].copy_from_slice(b"0000600\0");
        header[108..116].copy_from_slice(b"0000000\0");
        header[116..124].copy_from_slice(b"0000000\0");
        header[124..136].copy_from_slice(format!("{:011o}\0", data.len()).as_bytes());
        header[136..148].copy_from_slice(b"00000000000\0");
        header[148..156].fill(b' ');
        header[156] = b'0';
        header[257..263].copy_from_slice(b"ustar\0");
        header[263..265].copy_from_slice(b"00");
        let sum: u32 = header.iter().map(|&b| u32::from(b)).sum();
        header[148..156].copy_from_slice(format!("{sum:06o}\0 ").as_bytes());
        out.write_all(&header).unwrap();
        out.write_all(data).unwrap();
        out.write_all(&vec![0; (512 - data.len() % 512) % 512])
            .unwrap();
    }
    fn payload(path: &Path, item: &str, kind: &str) -> String {
        serde_json::json!([{"uri": format!("archive:/{}!/{item}", path.display()),
            "kind": kind, "identity": identity(&path.metadata().unwrap())}])
        .to_string()
    }
    #[test]
    fn selected_tree_and_seek_without_export() {
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/vfs-fixture")).unwrap();
        let path = stage.0.join("fixture.tar");
        let mut source = create_file(&path).unwrap();
        let bytes: Vec<_> = (0..200_000).map(|v| (v % 251) as u8).collect();
        append_tar(&mut source, "tree/a", &bytes);
        append_tar(&mut source, "tree/empty", b"");
        append_tar(&mut source, "other", b"not selected");
        source.write_all(&[0; 1024]).unwrap();
        drop(source);
        let mut mount = Mount::new(&payload(&path, "tree", "directory")).unwrap();
        assert!(!mount.nodes.contains_key("/other"));
        assert!(mount.nodes["/tree"].dir);
        assert_eq!(mount.nodes["/tree/empty"].size, 0);
        let node = &mount.nodes["/tree/a"];
        mount.handles.insert(
            1,
            Handle {
                member: node.member.clone(),
                size: node.size,
                offset: 0,
                reader: None,
                touched: 0,
            },
        );
        let mut output = [0u8; 64];
        assert_eq!(mount.read(1, &mut output, 80_000).unwrap(), 64);
        assert_eq!(&output, &bytes[80_000..80_064]);
        assert_eq!(mount.read(1, &mut output, 13).unwrap(), 64);
        assert_eq!(&output, &bytes[13..77]);
        assert_eq!(mount.read(1, &mut output, 199_990).unwrap(), 10);
        assert_eq!(&output[..10], &bytes[199_990..]);
        assert!(mount.replayed > 0 && mount.decoded > mount.served);
        mount.replayed = MAX_REPLAY;
        let before = mount.restarts;
        assert_eq!(mount.read(1, &mut output, 100), Err(-libc::EOVERFLOW));
        assert_eq!(mount.restarts, before);

        assert_eq!(fs::read_dir(&stage.0).unwrap().count(), 1);
        OpenOptions::new()
            .append(true)
            .open(&path)
            .unwrap()
            .write_all(b"changed")
            .unwrap();
        assert_eq!(mount.read(1, &mut output, 0), Err(-libc::ESTALE));
    }
    #[test]
    fn encrypted_entry_never_advertised() {
        // Synthetic one-member ZIP: local and central encryption flags are
        // both set. Even before a decoder is opened it cannot be advertised.
        let hex = "504b0304140001000000e471985dc241243503000000030000000400000066696c65616263504b01021403140001000000e471985dc2412435030000000300000004000000000000000000000080010000000066696c65504b0506000000000100010032000000250000000000";
        let mut bytes: Vec<u8> = (0..hex.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap())
            .collect();
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/vfs-encrypted")).unwrap();
        let path = stage.0.join("fixture.zip");
        fs::write(&path, &bytes).unwrap();
        assert!(Mount::new(&payload(&path, "file", "file")).is_err());
        bytes[6] = 0;
        let central = bytes.windows(4).position(|b| b == b"PK\x01\x02").unwrap();
        bytes[central + 8] = 0;
        fs::write(&path, &bytes).unwrap();
        assert!(Mount::new(&payload(&path, "file", "file")).is_ok());
    }
    #[test]
    fn duplicate_or_unsafe_entries_rejected() {
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/vfs-invalid")).unwrap();
        let path = stage.0.join("fixture.tar");
        let mut source = create_file(&path).unwrap();
        append_tar(&mut source, "tree/a", b"one");
        append_tar(&mut source, "tree/a", b"two");
        source.write_all(&[0; 1024]).unwrap();
        drop(source);
        assert!(Mount::new(&payload(&path, "tree", "directory")).is_err());
    }
}
