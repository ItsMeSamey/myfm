//! Non-Linux Unix action adapter. Scan/navigation/export use the shared
//! engine; deletion and regular content preview fail closed without
//! Linux's descriptor reopen and mount-boundary guarantees.
use rustix::fs::{AtFlags, FileType, Mode, OFlags, open, openat, statat};
use std::{
    fs::File,
    io::{self, Read, Write},
    os::{
        fd::{AsFd, BorrowedFd},
        unix::{fs::MetadataExt, net::UnixStream},
    },
    path::{Component, Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    thread,
};
const UNSUPPORTED_DELETE: &str = "Deletion is unavailable on this platform; no files were removed";
#[derive(Debug)]
pub struct Target {
    pub node: u64,
    pub path: PathBuf,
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
// No portable code creates an authorization for deletion.
#[derive(Debug)]
pub struct Confirmed {
    node: u64,
    path: PathBuf,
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
pub struct DeleteControl {
    cancelled: AtomicBool,
}
impl DeleteControl {
    pub fn cancel(&self) {
        self.cancelled.store(true, Ordering::Release);
    }
    pub fn set_paused(&self, _: bool) {}
    pub fn removed(&self) -> usize {
        0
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
    identity: Mutex<Option<(u64, u64)>>,
    reader: UnixStream,
    writer: UnixStream,
    events: mpsc::SyncSender<Event>,
}
impl Shared {
    fn publish(&self, event: Event) -> bool {
        if self.stop.load(Ordering::Acquire) || self.events.send(event).is_err() {
            return false;
        }
        // Full nonblocking socket means notification already pending.
        loop {
            match (&self.writer).write(&[1]) {
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                _ => break,
            }
        }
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
    pub fn new(root: PathBuf) -> io::Result<Self> {
        let (reader, writer) = UnixStream::pair()?;
        reader.set_nonblocking(true)?;
        writer.set_nonblocking(true)?;
        #[cfg(target_os = "macos")]
        rustix::net::sockopt::set_socket_nosigpipe(&writer, true).map_err(io::Error::from)?;
        let (preview, preview_rx) = mpsc::sync_channel(1);
        let (actions, actions_rx) = mpsc::sync_channel(2);
        let (event_tx, events) = mpsc::sync_channel(4);
        let shared = Arc::new(Shared {
            stop: AtomicBool::new(false),
            identity: Mutex::new(None),
            reader,
            writer,
            events: event_tx,
        });
        let state = shared.clone();
        thread::Builder::new()
            .name("ldu-preview".into())
            .spawn(move || {
                let anchor = open_root(&root)
                    .and_then(|file| {
                        let m = file.metadata()?;
                        let identity = (m.dev(), m.ino());
                        *state.identity.lock().unwrap_or_else(|p| p.into_inner()) = Some(identity);
                        Ok((file, identity))
                    })
                    .map_err(|e| e.to_string());
                if !state.publish(Event::RootReady {
                    result: anchor
                        .as_ref()
                        .map(|(_, identity)| *identity)
                        .map_err(Clone::clone),
                }) {
                    return;
                }
                while let Ok(job) = preview_rx.recv() {
                    if state.stop.load(Ordering::Acquire) {
                        break;
                    }
                    if let Job::Preview { request, target } = job {
                        let result = match &anchor {
                            Ok((root, identity)) => {
                                metadata_preview(root, *identity, &target, &state.stop)
                            }
                            Err(message) => Err(message.clone()),
                        };
                        if !state.publish(Event::Preview { request, result }) {
                            break;
                        }
                    }
                }
            })?;
        // Unsupported actions do not wait behind network metadata.
        let state = shared.clone();
        thread::Builder::new()
            .name("ldu-file-actions".into())
            .spawn(move || {
                while let Ok(job) = actions_rx.recv() {
                    if state.stop.load(Ordering::Acquire) {
                        break;
                    }
                    let event = match job {
                        Job::Capture { request, .. } => Event::Captured {
                            request,
                            result: Err(UNSUPPORTED_DELETE.into()),
                        },
                        Job::Delete { confirmed, control } => Event::Deleted {
                            node: confirmed.node,
                            path: confirmed.path,
                            result: Err(DeleteFailure {
                                message: UNSUPPORTED_DELETE.into(),
                                removed: 0,
                                cancelled: control.cancelled.load(Ordering::Acquire),
                            }),
                        },
                        Job::Preview { .. } => continue,
                    };
                    if !state.publish(event) {
                        break;
                    }
                }
            })?;
        Ok(Self {
            preview,
            actions,
            events,
            shared,
        })
    }
    pub fn root_identity(&self) -> Option<(u64, u64)> {
        *self
            .shared
            .identity
            .lock()
            .unwrap_or_else(|p| p.into_inner())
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
        self.shared.reader.as_fd()
    }
    pub fn drain_wake(&self) -> io::Result<()> {
        let mut bytes = [0u8; 1024];
        loop {
            match (&self.shared.reader).read(&mut bytes) {
                Ok(0) => return Err(io::Error::other("file action wake socket closed")),
                Ok(_) => continue,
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
    }
}
fn retry<T>(mut op: impl FnMut() -> rustix::io::Result<T>) -> io::Result<T> {
    loop {
        match op() {
            Err(rustix::io::Errno::INTR) => continue,
            result => return result.map_err(io::Error::from),
        }
    }
}
fn directory_flags() -> OFlags {
    #[cfg(target_os = "freebsd")]
    let access = OFlags::PATH;
    #[cfg(target_os = "macos")]
    let access = OFlags::from_bits_retain(libc::O_EVTONLY as _);
    #[cfg(not(any(target_os = "freebsd", target_os = "macos")))]
    let access = OFlags::RDONLY;
    access | OFlags::DIRECTORY | OFlags::NOFOLLOW | OFlags::CLOEXEC
}
fn open_root(path: &Path) -> io::Result<File> {
    if !path.is_absolute() {
        return Err(io::Error::other("Root must be canonical and absolute"));
    }
    let flags = directory_flags();
    let mut fd = retry(|| open("/", flags, Mode::empty()))?;
    for component in path.components() {
        match component {
            Component::RootDir => {}
            Component::Normal(name) => fd = retry(|| openat(&fd, name, flags, Mode::empty()))?,
            _ => return Err(io::Error::other("Root must be canonical and absolute")),
        }
    }
    Ok(File::from(fd))
}
fn metadata_preview(
    root: &File,
    identity: (u64, u64),
    target: &Target,
    stop: &AtomicBool,
) -> Result<Preview, String> {
    let invalid = || "Preview requires a non-root path beneath the selected root".to_owned();
    let mut components = target.path.components().peekable();
    if components.peek().is_none() {
        return Err(invalid());
    }
    let mut current: Option<File> = None;
    let mut depth = 0;
    while let Some(component) = components.next() {
        if stop.load(Ordering::Acquire) {
            return Err("Preview cancelled".into());
        }
        let Component::Normal(name) = component else {
            return Err(invalid());
        };
        depth += 1;
        if depth > 256 {
            return Err("Preview path nesting limit exceeded".into());
        }
        let parent = current.as_ref().unwrap_or(root);
        if components.peek().is_some() {
            let fd = retry(|| openat(parent, name, directory_flags(), Mode::empty()))
                .map_err(|e| e.to_string())?;
            let file = File::from(fd);
            if file.metadata().map_err(|e| e.to_string())?.dev() != identity.0 {
                return Err("Preview crosses the selected filesystem".into());
            }
            current = Some(file);
            continue;
        }
        // Never open regular files here: without safe descriptor reopen,
        // a replacement device could be opened before fstat.
        let stat =
            retry(|| statat(parent, name, AtFlags::SYMLINK_NOFOLLOW)).map_err(|e| e.to_string())?;
        if (stat.st_dev as u64, stat.st_ino as u64) != (target.dev, target.ino) {
            return Err("Selected entry changed since the scan; refresh before acting".into());
        }
        if stat.st_dev as u64 != identity.0 {
            return Err("Preview crosses the selected filesystem".into());
        }
        return match FileType::from_raw_mode(stat.st_mode) {
            FileType::Symlink => Ok(Preview {
                kind: PreviewKind::Symlink,
                text: "Symbolic link (not followed)".into(),
            }),
            FileType::Directory => Ok(Preview {
                kind: PreviewKind::Directory,
                text: "Directory".into(),
            }),
            FileType::RegularFile => {
                Err("Safe regular file content preview is unavailable on this platform".into())
            }
            _ => Ok(Preview {
                kind: PreviewKind::Special,
                text: "Special file (not opened)".into(),
            }),
        };
    }
    Err(invalid())
}
#[cfg(test)]
mod tests {
    use super::*;
    use std::{fs, time::Duration};
    #[test]
    fn portable_actions_keep_root_identity_and_fail_closed() {
        struct Fixture(PathBuf);
        impl Drop for Fixture {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let base = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(".tmp");
        fs::create_dir_all(&base).unwrap();
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let fixture =
            Fixture(base.join(format!("portable-actions-{}-{nonce}", std::process::id())));
        fs::create_dir(&fixture.0).unwrap();
        let root = fs::canonicalize(&fixture.0).unwrap();
        fs::write(root.join("regular"), b"preserve").unwrap();
        std::os::unix::fs::symlink("regular", root.join("link")).unwrap();
        let ops = FileOps::new(root.clone()).unwrap();
        let event = ops.events.recv_timeout(Duration::from_secs(5)).unwrap();
        let Event::RootReady { result } = event else {
            panic!("unexpected event {event:?}")
        };
        assert_eq!(ops.root_identity(), Some(result.unwrap()));
        let m = fs::symlink_metadata(root.join("link")).unwrap();
        ops.try_send(Job::Preview {
            request: 1,
            target: Target {
                node: 1,
                path: PathBuf::from("link"),
                dev: m.dev(),
                ino: m.ino(),
            },
        })
        .unwrap();
        let Event::Preview { result, .. } =
            ops.events.recv_timeout(Duration::from_secs(5)).unwrap()
        else {
            panic!("missing preview")
        };
        assert_eq!(result.unwrap().kind, PreviewKind::Symlink);
        let m = fs::metadata(root.join("regular")).unwrap();
        ops.try_send(Job::Preview {
            request: 2,
            target: Target {
                node: 2,
                path: PathBuf::from("regular"),
                dev: m.dev(),
                ino: m.ino(),
            },
        })
        .unwrap();
        let Event::Preview { result, .. } =
            ops.events.recv_timeout(Duration::from_secs(5)).unwrap()
        else {
            panic!("missing preview")
        };
        assert!(result.unwrap_err().contains("unavailable"));
        ops.try_send(Job::Capture {
            request: 3,
            targets: vec![Target {
                node: 2,
                path: PathBuf::from("regular"),
                dev: m.dev(),
                ino: m.ino(),
            }],
        })
        .unwrap();
        let Event::Captured { result, .. } =
            ops.events.recv_timeout(Duration::from_secs(5)).unwrap()
        else {
            panic!("missing capture response")
        };
        assert!(result.unwrap_err().contains("unavailable"));
        assert_eq!(fs::read(root.join("regular")).unwrap(), b"preserve");
    }
}
