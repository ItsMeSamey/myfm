//! Bounded LDU selection actions, independent of the shared scan scheduler.
//! Anchored confirmation follows LDU's RootAnchor/ConfirmedTarget approach;
//! the Linux descriptor traversal and mount guard are adapted from MyFM's
//! checked delete. No command performs filesystem I/O on the TUI thread.
use std::{
    ffi::{CString, OsStr},
    fs::{self, File, Metadata, OpenOptions},
    io::{self, Read, Write},
    os::{
        fd::{AsFd, AsRawFd, BorrowedFd, FromRawFd},
        unix::{
            ffi::OsStrExt,
            fs::{MetadataExt, OpenOptionsExt},
        },
    },
    path::{Component, Path, PathBuf},
    sync::{
        Arc, Condvar, Mutex, OnceLock,
        atomic::{AtomicBool, AtomicUsize, Ordering},
        mpsc,
    },
    thread,
    time::Duration,
};
const PREVIEW_LIMIT: usize = 32 * 1024;
const TARGET_LIMIT: usize = 4096;
const PATH_BUDGET: usize = 4 * 1024 * 1024;
const MOUNTINFO_LIMIT: u64 = 8 * 1024 * 1024;
const MAX_DEPTH: usize = 256;

#[derive(Debug)]
pub struct Target {
    pub node: u64,
    pub path: PathBuf, // relative to the anchored check root, never absolute
    pub dev: u64,
    pub ino: u64,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PreviewKind {
    Text,
    Binary,
    Symlink,
    Directory,
    Special,
}
#[derive(Debug)]
pub struct Preview {
    pub kind: PreviewKind,
    pub text: String,
}
#[derive(Debug)]
pub struct DeleteFailure {
    pub message: String,
    pub removed: usize,
    pub cancelled: bool,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Identity {
    dev: u64,
    ino: u64,
    kind: u32,
}
impl Identity {
    fn of(m: &Metadata) -> Self {
        Self {
            dev: m.dev(),
            ino: m.ino(),
            kind: m.mode() & libc::S_IFMT,
        }
    }
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Stamp {
    identity: Identity,
    mode: u32,
    ctime: i64,
    ctime_ns: i64,
    size: u64,
}
impl Stamp {
    fn of(m: &Metadata) -> Self {
        Self {
            identity: Identity::of(m),
            mode: m.mode(),
            ctime: m.ctime(),
            ctime_ns: m.ctime_nsec(),
            size: m.size(),
        }
    }
}
#[derive(Debug)]
struct Anchor {
    file: File,
    identity: Identity,
}
/// Unforgeable, single-use authorization for the exact captured root,
/// parent identity, and target stamp. The UI only gets readonly accessors.
#[derive(Debug)]
pub struct Confirmed {
    node: u64,
    path: PathBuf,
    anchor: Arc<Anchor>,
    parent: Identity,
    stamp: Stamp,
}
impl Confirmed {
    pub fn node(&self) -> u64 {
        self.node
    }
    pub fn path(&self) -> &Path {
        &self.path
    }
}
#[derive(Default, Debug)]
struct ControlState {
    paused: bool,
    cancelled: bool,
}
#[derive(Default, Debug)]
pub struct DeleteControl {
    state: Mutex<ControlState>,
    removed: AtomicUsize,
    wake: Condvar,
}
impl DeleteControl {
    pub fn cancel(&self) {
        self.state
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .cancelled = true;
        self.wake.notify_all();
    }
    pub fn set_paused(&self, paused: bool) {
        self.state.lock().unwrap_or_else(|p| p.into_inner()).paused = paused;
        self.wake.notify_all();
    }
    pub fn removed(&self) -> usize {
        self.removed.load(Ordering::Relaxed)
    }
    fn checkpoint(&self, stop: &AtomicBool, removed: usize) -> Result<(), DeleteFailure> {
        let mut state = self.state.lock().unwrap_or_else(|p| p.into_inner());
        while state.paused && !state.cancelled && !stop.load(Ordering::Acquire) {
            state = self.wake.wait(state).unwrap_or_else(|p| p.into_inner());
        }
        if state.cancelled || stop.load(Ordering::Acquire) {
            Err(DeleteFailure {
                message: "Deletion cancelled; earlier removals cannot be undone".into(),
                removed,
                cancelled: true,
            })
        } else {
            Ok(())
        }
    }
}
#[derive(Debug)]
pub enum Job {
    Preview {
        request: u64,
        target: Target,
    },
    Capture {
        request: u64,
        targets: Vec<Target>,
    },
    Delete {
        confirmed: Confirmed,
        control: Arc<DeleteControl>,
    },
}
#[derive(Debug)]
pub enum Event {
    RootReady {
        result: Result<(u64, u64), String>,
    },
    Preview {
        request: u64,
        result: Result<Preview, String>,
    },
    Captured {
        request: u64,
        result: Result<Vec<Confirmed>, String>,
    },
    Deleted {
        node: u64,
        path: PathBuf,
        result: Result<(), DeleteFailure>,
    },
}
struct Shared {
    stop: AtomicBool,
    active: Mutex<Option<Arc<DeleteControl>>>,
    wake: File,
    root: PathBuf,
    anchor: OnceLock<Result<Arc<Anchor>, String>>,
    events: mpsc::SyncSender<Event>,
}
impl Shared {
    fn anchor(&self) -> Result<&Arc<Anchor>, String> {
        match self.anchor.get_or_init(|| {
            let file = OpenOptions::new()
                .read(true)
                .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
                .open(&self.root)
                .map_err(|e| e.to_string())?;
            let identity = Identity::of(&file.metadata().map_err(|e| e.to_string())?);
            Ok(Arc::new(Anchor { file, identity }))
        }) {
            Ok(anchor) => Ok(anchor),
            Err(error) => Err(error.clone()),
        }
    }
    fn publish(&self, event: Event) -> bool {
        if self.stop.load(Ordering::Acquire) || self.events.send(event).is_err() {
            return false;
        }
        // EAGAIN means the eventfd is already signalled, not a lost event.
        let mut writer = &self.wake;
        let _ = writer.write_all(&1u64.to_ne_bytes());
        true
    }
}
pub struct FileOps {
    preview: mpsc::SyncSender<Job>,
    actions: mpsc::SyncSender<Job>,
    events: mpsc::Receiver<Event>,
    shared: Arc<Shared>,
}
impl FileOps {
    /// Must be initialized with the same root selected for the usage session.
    /// Worker initialization opens the root exactly once, never blocking the
    /// TUI on a slow filesystem. RootReady publishes observed identity before
    /// the UI may enable actions; compare it against usage Session Begin.
    pub fn new(root: PathBuf) -> io::Result<Self> {
        let fd = unsafe { libc::eventfd(0, libc::EFD_NONBLOCK | libc::EFD_CLOEXEC) };
        if fd < 0 {
            return Err(io::Error::last_os_error());
        }
        let wake = unsafe { File::from_raw_fd(fd) };
        let (preview, preview_rx) = mpsc::sync_channel(1);
        let (actions, actions_rx) = mpsc::sync_channel(2);
        let (event_tx, events) = mpsc::sync_channel(4);
        let shared = Arc::new(Shared {
            stop: AtomicBool::new(false),
            active: Mutex::new(None),
            wake,
            root,
            anchor: OnceLock::new(),
            events: event_tx,
        });
        // Separate preview from confirmed actions: a blocked regular file
        // read (e.g. a network filesystem) cannot strand deletion admission.
        for (name, rx, announce_root) in [
            ("ldu-preview", preview_rx, false),
            ("ldu-file-actions", actions_rx, true),
        ] {
            let state = Arc::clone(&shared);
            thread::Builder::new()
                .name(name.into())
                .spawn(move || worker(state, rx, announce_root))?;
        }
        Ok(Self {
            preview,
            actions,
            events,
            shared,
        })
    }
    pub fn root_identity(&self) -> Option<(u64, u64)> {
        let anchor = self.shared.anchor.get()?.as_ref().ok()?;
        Some((anchor.identity.dev, anchor.identity.ino))
    }
    pub fn try_send(&self, job: Job) -> Result<(), mpsc::TrySendError<Job>> {
        match job {
            Job::Preview { .. } => self.preview.try_send(job),
            _ => self.actions.try_send(job),
        }
    }
    pub fn try_recv(&self) -> Result<Event, mpsc::TryRecvError> {
        self.events.try_recv()
    }
    pub fn wake_fd(&self) -> BorrowedFd<'_> {
        self.shared.wake.as_fd()
    }
    pub fn drain_wake(&self) -> io::Result<()> {
        let mut reader = &self.shared.wake;
        loop {
            match reader.read(&mut [0; 8]) {
                Ok(8) => return Ok(()),
                Ok(_) => {
                    return Err(io::Error::new(
                        io::ErrorKind::UnexpectedEof,
                        "invalid fileops eventfd",
                    ));
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Ok(()),
                Err(e) => return Err(e),
            }
        }
    }
}
impl Drop for FileOps {
    fn drop(&mut self) {
        self.shared.stop.store(true, Ordering::Release);
        if let Some(control) = self
            .shared
            .active
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .as_ref()
        {
            control.cancel();
        }
        // Senders/receiver drop after this method, waking idle workers and
        // workers trying to publish. Do not join a blocked filesystem syscall.
    }
}
fn worker(shared: Arc<Shared>, rx: mpsc::Receiver<Job>, announce_root: bool) {
    let anchor = shared.anchor().cloned();
    if announce_root {
        let result = anchor
            .as_ref()
            .map(|a| (a.identity.dev, a.identity.ino))
            .map_err(Clone::clone);
        if !shared.publish(Event::RootReady { result }) {
            return;
        }
    }
    let Ok(anchor) = anchor else {
        return;
    };
    while let Ok(job) = rx.recv() {
        if shared.stop.load(Ordering::Acquire) {
            break;
        }
        let event = match job {
            Job::Preview { request, target } => Event::Preview {
                request,
                result: preview(&anchor, &target, &shared.stop),
            },
            Job::Capture { request, targets } => Event::Captured {
                request,
                result: capture_all(&anchor, targets, &shared.stop),
            },
            Job::Delete { confirmed, control } => {
                *shared.active.lock().unwrap_or_else(|p| p.into_inner()) =
                    Some(Arc::clone(&control));
                let node = confirmed.node;
                let path = confirmed.path.clone();
                let result = delete(&anchor, confirmed, &control, &shared.stop);
                *shared.active.lock().unwrap_or_else(|p| p.into_inner()) = None;
                Event::Deleted { node, path, result }
            }
        };
        if !shared.publish(event) {
            break;
        }
    }
}
fn checked_relative(path: &Path) -> Result<(), String> {
    if path.as_os_str().is_empty()
        || path
            .components()
            .any(|c| !matches!(c, Component::Normal(_)))
    {
        return Err("Action requires a non-root path beneath the selected root".into());
    }
    Ok(())
}
#[repr(C)]
struct OpenHow {
    flags: u64,
    mode: u64,
    resolve: u64,
}
/// Exact anchored Linux resolution from MyFM delete.rs, with no fallback to
/// a weaker path traversal on older kernels. NO_XDEV includes bind mounts.
fn open_beneath(parent: &File, path: &OsStr, directory: bool) -> Result<File, String> {
    let name = CString::new(path.as_bytes()).map_err(|_| "Invalid NUL in path")?;
    let flags = libc::O_PATH
        | libc::O_CLOEXEC
        | libc::O_NOFOLLOW
        | if directory { libc::O_DIRECTORY } else { 0 };
    let how = OpenHow {
        flags: flags as u64,
        mode: 0,
        resolve: 0x01 | 0x02 | 0x04 | 0x08,
    }; // NO_XDEV|NO_MAGICLINKS|NO_SYMLINKS|BENEATH
    let raw = unsafe {
        libc::syscall(
            libc::SYS_openat2,
            parent.as_raw_fd(),
            name.as_ptr(),
            &how,
            std::mem::size_of::<OpenHow>(),
        )
    };
    if raw < 0 {
        return Err(format!(
            "Cannot safely open selected path: {}",
            io::Error::last_os_error()
        ));
    }
    Ok(unsafe { File::from_raw_fd(raw as i32) })
}
fn parent_handle(anchor: &Anchor, path: &Path) -> Result<File, String> {
    checked_relative(path)?;
    let parent = path.parent().ok_or("Invalid parent path")?;
    if parent.as_os_str().is_empty() {
        anchor.file.try_clone().map_err(|e| e.to_string())
    } else {
        open_beneath(&anchor.file, parent.as_os_str(), true)
    }
}
fn held_path(file: &File) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}", file.as_raw_fd()))
}
fn target_handle(anchor: &Anchor, target: &Target) -> Result<(File, File, Stamp), String> {
    let parent = parent_handle(anchor, &target.path)?;
    let child = open_beneath(
        &parent,
        target.path.file_name().ok_or("Invalid target name")?,
        false,
    )?;
    let stamp = Stamp::of(&child.metadata().map_err(|e| e.to_string())?);
    if (stamp.identity.dev, stamp.identity.ino) != (target.dev, target.ino) {
        return Err("Selected entry changed since the scan; refresh before acting".into());
    }
    Ok((parent, child, stamp))
}
fn capture_all(
    anchor: &Arc<Anchor>,
    targets: Vec<Target>,
    stop: &AtomicBool,
) -> Result<Vec<Confirmed>, String> {
    if targets.is_empty()
        || targets.len() > TARGET_LIMIT
        || targets
            .iter()
            .try_fold(0usize, |n, t| {
                n.checked_add(t.path.as_os_str().as_bytes().len())
            })
            .is_none_or(|n| n > PATH_BUDGET)
    {
        return Err("Selection exceeds safe confirmation budget; select a smaller batch".into());
    }
    // Never authorize one pathname twice or both a directory and a child
    // of that directory in the same batch. This prevents redundant removal
    // and predictable stale-confirmation errors after the parent is removed.
    {
        let paths: std::collections::HashSet<&Path> =
            targets.iter().map(|t| t.path.as_path()).collect();
        if paths.len() != targets.len()
            || targets.iter().any(|t| {
                t.path
                    .ancestors()
                    .skip(1)
                    .any(|parent| paths.contains(parent))
            })
        {
            return Err("Selection contains duplicate or overlapping targets".into());
        }
    }
    // Never produce partial authorization for a batch with a failed target.
    let mut confirmed = Vec::with_capacity(targets.len());
    for t in targets {
        if stop.load(Ordering::Acquire) {
            return Err("Confirmation cancelled".into());
        }
        let (parent, _child, stamp) =
            target_handle(anchor, &t).map_err(|e| format!("{}: {e}", t.path.display()))?;
        let parent = Identity::of(&parent.metadata().map_err(|e| e.to_string())?);
        confirmed.push(Confirmed {
            node: t.node,
            path: t.path,
            anchor: Arc::clone(anchor),
            parent,
            stamp,
        });
    }
    Ok(confirmed)
}
fn safe_text(bytes: &[u8]) -> String {
    // Prevent ANSI escapes, control characters, or bidi overrides reaching
    // the terminal renderer. Tabs/line breaks are ordinary display content.
    use std::fmt::Write as _;
    let mut out = String::with_capacity(bytes.len());
    for c in String::from_utf8_lossy(bytes).chars() {
        match c {
            '\n' | '\t' => out.push(c),
            c if c.is_control()
                || matches!(c,'\u{061c}'|'\u{200e}'|'\u{200f}'|'\u{202a}'..='\u{202e}'|'\u{2066}'..='\u{2069}') =>
            {
                let _ = write!(out, "\\u{{{:x}}}", c as u32);
            }
            _ => out.push(c),
        }
    }
    out
}
fn preview(anchor: &Anchor, target: &Target, stop: &AtomicBool) -> Result<Preview, String> {
    if stop.load(Ordering::Acquire) {
        return Err("Preview cancelled".into());
    }
    let (_parent, child, stamp) = target_handle(anchor, target)?;
    let kind = stamp.identity.kind;
    if kind == libc::S_IFLNK {
        return Ok(Preview {
            kind: PreviewKind::Symlink,
            text: "Symbolic link (not followed)".into(),
        });
    }
    if kind == libc::S_IFDIR {
        return Ok(Preview {
            kind: PreviewKind::Directory,
            text: "Directory".into(),
        });
    }
    if kind != libc::S_IFREG {
        return Ok(Preview {
            kind: PreviewKind::Special,
            text: "Special file (not opened)".into(),
        });
    }
    // Reopen only the already held regular inode, not the selected path.
    let mut file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(held_path(&child))
        .map_err(|e| e.to_string())?;
    if Stamp::of(&file.metadata().map_err(|e| e.to_string())?) != stamp {
        return Err("Preview target changed".into());
    }
    let mut bytes =
        Vec::with_capacity(PREVIEW_LIMIT.min(usize::try_from(stamp.size).unwrap_or(PREVIEW_LIMIT)));
    let mut buf = [0; 4096];
    while bytes.len() <= PREVIEW_LIMIT {
        if stop.load(Ordering::Acquire) {
            return Err("Preview cancelled".into());
        }
        let count = buf.len().min(PREVIEW_LIMIT + 1 - bytes.len());
        let n = match file.read(&mut buf[..count]) {
            Err(ref e) if e.kind() == io::ErrorKind::Interrupted => continue,
            result => result.map_err(|e| e.to_string())?,
        };
        if n == 0 {
            break;
        }
        bytes.extend_from_slice(&buf[..n]);
    }
    let truncated = bytes.len() > PREVIEW_LIMIT;
    bytes.truncate(PREVIEW_LIMIT);
    // A valid multibyte character split at our artificial byte limit does
    // not make a text file binary. Trim only that incomplete final scalar.
    if truncated
        && let Err(error) = std::str::from_utf8(&bytes)
        && error.error_len().is_none()
    {
        bytes.truncate(error.valid_up_to());
    }
    if bytes.contains(&0) || std::str::from_utf8(&bytes).is_err() {
        use std::fmt::Write as _;
        let mut text = String::from("Binary file (first bytes):\n");
        for (i, chunk) in bytes[..bytes.len().min(256)].chunks(16).enumerate() {
            let _ = write!(text, "{:04x}: ", i * 16);
            for b in chunk {
                let _ = write!(text, "{b:02x} ");
            }
            text.push('\n');
        }
        return Ok(Preview {
            kind: PreviewKind::Binary,
            text,
        });
    }
    let mut text = safe_text(&bytes);
    if truncated {
        text.push_str("\n[Preview truncated at 32 KiB]");
    }
    Ok(Preview {
        kind: PreviewKind::Text,
        text,
    })
}
// Same mountinfo escape decoding as MyFM's delete guard. Component-aware
// comparison catches same-device bind mounts, not just st_dev changes.
fn mount_path(field: &[u8]) -> PathBuf {
    let mut bytes = Vec::with_capacity(field.len());
    let mut i = 0;
    while i < field.len() {
        if field[i] == b'\\'
            && i + 3 < field.len()
            && field[i + 1..i + 4].iter().all(|b| matches!(b, b'0'..=b'7'))
        {
            let value = u16::from(field[i + 1] - b'0') * 64
                + u16::from(field[i + 2] - b'0') * 8
                + u16::from(field[i + 3] - b'0');
            if let Ok(v) = u8::try_from(value) {
                bytes.push(v);
                i += 4;
                continue;
            }
        }
        bytes.push(field[i]);
        i += 1;
    }
    PathBuf::from(OsStr::from_bytes(&bytes))
}
fn contains_mount(path: &Path, info: &[u8]) -> bool {
    info.split(|&b| b == b'\n')
        .filter_map(|line| line.split(|&b| b == b' ').nth(4))
        .filter(|p| !p.is_empty())
        .any(|p| mount_path(p).starts_with(path))
}
fn guard_mounts(child: &File) -> Result<(), String> {
    let path = fs::read_link(held_path(child))
        .map_err(|e| format!("Cannot inspect selected directory anchor: {e}"))?;
    if !path.is_absolute() || path.as_os_str().as_bytes().ends_with(b" (deleted)") {
        return Err("Selected directory was moved or unlinked".into());
    }
    let mut mounts = Vec::new();
    File::open("/proc/self/mountinfo")
        .map_err(|e| format!("Cannot verify mounted subdirectories: {e}"))?
        .take(MOUNTINFO_LIMIT + 1)
        .read_to_end(&mut mounts)
        .map_err(|e| e.to_string())?;
    if mounts.len() as u64 > MOUNTINFO_LIMIT {
        return Err("Mount table exceeds safe preflight budget".into());
    }
    if contains_mount(&path, &mounts) {
        return Err("Refusing to delete mounted filesystem or directory containing one".into());
    }
    Ok(())
}
fn delete(
    anchor: &Arc<Anchor>,
    confirmed: Confirmed,
    control: &DeleteControl,
    stop: &AtomicBool,
) -> Result<(), DeleteFailure> {
    let failure = |message: String| DeleteFailure {
        message,
        removed: 0,
        cancelled: false,
    };
    control.checkpoint(stop, 0)?;
    if !Arc::ptr_eq(anchor, &confirmed.anchor) {
        return Err(failure(
            "Confirmation belongs to a different scan root".into(),
        ));
    }
    let parent = parent_handle(anchor, &confirmed.path).map_err(failure)?;
    if Identity::of(&parent.metadata().map_err(|e| failure(e.to_string()))?) != confirmed.parent {
        return Err(failure("Selected parent changed since confirmation".into()));
    }
    let name = confirmed
        .path
        .file_name()
        .ok_or_else(|| failure("Invalid confirmed name".into()))?;
    let child = open_beneath(&parent, name, false).map_err(failure)?;
    let current = Stamp::of(&child.metadata().map_err(|e| failure(e.to_string()))?);
    if current != confirmed.stamp {
        return Err(failure("Selected object changed since confirmation".into()));
    }
    if current.identity.kind == libc::S_IFDIR {
        guard_mounts(&child).map_err(failure)?;
    }
    let mut removed = 0;
    remove_child(&parent, name, current, 0, &mut removed, control, stop)
}
/// MyFM checked descriptor traversal, extended with cooperative cancellation
/// and a partial-removal counter. Resolution of each new child is constrained
/// by the kernel even if mounts or symlinks change after preflight. Linux has
/// no unlink-by-descriptor; final path identity is rechecked immediately before
/// unlinkat, just as in the existing checked remover.
fn remove_child(
    parent: &File,
    name: &OsStr,
    expected: Stamp,
    depth: usize,
    removed: &mut usize,
    control: &DeleteControl,
    stop: &AtomicBool,
) -> Result<(), DeleteFailure> {
    control.checkpoint(stop, *removed)?;
    let failure = |message: String, removed| DeleteFailure {
        message,
        removed,
        cancelled: false,
    };
    if depth > MAX_DEPTH {
        return Err(failure(
            "Folder nesting exceeds safe traversal depth".into(),
            *removed,
        ));
    }
    let child = open_beneath(parent, name, false).map_err(|e| failure(e, *removed))?;
    let current = Stamp::of(
        &child
            .metadata()
            .map_err(|e| failure(e.to_string(), *removed))?,
    );
    if current != expected {
        return Err(failure(
            "Selected object changed before deletion".into(),
            *removed,
        ));
    }
    let dir = current.identity.kind == libc::S_IFDIR;
    if dir {
        for entry in
            fs::read_dir(held_path(&child)).map_err(|e| failure(e.to_string(), *removed))?
        {
            control.checkpoint(stop, *removed)?;
            let entry = entry.map_err(|e| failure(e.to_string(), *removed))?;
            let next = Stamp::of(
                &entry
                    .metadata()
                    .map_err(|e| failure(e.to_string(), *removed))?,
            );
            remove_child(
                &child,
                &entry.file_name(),
                next,
                depth + 1,
                removed,
                control,
                stop,
            )?;
        }
    }
    control.checkpoint(stop, *removed)?;
    let last = open_beneath(parent, name, false).map_err(|e| failure(e, *removed))?;
    let last = Stamp::of(
        &last
            .metadata()
            .map_err(|e| failure(e.to_string(), *removed))?,
    );
    if last.identity != current.identity || (!dir && last != current) {
        return Err(failure(
            "Selected object changed during deletion".into(),
            *removed,
        ));
    }
    let name = CString::new(name.as_bytes())
        .map_err(|_| failure("Invalid child name".into(), *removed))?;
    if unsafe {
        libc::unlinkat(
            parent.as_raw_fd(),
            name.as_ptr(),
            if dir { libc::AT_REMOVEDIR } else { 0 },
        )
    } != 0
    {
        return Err(failure(io::Error::last_os_error().to_string(), *removed));
    }
    *removed = removed.saturating_add(1);
    control.removed.store(*removed, Ordering::Relaxed);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{os::unix::fs::symlink, sync::atomic::AtomicUsize, time::Instant};
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    struct Fixture {
        path: PathBuf,
        root: PathBuf,
    }
    impl Fixture {
        fn new() -> Self {
            // Exclusive fixture directory: no user path or existing contents.
            let path = loop {
                let path = std::env::temp_dir().join(format!(
                    "myfm-ldu-fileops-{}-{}",
                    std::process::id(),
                    NEXT.fetch_add(1, Ordering::Relaxed)
                ));
                match fs::create_dir(&path) {
                    Ok(()) => break path,
                    Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                    Err(e) => panic!("{e}"),
                }
            };
            let root = path.join("root");
            fs::create_dir(&root).unwrap();
            Self { path, root }
        }
        fn target(&self, id: u64, path: &str) -> Target {
            let meta = fs::symlink_metadata(self.root.join(path)).unwrap();
            Target {
                node: id,
                path: path.into(),
                dev: meta.dev(),
                ino: meta.ino(),
            }
        }
        fn ops(&self) -> FileOps {
            FileOps::new(self.root.clone()).unwrap()
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.path);
        }
    }
    fn capture(ops: &FileOps, target: Target) -> Confirmed {
        capture_all(ops.shared.anchor().unwrap(), vec![target], &ops.shared.stop)
            .unwrap()
            .pop()
            .unwrap()
    }
    fn remove(ops: &FileOps, c: Confirmed, control: &DeleteControl) -> Result<(), DeleteFailure> {
        delete(ops.shared.anchor().unwrap(), c, control, &ops.shared.stop)
    }
    #[test]
    fn confirmation_rejects_stale_row_and_replacement_after_capture() {
        let f = Fixture::new();
        fs::write(f.root.join("a"), "original").unwrap();
        let ops = f.ops();
        let stale = f.target(1, "a");
        let confirmed = capture(&ops, f.target(1, "a"));
        fs::rename(f.root.join("a"), f.root.join("original")).unwrap();
        fs::write(f.root.join("a"), "replacement").unwrap();
        assert!(capture_all(ops.shared.anchor().unwrap(), vec![stale], &ops.shared.stop).is_err());
        let result = remove(&ops, confirmed, &DeleteControl::default()).unwrap_err();
        assert_eq!(result.removed, 0);
        assert_eq!(fs::read_to_string(f.root.join("a")).unwrap(), "replacement");
        assert_eq!(
            fs::read_to_string(f.root.join("original")).unwrap(),
            "original"
        );
    }
    #[test]
    fn changed_parent_rejects_even_same_hardlinked_inode() {
        let f = Fixture::new();
        fs::create_dir(f.root.join("dir")).unwrap();
        fs::write(f.root.join("dir/a"), "original").unwrap();
        let ops = f.ops();
        let confirmed = capture(&ops, f.target(1, "dir/a"));
        fs::rename(f.root.join("dir"), f.root.join("old-dir")).unwrap();
        fs::create_dir(f.root.join("dir")).unwrap();
        fs::hard_link(f.root.join("old-dir/a"), f.root.join("dir/a")).unwrap();
        let failure = remove(&ops, confirmed, &DeleteControl::default()).unwrap_err();
        assert_eq!(failure.removed, 0);
        assert!(failure.message.contains("parent changed"));
        assert!(f.root.join("dir/a").exists());
    }
    #[test]
    fn root_and_ancestor_symlinks_are_not_traversed() {
        let f = Fixture::new();
        let outside = f.path.join("outside");
        fs::create_dir(&outside).unwrap();
        fs::write(outside.join("keep"), "keep").unwrap();
        symlink(&outside, f.root.join("link")).unwrap();
        let ops = f.ops();
        assert!(
            capture_all(
                ops.shared.anchor().unwrap(),
                vec![f.target(1, "link/keep")],
                &ops.shared.stop
            )
            .is_err()
        );
        let target = f.target(2, "link");
        assert_eq!(
            preview(ops.shared.anchor().unwrap(), &target, &ops.shared.stop)
                .unwrap()
                .kind,
            PreviewKind::Symlink
        );
        let confirmed = capture(&ops, target);
        remove(&ops, confirmed, &DeleteControl::default()).unwrap();
        assert!(!f.root.join("link").exists());
        assert_eq!(fs::read_to_string(outside.join("keep")).unwrap(), "keep");
        let root = Target {
            node: 0,
            path: PathBuf::new(),
            dev: 0,
            ino: 0,
        };
        assert!(capture_all(ops.shared.anchor().unwrap(), vec![root], &ops.shared.stop).is_err());
    }
    #[test]
    fn cancellation_and_cross_root_confirmation_do_not_delete() {
        let f = Fixture::new();
        fs::write(f.root.join("a"), "keep").unwrap();
        let ops = f.ops();
        let control = DeleteControl::default();
        control.cancel();
        let cancelled = remove(&ops, capture(&ops, f.target(1, "a")), &control).unwrap_err();
        assert!(cancelled.cancelled);
        assert_eq!(cancelled.removed, 0);
        let other = f.ops();
        let err = remove(
            &other,
            capture(&ops, f.target(1, "a")),
            &DeleteControl::default(),
        )
        .unwrap_err();
        assert_eq!(err.removed, 0);
        assert!(f.root.join("a").exists());
    }
    #[test]
    fn batch_is_all_or_error_and_overlapping_selection_is_refused() {
        let f = Fixture::new();
        fs::create_dir(f.root.join("dir")).unwrap();
        fs::write(f.root.join("dir/a"), "keep").unwrap();
        let ops = f.ops();
        assert!(
            capture_all(
                ops.shared.anchor().unwrap(),
                vec![f.target(1, "dir"), f.target(2, "dir/a")],
                &ops.shared.stop
            )
            .is_err()
        );
        assert!(
            capture_all(
                ops.shared.anchor().unwrap(),
                vec![f.target(1, "dir"), f.target(3, "dir")],
                &ops.shared.stop
            )
            .is_err()
        );
        let mut wrong = f.target(2, "dir/a");
        wrong.ino = wrong.ino.wrapping_add(1);
        assert!(
            capture_all(
                ops.shared.anchor().unwrap(),
                vec![f.target(1, "dir"), wrong],
                &ops.shared.stop
            )
            .is_err()
        );
        assert!(f.root.join("dir/a").exists());
    }
    #[test]
    fn preview_is_bounded_and_escape_safe_even_at_utf8_limit() {
        let f = Fixture::new();
        let mut bytes = vec![b'a'; PREVIEW_LIMIT - 1];
        bytes[..2].copy_from_slice(b"\x1b[");
        bytes.extend_from_slice("érest".as_bytes());
        fs::write(f.root.join("a"), bytes).unwrap();
        let ops = f.ops();
        let preview = preview(
            ops.shared.anchor().unwrap(),
            &f.target(1, "a"),
            &ops.shared.stop,
        )
        .unwrap();
        assert_eq!(preview.kind, PreviewKind::Text);
        assert!(!preview.text.contains('\x1b'));
        assert!(preview.text.starts_with("\\u{1b}["));
        assert!(preview.text.contains("Preview truncated"));
        assert!(!preview.text.contains("rest"));
        fs::write(f.root.join("bin"), [0, 1, 2, 3]).unwrap();
        let bin = super::preview(
            ops.shared.anchor().unwrap(),
            &f.target(2, "bin"),
            &ops.shared.stop,
        )
        .unwrap();
        assert_eq!(bin.kind, PreviewKind::Binary);
    }
    #[test]
    fn synthetic_mount_guard_matches_components_and_escaped_paths() {
        let info=b"1 0 0:1 / /mnt/a\\040b/child rw - ext4 none rw\n2 0 0:1 / /mnt/other rw - ext4 none rw\n";
        assert!(contains_mount(Path::new("/mnt/a b"), info));
        assert!(!contains_mount(Path::new("/mnt/a"), info));
    }
    #[test]
    fn missing_root_reports_async_failure_without_enabling_actions() {
        let fixture = Fixture::new();
        let ops = FileOps::new(fixture.path.join("missing-root")).unwrap();
        let until = Instant::now() + Duration::from_secs(3);
        loop {
            match ops.try_recv() {
                Ok(Event::RootReady { result }) => {
                    assert!(result.is_err());
                    break;
                }
                Err(mpsc::TryRecvError::Empty) if Instant::now() < until => {
                    thread::sleep(Duration::from_millis(5))
                }
                other => panic!("unexpected root reply: {other:?}"),
            }
        }
        assert!(ops.root_identity().is_none());
        ops.drain_wake().unwrap();
    }
    #[test]
    fn bounded_worker_preview_publishes_request_and_wakeup() {
        let f = Fixture::new();
        fs::write(f.root.join("a"), "hello").unwrap();
        let ops = f.ops();
        ops.try_send(Job::Preview {
            request: 42,
            target: f.target(1, "a"),
        })
        .unwrap();
        let until = Instant::now() + Duration::from_secs(3);
        loop {
            match ops.try_recv() {
                Ok(Event::RootReady { result }) => {
                    assert_eq!(result.unwrap(), ops.root_identity().unwrap());
                }
                Ok(Event::Preview { request, result }) => {
                    assert_eq!(request, 42);
                    assert_eq!(result.unwrap().text, "hello");
                    break;
                }
                Err(mpsc::TryRecvError::Empty) if Instant::now() < until => {
                    thread::sleep(Duration::from_millis(5))
                }
                other => panic!("unexpected worker reply: {other:?}"),
            }
        }
        ops.drain_wake().unwrap();
    }
}
