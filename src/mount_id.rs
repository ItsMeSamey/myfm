//! Mount IDs must use the same non-unique namespace as /proc/self/mountinfo.
use std::{fs::File, io, os::fd::AsRawFd};

fn statx_mount_id(file: &File) -> Option<u64> {
    let mut info = std::mem::MaybeUninit::<libc::statx>::zeroed();
    let result = unsafe {
        libc::statx(
            file.as_raw_fd(), c"".as_ptr(),
            libc::AT_EMPTY_PATH | libc::AT_SYMLINK_NOFOLLOW,
            libc::STATX_MNT_ID, info.as_mut_ptr(),
        )
    };
    if result != 0 { return None; }
    let info = unsafe { info.assume_init() };
    (info.stx_mask & libc::STATX_MNT_ID != 0).then_some(info.stx_mnt_id)
}

fn fdinfo_mount_id(file: &File) -> io::Result<Option<u64>> {
    let raw = std::fs::read_to_string(format!("/proc/self/fdinfo/{}", file.as_raw_fd()))?;
    Ok(raw.lines().find_map(|line| {
        line.strip_prefix("mnt_id:").and_then(|value| value.trim().parse().ok())
    }))
}

pub(super) fn mount_id(file: &File) -> io::Result<Option<u64>> {
    match statx_mount_id(file) {
        Some(id) => Ok(Some(id)),
        None => fdinfo_mount_id(file),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::OpenOptionsExt;
    #[test]
    fn exact_legacy_mount_id_from_original_fd() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("owned");
        std::fs::write(&path, b"owned").unwrap();
        let f = File::open(&path).unwrap();
        let p = std::fs::OpenOptions::new().read(true)
            .custom_flags(libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&path).unwrap();
        for file in [&f, &p, &File::open("/proc/self").unwrap()] {
            let expected = fdinfo_mount_id(file).unwrap();
            assert!(expected.is_some());
            assert_eq!(mount_id(file).unwrap(), expected);
            if let Some(fast) = statx_mount_id(file) {
                assert_eq!(Some(fast), expected);
            }
        }
        // A held descriptor must continue identifying its original mount
        // even if the original name disappears.
        std::fs::remove_file(path).unwrap();
        assert_eq!(mount_id(&p).unwrap(), fdinfo_mount_id(&p).unwrap());
    }
}
