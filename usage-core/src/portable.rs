//! Non-Linux Unix descriptor and wake implementation. Never reopen a
//! display path to inspect an entry; keep identity bound to the directory
//! cursor and reject symlinks during every path-component open.
use super::{Key, Membership, Meta};
use rustix::fs::{AtFlags, Dir, FileType, Mode, OFlags, Stat, open, openat, statat};
use std::{
    ffi::{OsStr, OsString},
    fs::File,
    io::{self, Read, Write},
    os::{
        fd::{AsFd, BorrowedFd},
        unix::{ffi::OsStrExt, net::UnixStream},
    },
    path::{Component, Path},
};

fn retry<T>(mut operation: impl FnMut() -> rustix::io::Result<T>) -> io::Result<T> {
    loop {
        match operation() {
            Err(rustix::io::Errno::INTR) => continue,
            result => return result.map_err(io::Error::from),
        }
    }
}

fn search_flags() -> OFlags {
    // Retain ancestors without reading where the platform allows it. macOS
    // O_EVTONLY may still require read permission, like original LDU.
    #[cfg(any(target_os = "freebsd", target_os = "android"))]
    let access = OFlags::PATH;
    #[cfg(target_os = "macos")]
    let access = OFlags::from_bits_retain(libc::O_EVTONLY as _);
    #[cfg(not(any(target_os = "freebsd", target_os = "android", target_os = "macos")))]
    let access = OFlags::RDONLY;
    access | OFlags::DIRECTORY | OFlags::NOFOLLOW | OFlags::CLOEXEC
}

pub(super) fn open_directory(path: &Path) -> io::Result<File> {
    if !path.is_absolute() {
        return Err(io::Error::other("path must be absolute and canonical"));
    }
    let flags = search_flags();
    let mut fd = retry(|| open("/", flags, Mode::empty()))?;
    for component in path.components() {
        match component {
            Component::RootDir => {}
            Component::Normal(name) => {
                fd = retry(|| openat(&fd, name, flags, Mode::empty()))?;
            }
            _ => return Err(io::Error::other("path must be absolute and canonical")),
        }
    }
    Ok(File::from(fd))
}

#[allow(clippy::unnecessary_cast)] // Stat field widths and signs vary across Unix.
fn from_stat(stat: Stat) -> Meta {
    let kind = FileType::from_raw_mode(stat.st_mode);
    let dir = kind == FileType::Directory;
    Meta {
        key: Key {
            dev: stat.st_dev as u64,
            ino: stat.st_ino as u64,
        },
        bytes: u64::try_from(stat.st_blocks)
            .unwrap_or(0)
            .saturating_mul(512),
        apparent: u64::try_from(stat.st_size).unwrap_or(0),
        dir,
        link: !dir && stat.st_nlink > 1,
        notreg: !dir && kind != FileType::RegularFile,
        membership: if dir {
            Membership {
                mtime: stat.st_mtime as i64,
                ctime: stat.st_ctime as i64,
                mtime_ns: stat.st_mtime_nsec as u32,
                ctime_ns: stat.st_ctime_nsec as u32,
            }
        } else {
            Membership::default()
        },
    }
}

pub(super) fn stat_child(parent: &File, name: &OsStr) -> io::Result<Meta> {
    retry(|| statat(parent, name, AtFlags::SYMLINK_NOFOLLOW)).map(from_stat)
}

/// The native DIR stream owns its descriptor. statat does not change its
/// position. No additional per-cursor file descriptor or untrusted path.
pub(super) struct DirectoryCursor(Dir);
impl DirectoryCursor {
    pub(super) fn open(parent: &File) -> io::Result<Self> {
        // Search-only descriptors cannot be enumerated. Open an independent
        // read descriptor to the already anchored "." directory.
        let flags = OFlags::RDONLY | OFlags::DIRECTORY | OFlags::NOFOLLOW | OFlags::CLOEXEC;
        let fd = retry(|| openat(parent, ".", flags, Mode::empty()))?;
        Dir::new(fd).map(Self).map_err(io::Error::from)
    }

    pub(super) fn next_record(&mut self) -> io::Result<Option<Result<(OsString, Meta), (OsString, io::Error)>>> {
        loop {
            let Some(entry) = self.0.read() else {
                return Ok(None);
            };
            // A directory-stream error is fatal: rustix Dir permanently
            // stops after it, and a partial listing must not look complete.
            let entry = entry.map_err(io::Error::from)?;
            let raw = entry.file_name().to_bytes();
            if raw == b"." || raw == b".." {
                continue;
            }
            let name = OsStr::from_bytes(raw);
            let fd = self.0.fd().map_err(io::Error::from)?;
            // A child disappearing during enumeration is only a child
            // metadata error; allow the remaining entries to be scanned.
            return Ok(Some(
                retry(|| statat(fd, name, AtFlags::SYMLINK_NOFOLLOW))
                    .map(|stat| (name.to_os_string(), from_stat(stat)))
                    .map_err(|error| (name.to_os_string(), error)),
            ));
        }
    }
}

/// Linux eventfd has one coalesced counter; other Unix platforms can wait
/// on a nonblocking socketpair with poll or kqueue. Both endpoints remain
/// alive while any scheduler wake handle exists.
pub(super) struct Wake {
    reader: UnixStream,
    writer: UnixStream,
}

pub(super) fn create_wake() -> io::Result<Wake> {
    let (reader, writer) = UnixStream::pair()?;
    reader.set_nonblocking(true)?;
    writer.set_nonblocking(true)?;
    #[cfg(target_os = "macos")]
    rustix::net::sockopt::set_socket_nosigpipe(&writer, true).map_err(io::Error::from)?;
    Ok(Wake { reader, writer })
}

impl AsFd for Wake {
    fn as_fd(&self) -> BorrowedFd<'_> {
        self.reader.as_fd()
    }
}

pub(super) fn signal_wake(wake: &Wake) -> io::Result<()> {
    loop {
        match (&wake.writer).write(&[1]) {
            Ok(1) => return Ok(()),
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            // Full socket means notification already pending.
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Ok(()),
            Err(e) => return Err(e),
            _ => return Err(io::Error::other("short usage wake write")),
        }
    }
}

pub(super) fn drain_wake(wake: &Wake) -> io::Result<()> {
    let mut bytes = [0u8; 4096];
    loop {
        match (&wake.reader).read(&mut bytes) {
            Ok(0) => return Err(io::Error::other("usage wake socket closed")),
            Ok(_) => continue,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == io::ErrorKind::WouldBlock => return Ok(()),
            Err(e) => return Err(e),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{fs, os::fd::AsRawFd};

    #[test]
    fn anchored_cursor_keeps_renamed_directory_and_never_follows_symlink() {
        struct Fixture(std::path::PathBuf);
        impl Drop for Fixture {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let dir = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../.tmp");
        fs::create_dir_all(&dir).unwrap();
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let fixture = Fixture(dir.join(format!("portable-{}-{nonce}", std::process::id())));
        fs::create_dir(&fixture.0).unwrap();
        let root = fs::canonicalize(&fixture.0).unwrap();
        let original = root.join("directory");
        let moved = root.join("moved");
        fs::create_dir(&original).unwrap();
        fs::write(original.join("old"), b"old").unwrap();
        std::os::unix::fs::symlink("old", original.join("alias")).unwrap();
        let dir = open_directory(&original).unwrap();
        let old = stat_child(&dir, OsStr::new("old")).unwrap();
        let alias = stat_child(&dir, OsStr::new("alias")).unwrap();
        assert_ne!(old.key, alias.key);

        fs::rename(&original, &moved).unwrap();
        fs::create_dir(&original).unwrap();
        fs::write(original.join("replacement"), b"replacement").unwrap();
        assert_eq!(stat_child(&dir, OsStr::new("old")).unwrap().key, old.key);
        let mut cursor = DirectoryCursor::open(&dir).unwrap();
        let mut names = Vec::new();
        while let Some(entry) = cursor.next_record().unwrap() {
            names.push(entry.unwrap().0);
        }
        names.sort();
        assert_eq!(names, [OsString::from("alias"), OsString::from("old")]);
        std::os::unix::fs::symlink(&moved, root.join("redirect")).unwrap();
        assert!(open_directory(&root.join("redirect")).is_err());
    }

    #[test]
    fn nonblocking_socket_wakes_coalesce_until_drained() {
        let wake = create_wake().unwrap();
        let ready = || {
            let mut poll = libc::pollfd {
                fd: wake.as_fd().as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            let n = unsafe { libc::poll(&mut poll, 1, 0) };
            assert!(n >= 0);
            poll.revents & libc::POLLIN != 0
        };
        assert!(!ready());
        signal_wake(&wake).unwrap();
        signal_wake(&wake).unwrap();
        assert!(ready());
        drain_wake(&wake).unwrap();
        assert!(!ready());
        signal_wake(&wake).unwrap();
        assert!(ready());
    }
}
