//! Same-entry duplication. Copy data exactly once into a private sibling
//! stage, then publish under an unused recognizable name atomically.
use std::{
    ffi::{CStr, CString, OsStr, OsString},
    fs::{self, File, OpenOptions},
    io,
    os::{
        fd::AsRawFd,
        unix::{
            ffi::{OsStrExt, OsStringExt},
            fs::{MetadataExt, OpenOptionsExt},
            process::CommandExt,
        },
    },
    path::{Path, PathBuf},
    process::Command,
    time::Duration,
};

const MAX_COPIES: u32 = 100_000;

fn parent(path: &Path) -> &Path {
    path.parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."))
}
fn same_inode(a: &fs::Metadata, b: &fs::Metadata) -> bool {
    a.dev() == b.dev() && a.ino() == b.ino()
}
fn stamp(m: &fs::Metadata) -> (u64, u64, u32, u64, i64, i64, i64, i64) {
    (
        m.dev(),
        m.ino(),
        m.mode(),
        m.len(),
        m.mtime(),
        m.mtime_nsec(),
        m.ctime(),
        m.ctime_nsec(),
    )
}
fn dir(path: &Path, nofollow: bool) -> io::Result<File> {
    OpenOptions::new()
        .read(true)
        .custom_flags(
            libc::O_PATH
                | libc::O_DIRECTORY
                | libc::O_CLOEXEC
                | if nofollow { libc::O_NOFOLLOW } else { 0 },
        )
        .open(path)
}
fn fd_path(fd: &File) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}", fd.as_raw_fd()))
}

struct CopyName<'a> {
    stem: &'a [u8],
    extension: &'a [u8],
    first: u32,
    max_len: usize,
}
impl<'a> CopyName<'a> {
    fn new(name: &'a OsStr, folder: bool, max_len: usize) -> Self {
        let bytes = name.as_bytes();
        // Keep conventional compound archive extensions together, and treat
        // a lone leading dot as part of a dotfile, not as an extension.
        const COMPOUND: &[&[u8]] = &[
            b".tar.gz",
            b".tar.bz2",
            b".tar.xz",
            b".tar.zst",
            b".tar.lz4",
            b".tar.lzma",
            b".tar.lz",
            b".tar.br",
            b".tar.z",
            b".cpio.gz",
            b".cpio.xz",
        ];
        let split = if folder {
            bytes.len()
        } else {
            COMPOUND
                .iter()
                .find_map(|ext| {
                    (bytes.len() > ext.len()
                        && bytes[bytes.len() - ext.len()..].eq_ignore_ascii_case(ext))
                    .then(|| bytes.len() - ext.len())
                })
                .or_else(|| {
                    bytes
                        .iter()
                        .rposition(|&b| b == b'.')
                        .filter(|&i| i > 0 && i + 1 < bytes.len())
                })
                .unwrap_or(bytes.len())
        };
        let (mut stem, extension) = bytes.split_at(split);
        let mut first = 1;
        // Copying a copy should continue the recognizable numbering rather
        // than accumulating "(copy) (copy)" tails.
        if let Some(base) = stem.strip_suffix(b" (copy)").filter(|s| !s.is_empty()) {
            stem = base;
            first = 2;
        } else if stem.ends_with(b")") {
            if let Some(at) = stem.windows(7).rposition(|w| w == b" (copy ") {
                if at > 0 {
                    let digit = &stem[at + 7..stem.len() - 1];
                    if let Ok(s) = std::str::from_utf8(digit) {
                        if let Ok(n) = s.parse::<u32>() {
                            if (2..MAX_COPIES).contains(&n) && !s.starts_with('0') {
                                stem = &stem[..at];
                                first = n + 1;
                            }
                        }
                    }
                }
            }
        }
        Self {
            stem,
            extension,
            first,
            max_len,
        }
    }
    fn candidate(&self, n: u32) -> Result<OsString, String> {
        let suffix = if n == 1 {
            " (copy)".to_owned()
        } else {
            format!(" (copy {n})")
        };
        let room = self
            .max_len
            .checked_sub(suffix.len() + self.extension.len())
            .filter(|&n| n > 0)
            .ok_or("Filename extension is too long to add a copy suffix")?;
        let mut len = room.min(self.stem.len());
        // Never cut through a valid UTF-8 filename when making room for
        // the suffix; arbitrary Unix byte names remain byte-preserving.
        if let Ok(stem) = std::str::from_utf8(self.stem) {
            while len > 0 && !stem.is_char_boundary(len) {
                len -= 1;
            }
        }
        if len == 0 {
            return Err("Filename is too long to add a copy suffix".into());
        }
        let mut raw = Vec::with_capacity(len + suffix.len() + self.extension.len());
        raw.extend_from_slice(&self.stem[..len]);
        raw.extend_from_slice(suffix.as_bytes());
        raw.extend_from_slice(self.extension);
        Ok(OsString::from_vec(raw))
    }
}

struct Stage<'a> {
    parent: &'a File,
    dir: File,
    name: OsString,
    owns_payload: bool,
}
impl<'a> Stage<'a> {
    fn new(parent: &'a File) -> Result<Self, String> {
        // mkdtemp creates a unique mode-0700 directory atomically, relative
        // to the pinned destination directory rather than a mutable alias.
        let mut pattern = CString::new(
            fd_path(parent)
                .join(".myfm-copy-XXXXXX")
                .as_os_str()
                .as_bytes(),
        )
        .map_err(|e| e.to_string())?
        .into_bytes_with_nul();
        if unsafe { libc::mkdtemp(pattern.as_mut_ptr().cast()) }.is_null() {
            return Err(io::Error::last_os_error().to_string());
        }
        let path = PathBuf::from(OsString::from_vec(
            unsafe { CStr::from_ptr(pattern.as_ptr().cast()) }
                .to_bytes()
                .to_vec(),
        ));
        let name = path
            .file_name()
            .ok_or("Invalid private copy stage")?
            .to_owned();
        let created = fs::symlink_metadata(&path).map_err(|e| e.to_string())?;
        let handle = super::delete::open_child(parent, &name)?;
        let metadata = handle.metadata().map_err(|e| e.to_string())?;
        if !same_inode(&created, &metadata)
            || !metadata.is_dir()
            || metadata.mode() & 0o077 != 0
            || metadata.uid() != unsafe { libc::geteuid() }
        {
            return Err("Copy staging directory is not private".into());
        }
        Ok(Self {
            parent,
            dir: handle,
            name,
            owns_payload: false,
        })
    }
    fn payload(&self) -> PathBuf {
        fd_path(&self.dir).join("payload")
    }
}
impl Drop for Stage<'_> {
    fn drop(&mut self) {
        // Only remove a payload from our verified private stage once this
        // worker attempted its creation. Reuse the descriptor-relative,
        // identity/mount-checked remover on failure; never cross into a
        // replacement mount or follow copied symlinks during cleanup.
        let payload = self.payload();
        if self.owns_payload {
            if let Ok(meta) = fs::symlink_metadata(&payload) {
                let expected = format!(
                    "{}:{}:{}:{}:{}:{}",
                    meta.dev(),
                    meta.ino(),
                    meta.ctime(),
                    meta.ctime_nsec(),
                    meta.size(),
                    meta.mode()
                );
                if let Err(e) = super::delete::remove_checked(&payload, Some(&expected)) {
                    eprintln!("Unable to remove private copy stage: {e}");
                    return;
                }
            }
        }
        let named = fd_path(self.parent).join(&self.name);
        if let (Ok(current), Ok(original)) = (fs::symlink_metadata(&named), self.dir.metadata()) {
            if current.is_dir() && same_inode(&current, &original) {
                if let Err(e) = fs::remove_dir(&named) {
                    eprintln!("Unable to remove private copy stage: {e}");
                }
            }
        }
    }
}

/// Returns Some(actual target) only for a same-entry copy. Ordinary copies
/// and moves retain their existing conflict policy.
pub(super) fn duplicate(
    src: &Path,
    dst: &Path,
    interval: Option<Duration>,
    attempted: &mut Option<PathBuf>,
    mut progress: impl FnMut(&Path),
) -> Result<Option<PathBuf>, String> {
    let Some(name) = src.file_name() else {
        return Ok(None);
    };
    // The caller already observed an existing destination; avoid another
    // lstat on ordinary cross-folder copies.
    if dst.file_name() != Some(name) {
        return Ok(None);
    }
    let parent_path = parent(dst);
    let target_parent = dir(parent_path, false).map_err(|e| e.to_string())?;
    let parent_identity = target_parent.metadata().map_err(|e| e.to_string())?;
    let source_parent = fs::metadata(parent(src)).map_err(|e| e.to_string())?;
    if !same_inode(&parent_identity, &source_parent) {
        return Ok(None);
    }

    let source = fd_path(&target_parent).join(name);
    let initial = fs::symlink_metadata(&source).map_err(|e| e.to_string())?;
    let limit = unsafe { libc::fpathconf(target_parent.as_raw_fd(), libc::_PC_NAME_MAX) };
    let max_len = usize::try_from(limit)
        .ok()
        .filter(|&n| n > 0)
        .unwrap_or(255);
    let names = CopyName::new(name, initial.is_dir(), max_len);
    // Fail before copying if the original name cannot admit a suffix.
    names.candidate(names.first)?;
    // A private stage can remain on failure, or its eventual published
    // copy name can be uncertain. The containing directory is the smallest
    // conservative invalidation scope for this exceptional path.
    *attempted = Some(parent_path.to_owned());
    let mut stage = Stage::new(&target_parent)?;
    let payload = stage.payload();
    match fs::symlink_metadata(&payload) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => {}
        _ => return Err("Private copy stage payload is not empty".into()),
    }

    let mut cmd = Command::new("cp");
    cmd.args([
        "-a",
        "--reflink=auto",
        "--update=none-fail",
        "--no-target-directory",
        "--",
    ])
    .arg(&source)
    .arg(&payload);
    // /proc/self/fd paths must remain valid in the child. Clear CLOEXEC
    // only in the forked child, never on the worker's own descriptors.
    let fds = [target_parent.as_raw_fd(), stage.dir.as_raw_fd()];
    unsafe {
        cmd.pre_exec(move || {
            for fd in fds {
                let flags = libc::fcntl(fd, libc::F_GETFD);
                if flags < 0 || libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) < 0 {
                    return Err(io::Error::last_os_error());
                }
            }
            Ok(())
        });
    }
    stage.owns_payload = true;
    let child = cmd.spawn().map_err(|e| e.to_string())?;
    let status = super::wait_transfer(child, &payload, interval, &mut progress)?;
    if !status.success() || fs::symlink_metadata(&payload).is_err() {
        return Err("Copy failed; original not overwritten".into());
    }
    let copied = super::delete::open_child(&stage.dir, OsStr::new("payload"))?;
    let copied_identity = copied.metadata().map_err(|e| e.to_string())?;
    if stamp(&fs::symlink_metadata(&source).map_err(|e| e.to_string())?) != stamp(&initial) {
        return Err("Original item changed while copying; refusing to publish".into());
    }
    if !fs::metadata(parent_path).is_ok_and(|m| same_inode(&m, &parent_identity)) {
        return Err("Destination folder changed while copying; refusing to publish".into());
    }
    // The costly data copy is already complete. Never recopy on a name
    // collision and never fall back to ordinary rename (which could replace
    // an independent file or merge into an existing directory).
    for n in names.first..=MAX_COPIES {
        let candidate = names.candidate(n)?;
        let target = CString::new(candidate.as_bytes()).map_err(|e| e.to_string())?;
        if unsafe {
            libc::renameat2(
                stage.dir.as_raw_fd(),
                c"payload".as_ptr(),
                target_parent.as_raw_fd(),
                target.as_ptr(),
                libc::RENAME_NOREPLACE,
            )
        } == 0
        {
            stage.owns_payload = false;
            if !fs::metadata(parent_path).is_ok_and(|m| same_inode(&m, &parent_identity)) {
                return Err("Copy completed in the original directory, but its path changed; reopen that directory".into());
            }
            let actual = parent_path.join(candidate);
            if !fs::symlink_metadata(&actual).is_ok_and(|m| same_inode(&m, &copied_identity)) {
                return Err("Copy was published but its destination identity changed; refresh before retrying".into());
            }
            return Ok(Some(actual));
        }
        let error = io::Error::last_os_error();
        if !matches!(error.raw_os_error(), Some(libc::EEXIST | libc::ENOTEMPTY)) {
            return Err(format!(
                "Cannot atomically publish the copy without overwriting: {error}"
            ));
        }
    }
    Err("No unused copy name within the supported numbering range".into())
}
