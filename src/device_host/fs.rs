//! Path confinement for the linked host. Only an opened, checked inode is
//! ever reopened; a peer cannot supply a pathname for the host to read.
use super::{Result, denied, require};
use libc::{O_CLOEXEC, O_DIRECTORY, O_NOFOLLOW, O_NONBLOCK, O_PATH, O_RDONLY, O_WRONLY};
use std::{
    fs::{self, File, Metadata},
    io,
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::{ffi::OsStrExt, fs::MetadataExt},
    },
    path::{Path, PathBuf},
};
const FLAGS: i32 = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
const SYSTEM: &[&str] = &[
    "/boot",
    "/dev",
    "/etc",
    "/proc",
    "/root",
    "/sys",
    "/usr",
    "/bin",
    "/lib",
    "/lib64",
    "/sbin",
    "/var",
    "/opt",
    "/snap",
    "/run/credentials",
];
const DENIED: &[&str] = &[
    ".trash",
    ".config",
    ".local",
    ".cache",
    ".mozilla",
    ".pki",
    ".docker",
    ".kube",
    ".git",
    ".bash_history",
    ".zsh_history",
    ".npmrc",
    ".pypirc",
    ".authinfo",
    ".xauthority",
    "cookies",
    "cookies.sqlite",
    "login data",
    "shadow",
    "gshadow",
    "wallets",
    ".ssh",
    ".gnupg",
    ".git-credentials",
    ".netrc",
    ".aws",
    ".password-store",
    "keyrings",
    "keystore",
    "credentials",
    "passwords",
    "mypass",
    "mysync",
    "system volume information",
    "$recycle.bin",
    "lost+found",
    "id_rsa",
    "id_ed25519",
    "id_ecdsa",
    "id_dsa",
    "gnupg",
    "keychain",
    "secrets",
];
pub(super) fn confined_name(name: &str, volume: bool) -> Result<&str> {
    use unicode_casefold::UnicodeCaseFold;
    let folded: String = name.case_fold().collect();
    require(
        !name.is_empty()
            && name.len() <= 255
            && name != "."
            && name != ".."
            && (volume || !name.starts_with('.'))
            && !name
                .chars()
                .any(|c| c == '/' || c == '\\' || c <= '\x1f' || c == '\x7f')
            && !DENIED.contains(&folded.as_str())
            && folded != ".env"
            && ![".trash-", ".env.", "id_rsa.", "id_ed25519."]
                .iter()
                .any(|p| folded.starts_with(p))
            && ![
                ".mypass", ".kdbx", ".kdb", ".p12", ".pfx", ".pem", ".key", ".jks",
            ]
            .iter()
            .any(|p| folded.ends_with(p)),
    )?;
    Ok(name)
}
pub(super) fn allowed_system_path(path: &Path) -> bool {
    !SYSTEM.iter().any(|p| path.starts_with(p))
}
pub(super) fn identity(m: &Metadata) -> (u64, u64) {
    (m.dev(), m.ino())
}
pub(super) fn mount(file: &File) -> Result<u64> {
    crate::mount_id::mount_id(file)?.ok_or_else(denied)
}
fn c_name(name: &std::ffi::OsStr) -> Result<std::ffi::CString> {
    std::ffi::CString::new(name.as_bytes()).map_err(|_| denied())
}
fn cvt(n: i32) -> Result<i32> {
    if n < 0 {
        Err(io::Error::last_os_error().into())
    } else {
        Ok(n)
    }
}
pub(super) fn open_at(
    parent: &File,
    name: &std::ffi::OsStr,
    flags: i32,
    mode: u32,
) -> Result<File> {
    let name = c_name(name)?;
    let fd = cvt(unsafe { libc::openat(parent.as_raw_fd(), name.as_ptr(), flags | FLAGS, mode) })?;
    Ok(unsafe { File::from_raw_fd(fd) })
}
fn open(path: &Path, flags: i32) -> Result<File> {
    let name = c_name(path.as_os_str())?;
    let fd = cvt(unsafe { libc::open(name.as_ptr(), flags | FLAGS) })?;
    Ok(unsafe { File::from_raw_fd(fd) })
}
pub(super) fn proc_path(file: &File) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}", file.as_raw_fd()))
}
pub(super) fn reopen(file: &File, flags: i32) -> Result<File> {
    let path = c_name(proc_path(file).as_os_str())?;
    let fd = cvt(unsafe { libc::open(path.as_ptr(), flags | O_CLOEXEC | O_NONBLOCK) })?;
    let out = unsafe { File::from_raw_fd(fd) };
    require(identity(&file.metadata()?) == identity(&out.metadata()?))?;
    Ok(out)
}
pub(super) struct Opened {
    pub file: File,
    pub info: Metadata,
    pub binding: String,
}
#[derive(Debug)]
pub(super) struct ListingParentChanged;
impl std::fmt::Display for ListingParentChanged {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("linked directory changed or became inaccessible during listing")
    }
}
impl std::error::Error for ListingParentChanged {}
pub(super) fn opened(
    home: &Path,
    root: &str,
    parts: &[String],
    write: bool,
    volume: bool,
) -> Result<Opened> {
    opened_inner(home, root, parts, write, volume, None)
}
pub(super) fn opened_listing_child(
    home: &Path,
    root: &str,
    parts: &[String],
    volume: bool,
    parent: (u64, u64),
) -> Result<Opened> {
    require(!parts.is_empty())?;
    opened_inner(home, root, parts, false, volume, Some(parent))
}
fn opened_inner(
    home: &Path,
    root: &str,
    parts: &[String],
    write: bool,
    volume: bool,
    listing_parent: Option<(u64, u64)>,
) -> Result<Opened> {
    let path = Path::new(root);
    let exact = path.components().collect::<PathBuf>();
    require(
        path.is_absolute()
            && exact.to_str() == Some(root)
            && (volume || path != home)
            && (volume || root != "/")
            && !["/tmp", "/home", "/media", "/mnt", "/run/media"].contains(&root)
            && ((volume && root == "/boot" && !write) || allowed_system_path(path))
            && !(path.starts_with("/run") && !path.starts_with("/run/media"))
            && !(path.starts_with("/home") && !path.starts_with(home)),
    )?;
    let mut file = open(Path::new("/"), O_PATH | O_DIRECTORY)?;
    for component in path.components().skip(1) {
        let name = component.as_os_str().to_str().ok_or_else(denied)?;
        file = open_at(
            &file,
            std::ffi::OsStr::new(confined_name(name, false)?),
            O_PATH | O_DIRECTORY,
            0,
        )?;
    }
    let mut info = file.metadata()?;
    require(volume || info.uid() == unsafe { libc::getuid() })?;
    let device = mount(&file)?;
    let binding = format!("{}:{}:{}", info.dev(), info.ino(), device);
    if root == "/" && !parts.is_empty() {
        require(
            ![
                "proc", "dev", "sys", "run", "root", "boot", "tmp", "etc", "var",
            ]
            .contains(&parts[0].as_str()),
        )?;
        if parts[0] == "home" && parts.len() > 1 {
            require(Path::new("/").join(parts.join("/")).starts_with(home))?;
        }
    }
    for (index, name) in parts.iter().enumerate() {
        // The final child must be opened from the same directory inode
        // that supplied the listing names. The metadata is already held
        // from the original root/ancestor mount checks, with no new stat.
        if index + 1 == parts.len()
            && listing_parent.is_some_and(|expected| identity(&info) != expected)
        {
            return Err(ListingParentChanged.into());
        }
        file = open_at(
            &file,
            std::ffi::OsStr::new(confined_name(name, volume)?),
            O_PATH,
            0,
        )?;
        info = file.metadata()?;
        require(mount(&file)? == device && (info.is_dir() || info.is_file() && info.nlink() == 1))?;
    }
    let reopened = reopen(&file, if write { O_WRONLY } else { O_RDONLY })?;
    Ok(Opened {
        file: reopened,
        info,
        binding,
    })
}
pub(super) fn names(file: &File) -> Result<impl Iterator<Item = Result<String>>> {
    Ok(fs::read_dir(proc_path(file))?.map(|e| {
        e.map_err(Into::into)
            .and_then(|e| e.file_name().into_string().map_err(|_| denied()))
    }))
}
pub(super) fn child_meta(parent: &File, name: &str) -> Result<Metadata> {
    Ok(open_at(parent, std::ffi::OsStr::new(name), O_PATH, 0)?.metadata()?)
}
pub(super) fn create(parent: &File, name: &str, directory: bool) -> Result<Metadata> {
    let c = c_name(std::ffi::OsStr::new(name))?;
    if directory {
        cvt(unsafe { libc::mkdirat(parent.as_raw_fd(), c.as_ptr(), 0o700) })?;
    } else {
        drop(open_at(
            parent,
            std::ffi::OsStr::new(name),
            O_WRONLY | libc::O_CREAT | libc::O_EXCL,
            0o600,
        )?);
    }
    child_meta(parent, name)
}
pub(super) fn unlink(parent: &File, name: &str, directory: bool) -> Result<()> {
    let c = c_name(std::ffi::OsStr::new(name))?;
    cvt(unsafe {
        libc::unlinkat(
            parent.as_raw_fd(),
            c.as_ptr(),
            if directory { libc::AT_REMOVEDIR } else { 0 },
        )
    })?;
    Ok(())
}
pub(super) fn rename(parent: &File, old: &str, target: &File, name: &str) -> Result<()> {
    let a = c_name(std::ffi::OsStr::new(old))?;
    let b = c_name(std::ffi::OsStr::new(name))?;
    cvt(unsafe {
        libc::renameat2(
            parent.as_raw_fd(),
            a.as_ptr(),
            target.as_raw_fd(),
            b.as_ptr(),
            libc::RENAME_NOREPLACE,
        )
    })?;
    Ok(())
}
pub(super) fn check_tree(file: &File, volume: bool, device: u64, depth: u32) -> Result<()> {
    require(depth < 128)?;
    for name in names(file)? {
        let name = name?;
        let child = open_at(
            file,
            std::ffi::OsStr::new(confined_name(&name, volume)?),
            O_PATH,
            0,
        )?;
        let info = child.metadata()?;
        require(mount(&child)? == device)?;
        if info.is_dir() {
            check_tree(
                &reopen(&child, O_RDONLY | O_DIRECTORY)?,
                volume,
                device,
                depth + 1,
            )?;
        } else {
            require(info.is_file() && info.nlink() == 1)?;
        }
    }
    Ok(())
}
