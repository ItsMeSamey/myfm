//! Local symbolic links: create a new name, never replace or remove a source.
use crate::undo;
use std::{
    ffi::CString,
    fs::{self, OpenOptions},
    io,
    os::{fd::AsRawFd, unix::{ffi::OsStrExt, fs::{MetadataExt, OpenOptionsExt}}},
    path::{Path, PathBuf},
};

fn same_file(a: &fs::Metadata, b: &fs::Metadata) -> bool {
    a.dev() == b.dev() && a.ino() == b.ino()
}

pub(super) fn create(src: &Path, dest: &Path, expected_dir: (u64,u64,u32), expected_source: &str, attempted: &mut Option<PathBuf>)
    -> Result<(PathBuf, String), String>
{
    if !src.is_absolute() || !dest.is_absolute() {
        return Err("Link requires absolute local paths".into());
    }
    let name = src.file_name().ok_or("Invalid link source")?;
    let target = dest.join(name);
    // lstat intentionally admits an existing dangling link, and the resulting
    // symlink names the selected path rather than its dereferenced referent.
    let source = fs::symlink_metadata(src).map_err(|e| e.to_string())?;
    if !(source.is_file() || source.is_dir() || source.file_type().is_symlink()) {
        return Err("Unsupported link source".into());
    }
    if undo::identity(src)? != expected_source {
        return Err("Link source changed".into());
    }
    // Hold the target directory descriptor throughout the single atomic
    // symlinkat. The final component must be a real directory, not an alias.
    let directory = OpenOptions::new().read(true)
        .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(dest).map_err(|e| e.to_string())?;
    let directory_identity = directory.metadata().map_err(|e| e.to_string())?;
    if (directory_identity.dev(),directory_identity.ino(),directory_identity.mode()) != expected_dir {
        return Err("Link destination changed".into());
    }
    let current_directory = || fs::symlink_metadata(dest)
        .is_ok_and(|m| m.is_dir() && m.mode()==expected_dir.2 && same_file(&directory_identity, &m));
    if !current_directory() || undo::identity(src)? != expected_source {
        return Err("Link source or destination changed".into());
    }
    let c_source = CString::new(src.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let c_name = CString::new(name.as_bytes()).map_err(|e| e.to_string())?;
    // symlinkat fails if *any* object already owns the name, including a
    // dangling symlink. Never unlink/replace and never fall back to a copy.
    if unsafe { libc::symlinkat(c_source.as_ptr(), directory.as_raw_fd(), c_name.as_ptr()) } != 0 {
        return Err(io::Error::last_os_error().to_string());
    }
    *attempted = Some(target.clone());

    // Qualify the created link through the same held directory and confirm
    // that the public name still denotes that exact object before any undo
    // receipt. If an external writer changed names, leave them alone and
    // return an uncertain error (caller invalidates the touched destination).
    let anchored = PathBuf::from(format!("/proc/self/fd/{}", directory.as_raw_fd())).join(name);
    let metadata = fs::symlink_metadata(&anchored).map_err(|e| e.to_string())?;
    if !metadata.file_type().is_symlink() || fs::read_link(&anchored).ok().as_deref() != Some(src) {
        return Err("Created link changed before verification".into());
    }
    let identity = undo::identity(&anchored)?;
    if !current_directory() || undo::identity(&target)? != identity ||
        fs::read_link(&target).ok().as_deref() != Some(src) ||
        undo::identity(&anchored)? != identity || !current_directory()
    {
        return Err("Created link changed before verification".into());
    }
    Ok((target, identity))
}

#[cfg(test)]
mod tests {
    use super::*;
    struct Fixture(PathBuf);
    impl Fixture {
        fn new() -> Self {
            let parent=std::env::current_dir().unwrap().join(".tmp");
            fs::create_dir_all(&parent).unwrap();
            let now=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let p=parent.join(format!("local-link-{}-{now}",std::process::id()));
            fs::create_dir(&p).unwrap();
            Self(p)
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}
    }
    fn expected_dir(p:&Path)->(u64,u64,u32){
        let m=fs::metadata(p).unwrap();(m.dev(),m.ino(),m.mode())
    }
    fn make(src:&Path,dest:&Path,attempted:&mut Option<PathBuf>)->Result<(PathBuf,String),String>{
        let dir=expected_dir(dest);
        create(src,dest,dir,&undo::identity(src).unwrap_or_default(),attempted)
    }
    #[test]
    fn creates_links_to_selected_paths_without_copy_or_source_mutation() {
        let f=Fixture::new();let from=f.0.join("from");let dest=f.0.join("dest");
        fs::create_dir(&from).unwrap();fs::create_dir(&dest).unwrap();
        let file=from.join("file");let dir=from.join("dir");let link=from.join("link");
        fs::write(&file,b"exact").unwrap();fs::create_dir(&dir).unwrap();
        std::os::unix::fs::symlink("missing",&link).unwrap();
        for source in [&file,&dir,&link] {
            let before=undo::identity(source).unwrap();let mut attempted=None;
            let (created,receipt)=make(source,&dest,&mut attempted).unwrap();
            assert_eq!(attempted,Some(created.clone()));
            assert_eq!(fs::read_link(&created).unwrap().as_path(),source.as_path());
            assert_eq!(undo::identity(&created).unwrap(),receipt);
            assert_eq!(undo::identity(source).unwrap(),before);
        }
        assert_eq!(fs::read(file).unwrap(),b"exact");
        assert!(dir.is_dir());assert_eq!(fs::read_link(link).unwrap(),Path::new("missing"));
    }
    #[test]
    fn conflicts_invalid_sources_and_destination_aliases_do_not_mutate() {
        let f=Fixture::new();let dest=f.0.join("dest");fs::create_dir(&dest).unwrap();
        let source=f.0.join("file");fs::write(&source,b"original").unwrap();
        let target=dest.join("file");std::os::unix::fs::symlink("missing",&target).unwrap();
        let prior=undo::identity(&target).unwrap();let mut attempted=None;
        assert!(make(&source,&dest,&mut attempted).is_err());
        assert!(attempted.is_none());assert_eq!(undo::identity(&target).unwrap(),prior);
        assert!(make(&source,&f.0,&mut attempted).is_err());
        assert!(make(Path::new("relative"),&dest,&mut attempted).is_err());
        assert!(make(&f.0.join("missing"),&dest,&mut attempted).is_err());
        let alias=f.0.join("alias");std::os::unix::fs::symlink(&dest,&alias).unwrap();
        assert!(make(&source,&alias,&mut attempted).is_err());
        let dir_receipt=expected_dir(&dest);let source_receipt=undo::identity(&source).unwrap();
        fs::rename(&dest,f.0.join("old-dest")).unwrap();fs::create_dir(&dest).unwrap();
        assert!(create(&source,&dest,dir_receipt,&source_receipt,&mut attempted).is_err());
        assert!(create(&source,&dest,expected_dir(&dest),"stale",&mut attempted).is_err());
        assert!(attempted.is_none());assert_eq!(fs::read_dir(&dest).unwrap().count(),0);
        assert_eq!(fs::read(source).unwrap(),b"original");
    }
}
