//! Explicit permanent delete from normal file operations. Never descend a
//! mounted filesystem accidentally; symlinks are removed without following.
use std::{
    ffi::OsStr,
    fs,
    os::unix::{ffi::OsStrExt, fs::MetadataExt},
    path::{Path, PathBuf},
};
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
            if let Ok(value) = u8::try_from(value) {
                bytes.push(value);
                i += 4;
            } else {
                bytes.push(field[i]);
                i += 1;
            }
        } else {
            bytes.push(field[i]);
            i += 1;
        }
    }
    PathBuf::from(OsStr::from_bytes(&bytes))
}
pub(crate) fn contains_mount(path: &Path, mountinfo: &[u8]) -> bool {
    mountinfo
        .split(|&b| b == b'\n')
        .filter_map(|line| line.split(|&b| b == b' ').nth(4))
        .filter(|p| !p.is_empty())
        .any(|p| mount_path(p).starts_with(path))
}
fn with_hint(path: &Path, message: String) -> String {
    if let Some(reason) = crate::access::deletion_hint(path) {
        format!("{message}\n{reason}")
    } else {
        message
    }
}
// Check mountinfo, not just st_dev: a bind mount can have the same device.
pub(crate) fn guard_mounts(path: &Path) -> Result<(), String> {
    let canonical = path.canonicalize().map_err(|e| e.to_string())?;
    let mounts = fs::read("/proc/self/mountinfo")
        .map_err(|e| format!("Cannot verify mounted subdirectories: {e}"))?;
    if contains_mount(&canonical, &mounts) {
        return Err("Refusing to operate on a mounted filesystem or folder containing one".into());
    }
    Ok(())
}

#[repr(C)]
struct OpenHow {
    flags: u64,
    mode: u64,
    resolve: u64,
}
pub(crate) fn open_child(parent: &fs::File, name: &OsStr) -> Result<fs::File, String> {
    use std::os::fd::{AsRawFd, FromRawFd};
    let name = std::ffi::CString::new(name.as_bytes()).map_err(|e| e.to_string())?;
    let how = OpenHow {
        flags: (libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC) as u64,
        mode: 0,
        // NO_XDEV | NO_MAGICLINKS | NO_SYMLINKS | BENEATH.
        // A final symlink can be opened as an O_PATH|O_NOFOLLOW handle.
        resolve: 0x01 | 0x02 | 0x04 | 0x08,
    };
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
            "Cannot safely open child: {}",
            std::io::Error::last_os_error()
        ));
    }
    Ok(unsafe { fs::File::from_raw_fd(raw as i32) })
}
pub(crate) fn held_path(file: &fs::File) -> PathBuf {
    use std::os::fd::AsRawFd;
    PathBuf::from(format!("/proc/self/fd/{}", file.as_raw_fd()))
}
fn same_inode(a: &fs::Metadata, b: &fs::Metadata) -> bool {
    (a.dev(), a.ino(), a.mode() & libc::S_IFMT) == (b.dev(), b.ino(), b.mode() & libc::S_IFMT)
}
fn remove_child(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    depth: usize,
) -> Result<(), String> {
    if depth > 512 {
        return Err("Folder nesting exceeds safe traversal depth".into());
    }
    use std::os::fd::AsRawFd;
    let child = open_child(parent, name)?;
    let meta = child.metadata().map_err(|e| e.to_string())?;
    if !same_inode(&meta, expected)
        || (meta.ctime(), meta.ctime_nsec(), meta.size())
            != (expected.ctime(), expected.ctime_nsec(), expected.size())
    {
        return Err("Selected object changed before deletion".into());
    }
    if meta.is_dir() {
        // This traversal uses opened parent descriptors. Each next child is
        // independently checked by the kernel for mount crossings, including
        // same-device bind mounts, even if mounts change after preflight.
        for entry in fs::read_dir(held_path(&child)).map_err(|e| e.to_string())? {
            let entry = entry.map_err(|e| e.to_string())?;
            let current = entry.metadata().map_err(|e| e.to_string())?;
            remove_child(&child, &entry.file_name(), &current, depth + 1)?;
        }
    }
    let current = open_child(parent, name)?
        .metadata()
        .map_err(|e| e.to_string())?;
    if !same_inode(&meta, &current) {
        return Err("Selected object changed during deletion".into());
    }
    let name = std::ffi::CString::new(name.as_bytes()).map_err(|e| e.to_string())?;
    if unsafe {
        libc::unlinkat(
            parent.as_raw_fd(),
            name.as_ptr(),
            if meta.is_dir() { libc::AT_REMOVEDIR } else { 0 },
        )
    } != 0
    {
        return Err(std::io::Error::last_os_error().to_string());
    }
    Ok(())
}
pub fn remove(path: &Path) -> Result<(), String> {
    if !path.is_absolute() || path.file_name().is_none() {
        return Err("Refusing to permanently delete an invalid path or filesystem root".into());
    }
    remove_checked(path, None)
}
pub fn remove_checked(path: &Path, expected: Option<&str>) -> Result<(), String> {
    if !path.is_absolute() || path.file_name().is_none() {
        return Err("Refusing invalid delete path".into());
    }
    let meta = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if let Some(expected) = expected {
        let actual = format!(
            "{}:{}:{}:{}:{}:{}",
            meta.dev(),
            meta.ino(),
            meta.ctime(),
            meta.ctime_nsec(),
            meta.size(),
            meta.mode()
        );
        if actual != expected {
            return Err("Selected object changed since confirmation".into());
        }
    }
    if meta.is_dir() {
        guard_mounts(path)?;
    }
    use std::os::unix::fs::OpenOptionsExt;
    let parent = fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC)
        .open(path.parent().ok_or("Invalid parent")?)
        .map_err(|e| e.to_string())?;
    remove_child(
        &parent,
        path.file_name().ok_or("Invalid filename")?,
        &meta,
        0,
    )
    .map_err(|e| with_hint(path, e))
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn guarded_delete_preserves_replacement_and_symlink_target() {
        let path = std::env::current_dir()
            .unwrap()
            .join(".tmp")
            .join(format!("delete-guard-{}", std::process::id()));
        fs::create_dir_all(&path).unwrap();
        let outside = path.join("outside");
        let target = path.join("target");
        fs::create_dir(&outside).unwrap();
        fs::write(outside.join("untouched"), b"safe").unwrap();
        fs::create_dir(&target).unwrap();
        std::os::unix::fs::symlink(&outside, target.join("link")).unwrap();
        let original = path.join("original");
        fs::write(&original, b"old").unwrap();
        let identity = crate::undo::identity(&original).unwrap();
        fs::rename(&original, path.join("held-old")).unwrap();
        fs::write(&original, b"replacement").unwrap();
        assert!(remove_checked(&original, Some(&identity)).is_err());
        assert_eq!(fs::read(&original).unwrap(), b"replacement");
        remove(&target).unwrap();
        assert_eq!(fs::read(outside.join("untouched")).unwrap(), b"safe");
        remove(&path).unwrap();
    }
    #[test]
    fn mount_path_guards() {
        let data=b"1 0 8:1 / / rw - ext4 /dev/a rw\n2 1 8:1 /other /tmp/owned/nested\\040mount rw - ext4 /dev/b rw\n";
        assert!(contains_mount(Path::new("/"), data));
        assert!(contains_mount(Path::new("/tmp/owned"), data));
        assert!(!contains_mount(Path::new("/tmp/owned-sibling"), data));
        assert_eq!(mount_path(b"/a\\134b\\040c"), PathBuf::from("/a\\b c"));
    }
}
