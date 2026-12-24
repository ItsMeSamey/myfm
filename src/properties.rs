//! Single-entry property snapshots and non-elevated, identity-bound mutations.
//! O_PATH avoids requiring read permission (even mode 000 owners may chmod),
//! never follows the final symlink, and keeps mutations bound to the checked
//! inode if another process replaces or renames its pathname.
use serde_json::{Value, json};
use std::{
    ffi::CStr,
    fs::{self, File, Metadata},
    io,
    os::{
        fd::AsRawFd,
        unix::fs::{MetadataExt, OpenOptionsExt},
    },
    path::Path,
};

fn open(path: &Path) -> Result<File, String> {
    if !path.is_absolute() {
        return Err("Properties require an absolute local path".into());
    }
    fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(path)
        .map_err(|e| e.to_string())
}
fn metadata(file: &File) -> Result<Metadata, String> {
    file.metadata().map_err(|e| e.to_string())
}
fn user_name(uid: u32) -> String {
    let mut entry = std::mem::MaybeUninit::<libc::passwd>::zeroed();
    let mut result = std::ptr::null_mut();
    let mut buffer = vec![0u8; 16384];
    let status = unsafe {
        libc::getpwuid_r(
            uid,
            entry.as_mut_ptr(),
            buffer.as_mut_ptr().cast(),
            buffer.len(),
            &mut result,
        )
    };
    if status == 0 && !result.is_null() {
        unsafe { CStr::from_ptr((*result).pw_name) }
            .to_string_lossy()
            .into_owned()
    } else {
        uid.to_string()
    }
}
fn group_name(gid: u32) -> String {
    let mut entry = std::mem::MaybeUninit::<libc::group>::zeroed();
    let mut result = std::ptr::null_mut();
    let mut buffer = vec![0u8; 16384];
    let status = unsafe {
        libc::getgrgid_r(
            gid,
            entry.as_mut_ptr(),
            buffer.as_mut_ptr().cast(),
            buffer.len(),
            &mut result,
        )
    };
    if status == 0 && !result.is_null() {
        unsafe { CStr::from_ptr((*result).gr_name) }
            .to_string_lossy()
            .into_owned()
    } else {
        gid.to_string()
    }
}
fn groups(current: u32) -> Vec<u32> {
    let mut groups = vec![current, unsafe { libc::getegid() }];
    let count = unsafe { libc::getgroups(0, std::ptr::null_mut()) };
    if (1..=65536).contains(&count) {
        let mut ids = vec![0; count as usize];
        let n = unsafe { libc::getgroups(count, ids.as_mut_ptr()) };
        if n >= 0 {
            groups.extend_from_slice(&ids[..n as usize]);
        }
    }
    groups.sort_unstable();
    groups.dedup();
    groups
}
fn kind(m: &Metadata) -> &'static str {
    match m.mode() & libc::S_IFMT {
        libc::S_IFREG => "File",
        libc::S_IFDIR => "Folder",
        libc::S_IFLNK => "Symbolic link",
        libc::S_IFIFO => "Named pipe",
        libc::S_IFSOCK => "Socket",
        libc::S_IFCHR => "Character device",
        libc::S_IFBLK => "Block device",
        _ => "Special file",
    }
}
fn editable(m: &Metadata) -> bool {
    matches!(m.mode() & libc::S_IFMT, libc::S_IFREG | libc::S_IFDIR) && {
        let uid = unsafe { libc::geteuid() };
        uid == 0 || uid == m.uid()
    }
}
// Linux readlinkat with an empty path reads the exact symbolic-link
// inode held by an O_PATH | O_NOFOLLOW descriptor. A pathname reread
// could instead describe a replacement link (or unrelated file).
fn pinned_link_target(file: &File, size_hint: u64) -> Option<String> {
    const MAX_TARGET: usize = 64 * 1024;
    let mut capacity = usize::try_from(size_hint.saturating_add(1))
        .unwrap_or(MAX_TARGET)
        .clamp(128, 4096);
    loop {
        let mut bytes = vec![0u8; capacity];
        let read = unsafe {
            libc::readlinkat(
                file.as_raw_fd(),
                c"".as_ptr(),
                bytes.as_mut_ptr().cast(),
                bytes.len(),
            )
        };
        if read < 0 {
            return None;
        }
        let read = read as usize;
        if read < capacity {
            bytes.truncate(read);
            // Preserve the former display semantics for non-UTF-8 paths.
            return Some(String::from_utf8_lossy(&bytes).into_owned());
        }
        // readlinkat does not NUL-terminate or distinguish truncation from
        // an exact fit. Retry a bounded number of times; never display a
        // silently truncated target or fall back to the untrusted pathname.
        if capacity == MAX_TARGET {
            return None;
        }
        capacity = capacity.saturating_mul(2).min(MAX_TARGET);
    }
}
// Use the same pinned inode metadata as the other mutation preconditions.
// High-resolution ctime catches ordinary reuse and changes to ACLs, mode,
// ownership or hardlink topology even when the visible mode is unchanged.
fn ctime_ns(m: &Metadata) -> i128 {
    i128::from(m.ctime()) * 1_000_000_000 + i128::from(m.ctime_nsec())
}
fn birth_ns(m: &Metadata) -> Option<String> {
    m.created().ok().map(|time| {
        let nanos = match time.duration_since(std::time::UNIX_EPOCH) {
            Ok(duration) => duration.as_nanos() as i128,
            Err(error) => -(error.duration().as_nanos() as i128),
        };
        nanos.to_string()
    })
}
fn snapshot(m: &Metadata, file: &File) -> Value {
    let can_edit = editable(m);
    let root = unsafe { libc::geteuid() } == 0;
    let group_ids = if can_edit {
        groups(m.gid())
    } else {
        vec![m.gid()]
    };
    let available: Vec<_> = group_ids
        .into_iter()
        .map(|gid| json!({"id":gid.to_string(),"name":group_name(gid)}))
        .collect();
    let link = if m.file_type().is_symlink() {
        pinned_link_target(file, m.size())
    } else {
        None
    };
    // Resolve only the already-opened directory descriptor. The final
    // symlink was never followed; an ancestor alias can still identify
    // a genuine directory. The shared scanner rechecks dev/ino on this
    // canonical path before reading anything.
    let scan_path = if m.is_dir() {
        fs::read_link(format!("/proc/self/fd/{}", file.as_raw_fd()))
            .ok().and_then(|path| path.into_os_string().into_string().ok())
    } else { None };
    json!({
        "kind":kind(m), "size":m.size().to_string(),"scan_path":scan_path,
        "allocated":m.blocks().saturating_mul(512).to_string(),
        "uid":m.uid().to_string(),"gid":m.gid().to_string(),
        "owner":user_name(m.uid()),"group":group_name(m.gid()),"groups":available,
        "mode":format!("{:04o}",m.mode()&0o7777),"dev":m.dev().to_string(),"ino":m.ino().to_string(),
        "links":m.nlink().to_string(),"ctime_ns":ctime_ns(m).to_string(),"birth_ns":birth_ns(m),"modified":m.mtime().to_string(),
        "accessed":m.atime().to_string(),"changed":m.ctime().to_string(),
        "created":m.created().ok().and_then(|d|d.duration_since(std::time::UNIX_EPOCH).ok()).map(|d|d.as_secs().to_string()),
        "link":link,"editable":can_edit,"owner_editable":can_edit&&root
    })
}
pub fn inspect(path: &Path) -> Result<(), String> {
    let f = open(path)?;
    println!("{}", snapshot(&metadata(&f)?, &f));
    Ok(())
}
fn number(v: &str) -> Result<u64, String> {
    v.parse().map_err(|_| "Invalid file identity".into())
}
fn mode(v: &str) -> Result<u32, String> {
    if v.is_empty() || v.len() > 4 || !v.bytes().all(|b| (b'0'..=b'7').contains(&b)) {
        return Err("Enter an octal mode from 0000 through 7777".into());
    }
    u32::from_str_radix(v, 8).map_err(|_| "Invalid permissions".into())
}
fn set_mode(f: &File, value: u32) -> Result<(), String> {
    if unsafe {
        libc::syscall(
            libc::SYS_fchmodat2,
            f.as_raw_fd(),
            c"".as_ptr(),
            value as libc::mode_t,
            libc::AT_EMPTY_PATH,
        )
    } != 0
    {
        let e = io::Error::last_os_error();
        return Err(format!(
            "Cannot change permissions on the selected file: {e}"
        ));
    }
    Ok(())
}
pub fn change(path: &Path, expected: [&str; 8], field: &str, value: &str) -> Result<(), String> {
    let f = open(path)?;
    let m = metadata(&f)?;
    if m.dev() != number(expected[0])?
        || m.ino() != number(expected[1])?
        || (m.mode() & 0o7777) != mode(expected[2])?
        || u64::from(m.uid()) != number(expected[3])?
        || u64::from(m.gid()) != number(expected[4])?
        || ctime_ns(&m) != expected[5].parse::<i128>().map_err(|_| "Invalid file change time")?
        || m.nlink() != number(expected[6])?
        // A birth timestamp strengthens identity where the filesystem
        // exposes one. Missing birth time is honestly represented as an
        // empty string, not fabricated or required on unsupported filesystems.
        || (!expected[7].is_empty() && birth_ns(&m).as_deref() != Some(expected[7]))
    {
        return Err(
            "File or permissions changed since the dialog opened; reopen Properties".into(),
        );
    }
    if !editable(&m) {
        return Err("Only owners or authorized administrators may edit regular file and folder permissions; symbolic links are not followed".into());
    }
    match field {
        "mode" => set_mode(&f, mode(value)?)?,
        "group" | "owner" => {
            let id = value.parse::<u32>().map_err(|_| "Invalid ownership ID")?;
            if id == u32::MAX {
                return Err("Invalid ownership ID".into());
            }
            if field == "owner" && unsafe { libc::geteuid() } != 0 {
                return Err("Changing owner requires administrator privileges".into());
            }
            let (uid, gid) = if field == "owner" {
                (id, u32::MAX)
            } else {
                (u32::MAX, id)
            };
            if unsafe {
                libc::fchownat(
                    f.as_raw_fd(),
                    c"".as_ptr(),
                    uid,
                    gid,
                    libc::AT_EMPTY_PATH | libc::AT_SYMLINK_NOFOLLOW,
                )
            } != 0
            {
                return Err(format!(
                    "Cannot change ownership: {}",
                    io::Error::last_os_error()
                ));
            }
        }
        _ => return Err("Unsupported properties operation".into()),
    }
    let updated = metadata(&f)?;
    // Do not replace the dialog's target with another object at the same name.
    let current = metadata(&open(path)?)?;
    if (current.dev(), current.ino()) != (updated.dev(), updated.ino()) {
        return Err(
            "The selected inode was updated, but the path changed; reopen Properties".into(),
        );
    }
    println!("{}", snapshot(&updated, &f));
    Ok(())
}
pub fn chmod(path: &Path, value: &str) -> Result<(), String> {
    let f = open(path)?;
    if !editable(&metadata(&f)?) {
        return Err("Cannot change permissions on a symbolic link, special file or file owned by another user".into());
    }
    set_mode(&f, mode(value)?)
}


#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::{ffi::OsStrExt, fs::{DirBuilderExt, symlink}};
    use std::path::PathBuf;
    #[test]
    fn properties_symlink_snapshot_stays_bound_to_original_open_inode() {
        let root = std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&root).unwrap();
        let unique = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)
            .unwrap().as_nanos();
        let dir = root.join(format!("properties-pinned-link-{}-{unique}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&dir).unwrap();
        struct Cleanup(PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) { let _ = fs::remove_dir_all(&self.0); }
        }
        let _cleanup = Cleanup(dir.clone());
        let link = dir.join("selected");
        let old = dir.join("old");

        // A large, non-UTF-8 dangling target, so the test also exercises
        // bounded growth from an intentionally small size hint.
        let mut expected = b"original-".to_vec();
        expected.extend(std::iter::repeat_n(b'x', 530));
        expected.push(0xff);
        symlink(std::ffi::OsStr::from_bytes(&expected), &link).unwrap();
        let original = open(&link).unwrap();
        let original_meta = metadata(&original).unwrap();
        fs::rename(&link, &old).unwrap();
        symlink("replacement", &link).unwrap();

        let displayed = String::from_utf8_lossy(&expected);
        assert_eq!(pinned_link_target(&original, 0).as_deref(), Some(displayed.as_ref()));
        let original_snapshot = snapshot(&original_meta, &original);
        assert_eq!(original_snapshot["kind"], "Symbolic link");
        assert_eq!(original_snapshot["link"].as_str(), Some(displayed.as_ref()));
        assert_eq!(original_snapshot["ino"].as_str(), Some(original_meta.ino().to_string().as_str()));
        assert_eq!(original_snapshot["editable"], false);

        let replacement = open(&link).unwrap();
        let replacement_meta = metadata(&replacement).unwrap();
        assert_ne!(replacement_meta.ino(), original_meta.ino());
        let replacement_snapshot = snapshot(&replacement_meta, &replacement);
        assert_eq!(replacement_snapshot["link"], "replacement");
        assert_eq!(replacement_snapshot["editable"], false);
    }
}
