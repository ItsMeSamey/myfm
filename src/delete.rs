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
fn contains_mount(path: &Path, mountinfo: &[u8]) -> bool {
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
pub fn remove(path: &Path) -> Result<(), String> {
    if !path.is_absolute() || path.file_name().is_none() {
        return Err("Refusing to permanently delete an invalid path or filesystem root".into());
    }
    let meta = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if !meta.is_dir() {
        return fs::remove_file(path).map_err(|e| with_hint(path, e.to_string()));
    }
    let canonical = path.canonicalize().map_err(|e| e.to_string())?;
    if canonical.parent().is_none() {
        return Err("Refusing to delete filesystem root".into());
    }
    let mounts = fs::read("/proc/self/mountinfo")
        .map_err(|e| format!("Cannot verify mounted subdirectories: {e}"))?;
    if contains_mount(&canonical, &mounts) {
        return Err("Refusing to delete a mounted filesystem or folder containing one".into());
    }
    let current = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    let resolved = fs::symlink_metadata(&canonical).map_err(|e| e.to_string())?;
    if !current.is_dir()
        || !resolved.is_dir()
        || (meta.dev(), meta.ino()) != (current.dev(), current.ino())
        || (meta.dev(), meta.ino()) != (resolved.dev(), resolved.ino())
    {
        return Err("Selected directory changed before permanent deletion".into());
    }
    // Coreutils is already a base runtime dependency. Its additional runtime
    // one-filesystem and preserve-root guards cover mount changes after the check.
    let output = std::process::Command::new("rm")
        .args([
            "--recursive",
            "--one-file-system",
            "--preserve-root=all",
            "--",
        ])
        .arg(path)
        .output()
        .map_err(|e| e.to_string())?;
    if output.status.success() {
        Ok(())
    } else {
        Err(with_hint(
            path,
            String::from_utf8_lossy(&output.stderr).into_owned(),
        ))
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mount_path_guards() {
        let data=b"1 0 8:1 / / rw - ext4 /dev/a rw\n2 1 8:2 / /tmp/owned/nested\\040mount rw - ext4 /dev/b rw\n";
        assert!(contains_mount(Path::new("/"), data));
        assert!(contains_mount(Path::new("/tmp/owned"), data));
        assert!(!contains_mount(Path::new("/tmp/owned-sibling"), data));
        assert_eq!(mount_path(b"/a\\134b\\040c"), PathBuf::from("/a\\b c"));
    }
}
