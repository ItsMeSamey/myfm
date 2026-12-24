//! Effective unlink eligibility is parent-directory policy, not file mode.
//! Scan once per parent; use a single no-follow statx per entry when available.
use std::{
    ffi::{CStr, OsStr},
    fs, io,
    os::{
        fd::AsRawFd,
        unix::{
            ffi::OsStrExt,
            fs::{MetadataExt, OpenOptionsExt},
        },
    },
    path::Path,
};

pub const DENIED: u32 = 1 << 2;
pub const UNKNOWN: u32 = 1 << 3;
pub const PARENT_ACCESS: u32 = 1 << 4;
pub const STICKY: u32 = 1 << 5;
pub const IMMUTABLE: u32 = 1 << 6;
pub const READ_ONLY: u32 = 1 << 7;
const IMMUTABLE_MASK: u64 = (libc::STATX_ATTR_IMMUTABLE | libc::STATX_ATTR_APPEND) as u64;

pub struct ParentAccess {
    fd: Option<fs::File>,
    uid: u32,
    euid: u32,
    sticky: bool,
    flags: u32,
}
pub struct EntryMeta {
    pub mode: u32,
    pub uid: u32,
    pub size: u64,
    pub mtime: i64,
    attrs: u64,
    attrs_known: bool,
}
fn statx(fd: i32, name: &CStr, flags: i32) -> Option<libc::statx> {
    let mut s = std::mem::MaybeUninit::<libc::statx>::zeroed();
    (unsafe {
        libc::statx(
            fd,
            name.as_ptr(),
            flags,
            libc::STATX_BASIC_STATS,
            s.as_mut_ptr(),
        )
    } == 0)
        .then(|| unsafe { s.assume_init() })
}
fn attrs(s: &libc::statx) -> u64 {
    s.stx_attributes & s.stx_attributes_mask
}
impl ParentAccess {
    pub fn new(path: &Path) -> Self {
        let euid = unsafe { libc::geteuid() };
        let fd = fs::OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC)
            .open(path)
            .ok();
        let mut p = Self {
            fd,
            uid: euid,
            euid,
            sticky: false,
            flags: 0,
        };
        let Some(f) = p.fd.as_ref() else {
            p.flags = UNKNOWN;
            return p;
        };
        let raw = f.as_raw_fd();
        if let Ok(meta) = f.metadata() {
            p.uid = meta.uid();
            p.sticky = meta.mode() & libc::S_ISVTX != 0;
        } else {
            p.flags |= UNKNOWN;
        }
        // AT_EACCESS checks effective credentials and filesystem ACLs.
        if unsafe {
            libc::faccessat(
                raw,
                c".".as_ptr(),
                libc::W_OK | libc::X_OK,
                libc::AT_EACCESS,
            )
        } != 0
        {
            match io::Error::last_os_error().raw_os_error() {
                Some(libc::EACCES | libc::EPERM) => p.flags |= DENIED | PARENT_ACCESS,
                Some(libc::EROFS) => p.flags |= DENIED | READ_ONLY,
                _ => p.flags |= UNKNOWN,
            }
        }
        let mut mount = std::mem::MaybeUninit::<libc::statvfs>::zeroed();
        if unsafe { libc::fstatvfs(raw, mount.as_mut_ptr()) } == 0
            && unsafe { mount.assume_init() }.f_flag & libc::ST_RDONLY as libc::c_ulong != 0
        {
            p.flags |= DENIED | READ_ONLY;
        }
        if statx(raw, c"", libc::AT_EMPTY_PATH | libc::AT_SYMLINK_NOFOLLOW)
            .is_some_and(|s| attrs(&s) & IMMUTABLE_MASK != 0)
        {
            p.flags |= DENIED | IMMUTABLE;
        }
        p
    }
    pub fn entry(&self, item: &fs::DirEntry, name: &OsStr) -> io::Result<EntryMeta> {
        // Linux directory entry names fit the stack buffer; a fallback to
        // std metadata covers unusual filesystems and kernels without statx.
        let bytes = name.as_bytes();
        if let Some(f) = self.fd.as_ref()
            && bytes.len() < 256
        {
            let mut buffer = [0u8; 256];
            buffer[..bytes.len()].copy_from_slice(bytes);
            if let Ok(name) = CStr::from_bytes_with_nul(&buffer[..bytes.len() + 1])
                && let Some(s) = statx(
                    f.as_raw_fd(),
                    name,
                    libc::AT_SYMLINK_NOFOLLOW | libc::AT_NO_AUTOMOUNT,
                )
            {
                let required = libc::STATX_TYPE
                    | libc::STATX_MODE
                    | libc::STATX_UID
                    | libc::STATX_SIZE
                    | libc::STATX_MTIME;
                if s.stx_mask & required == required {
                    return Ok(EntryMeta {
                        mode: s.stx_mode as u32,
                        uid: s.stx_uid,
                        size: s.stx_size,
                        mtime: s.stx_mtime.tv_sec,
                        attrs: attrs(&s),
                        attrs_known: true,
                    });
                }
            }
        }
        let m = item.metadata()?;
        Ok(EntryMeta {
            mode: m.mode(),
            uid: m.uid(),
            size: m.size(),
            mtime: m.mtime(),
            attrs: 0,
            attrs_known: false,
        })
    }
    pub fn flags(&self, m: &EntryMeta) -> u32 {
        decide(
            self.flags | if m.attrs_known { 0 } else { UNKNOWN },
            self.euid,
            self.uid,
            self.sticky,
            m.uid,
            m.attrs,
        )
    }
}
/// A human-readable reason after a failed operation. Never replaces the
/// actual kernel/tool error and never predicts permissions from file mode.
pub fn deletion_hint(path: &Path) -> Option<&'static str> {
    let parent = ParentAccess::new(path.parent()?);
    let meta = fs::symlink_metadata(path).ok()?;
    let entry_name = std::ffi::CString::new(path.file_name()?.as_bytes()).ok()?;
    let a = parent
        .fd
        .as_ref()
        .and_then(|f| {
            statx(
                f.as_raw_fd(),
                &entry_name,
                libc::AT_SYMLINK_NOFOLLOW | libc::AT_NO_AUTOMOUNT,
            )
        })
        .map(|s| attrs(&s))
        .unwrap_or(0);
    let flags = decide(
        parent.flags,
        parent.euid,
        parent.uid,
        parent.sticky,
        meta.uid(),
        a,
    );
    if flags & READ_ONLY != 0 {
        Some("The filesystem is mounted read-only.")
    } else if flags & IMMUTABLE != 0 {
        Some("The entry or its parent is immutable or append-only.")
    } else if flags & STICKY != 0 {
        Some(
            "The parent is a sticky directory: only its owner, the entry owner, or an authorized administrator may remove this entry.",
        )
    } else if flags & PARENT_ACCESS != 0 {
        Some(
            "The current account lacks write or search access on the parent directory (mode or ACL).",
        )
    } else {
        None
    }
}
impl EntryMeta {
    pub fn dir(&self) -> bool {
        self.mode & libc::S_IFMT == libc::S_IFDIR
    }
    pub fn symlink(&self) -> bool {
        self.mode & libc::S_IFMT == libc::S_IFLNK
    }
    pub fn regular(&self) -> bool {
        self.mode & libc::S_IFMT == libc::S_IFREG
    }
}
fn decide(mut flags: u32, euid: u32, parent_uid: u32, sticky: bool, uid: u32, attrs: u64) -> u32 {
    if sticky && euid != 0 && euid != parent_uid && euid != uid {
        flags |= DENIED | STICKY;
    }
    if attrs & IMMUTABLE_MASK != 0 {
        flags |= DENIED | IMMUTABLE;
    }
    flags
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn protected_administrator_entries_distinguish_sticky_ownership() {
        assert!(protected_entry(0, 0o755, 1000));
        assert!(protected_entry(0, 0o1777, 0));
        assert!(!protected_entry(0, 0o1777, 1000));
        assert!(!protected_entry(0, 0o777, 0));
        assert!(!protected_entry(1000, 0o755, 0));
    }
    #[test]
    fn unlink_uses_parent_and_sticky_not_target_mode() {
        assert_eq!(decide(0, 1000, 0, false, 0, 0), 0);
        assert_eq!(decide(0, 1000, 0, true, 1001, 0), DENIED | STICKY);
        assert_eq!(decide(0, 1000, 0, true, 1000, 0), 0);
        assert_eq!(decide(0, 1000, 1000, true, 0, 0), 0);
        assert_eq!(decide(0, 0, 1001, true, 1001, 0), 0);
        assert_eq!(decide(UNKNOWN, 1000, 0, false, 0, 0), UNKNOWN);
        assert_eq!(
            decide(DENIED | READ_ONLY, 1000, 0, false, 1000, 0),
            DENIED | READ_ONLY
        );
        assert_eq!(
            decide(0, 1000, 0, false, 1000, libc::STATX_ATTR_IMMUTABLE as u64),
            DENIED | IMMUTABLE
        );
    }
}

// Deliberately limited elevated removal: no recursive deletion, symlinked
// ancestors, shell, or path-only authorization. A root-owned non-writable
// parent protects its entries. A root-owned sticky parent (e.g. /tmp) also
// protects an entry owned by root from unprivileged rename/unlink. It does
// NOT protect another user's own entry from that user; reject that case.
// Empty directories use atomic unlinkat(AT_REMOVEDIR), never recursive rm.
#[repr(C)]
struct OpenHow {
    flags: u64,
    mode: u64,
    resolve: u64,
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Identity {
    parent_dev: u64,
    parent_ino: u64,
    dev: u64,
    ino: u64,
}
fn protected_entry(parent_uid: u32, parent_mode: u32, entry_uid: u32) -> bool {
    parent_uid == 0
        && (parent_mode & 0o022 == 0 || (parent_mode & libc::S_ISVTX != 0 && entry_uid == 0))
}
fn protected_leaf(path: &Path) -> Result<(fs::File, std::ffi::CString, Identity, bool), String> {
    use std::os::fd::FromRawFd;
    if !path.is_absolute()
        || path
            .components()
            .any(|c| matches!(c, std::path::Component::ParentDir))
    {
        return Err("Administrator deletion requires an absolute non-traversing path".into());
    }
    let parent = path.parent().ok_or("Missing parent directory")?;
    let name = std::ffi::CString::new(path.file_name().ok_or("Missing file name")?.as_bytes())
        .map_err(|_| "Invalid file name")?;
    let path_c =
        std::ffi::CString::new(parent.as_os_str().as_bytes()).map_err(|_| "Invalid parent path")?;
    let how = OpenHow {
        flags: (libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC) as u64,
        mode: 0,
        resolve: 0x02 | 0x04,
    };
    let raw = unsafe {
        libc::syscall(
            libc::SYS_openat2,
            libc::AT_FDCWD,
            path_c.as_ptr(),
            &how,
            size_of::<OpenHow>(),
        )
    };
    if raw < 0 {
        return Err("Cannot safely authorize this parent (symlink or unavailable openat2)".into());
    }
    let directory = unsafe { fs::File::from_raw_fd(raw as i32) };
    let p = directory.metadata().map_err(|e| e.to_string())?;
    let mut st = std::mem::MaybeUninit::<libc::stat>::zeroed();
    if unsafe {
        libc::fstatat(
            directory.as_raw_fd(),
            name.as_ptr(),
            st.as_mut_ptr(),
            libc::AT_SYMLINK_NOFOLLOW,
        )
    } != 0
    {
        return Err(io::Error::last_os_error().to_string());
    }
    let st = unsafe { st.assume_init() };
    if !protected_entry(p.uid(), p.mode(), st.st_uid) {
        if p.uid() == 0 && p.mode() & libc::S_ISVTX != 0 {
            return Err("This sticky directory protects entries by ownership. The selected entry belongs to another user and can be replaced by that owner; safe administrator deletion is not available for it".into());
        }
        return Err("Administrator removal requires a root-owned parent that prevents unprivileged replacement of the selected entry".into());
    }
    if !matches!(
        st.st_mode & libc::S_IFMT,
        libc::S_IFREG | libc::S_IFLNK | libc::S_IFDIR
    ) {
        return Err("Administrator removal supports individual files, symbolic links and empty folders, not devices or special entries".into());
    }
    Ok((
        directory,
        name,
        Identity {
            parent_dev: p.dev(),
            parent_ino: p.ino(),
            dev: st.st_dev as u64,
            ino: st.st_ino as u64,
        },
        st.st_mode & libc::S_IFMT == libc::S_IFDIR,
    ))
}
pub fn privileged_probe(path: &Path) -> Result<(), String> {
    let (_, _, id, directory) = protected_leaf(path)?;
    // Decimal strings preserve 64-bit inode/device identities across Qt JSON.
    println!(
        "{}",
        serde_json::json!({"parent_dev":id.parent_dev.to_string(),"parent_ino":id.parent_ino.to_string(),"dev":id.dev.to_string(),"ino":id.ino.to_string(),"directory":directory})
    );
    Ok(())
}
pub fn privileged_unlink(path: &Path, expected: [&str; 4]) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0
        || std::env::var("PKEXEC_UID")
            .ok()
            .and_then(|v| v.parse::<u32>().ok())
            .is_none_or(|uid| uid == 0)
    {
        return Err("Explicit native administrator authorization is required".into());
    }
    let parse = |s: &str| {
        s.parse::<u64>()
            .map_err(|_| "Invalid authorization identity".to_owned())
    };
    let wanted = Identity {
        parent_dev: parse(expected[0])?,
        parent_ino: parse(expected[1])?,
        dev: parse(expected[2])?,
        ino: parse(expected[3])?,
    };
    let (parent, name, actual, directory) = protected_leaf(path)?;
    if wanted != actual {
        return Err("File or parent changed since authorization; nothing deleted".into());
    }
    let flags = if directory { libc::AT_REMOVEDIR } else { 0 };
    if unsafe { libc::unlinkat(parent.as_raw_fd(), name.as_ptr(), flags) } != 0 {
        let err = io::Error::last_os_error();
        if directory && matches!(err.raw_os_error(), Some(libc::ENOTEMPTY | libc::EEXIST)) {
            return Err("Folder is not empty; elevated recursive deletion is not supported and nothing was removed".into());
        }
        return Err(format!("Cannot remove the selected entry: {err}"));
    }
    Ok(())
}
