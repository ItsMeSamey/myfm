//! Explicit permanent delete from normal file operations. Never descend a
//! mounted filesystem accidentally; symlinks are removed without following.
use std::{
    ffi::OsStr,
    fs,
    os::unix::{ffi::OsStrExt, fs::MetadataExt},
    path::{Path, PathBuf},
    time::{Duration,Instant},
};
pub(crate) fn mount_path(field: &[u8]) -> PathBuf {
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
fn verify_current(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    exact: bool,
) -> Result<(), String> {
    let current = open_child(parent, name)?
        .metadata()
        .map_err(|e| e.to_string())?;
    if !same_inode(expected, &current)
        || (exact
            && (expected.ctime(), expected.ctime_nsec(), expected.size())
                != (current.ctime(), current.ctime_nsec(), current.size()))
    {
        return Err("Selected object changed during deletion".into());
    }
    Ok(())
}
// Controlled copy-stage cleanup has a finite deadline. Delayed archive
// exports additionally cap descendants at the original export quota.
// Ordinary explicit deletion retains its existing unbounded policy. A
// syscall itself can block; check deadlines between checked operations,
// never claim the recursive walk is atomic.
enum CleanupLimit {
    CopyStage,
    Archive { remaining: usize },
}
struct CleanupBudget {
    limit: CleanupLimit,
    deadline: Instant,
}
impl CleanupBudget {
    fn check(&self) -> Result<(), String> {
        if Instant::now() >= self.deadline {
            return Err(match &self.limit {
                CleanupLimit::CopyStage => "Private copy-stage cleanup deadline reached",
                CleanupLimit::Archive { .. } => "Archive export cleanup deadline exceeded; residual preserved",
            }.into());
        }
        Ok(())
    }
    fn visit(&mut self, depth: usize) -> Result<(), String> {
        self.check()?;
        // The private archive root itself is not an exported node.
        if depth > 0 {
            if let CleanupLimit::Archive { remaining } = &mut self.limit {
                *remaining = remaining.checked_sub(1)
                    .ok_or("Archive export cleanup entry quota exceeded; residual preserved")?;
            }
        }
        Ok(())
    }
}
fn check_budget(budget:Option<&CleanupBudget>)->Result<(),String>{
    if let Some(budget)=budget{budget.check()?;}
    Ok(())
}
// Return the kernel unlink result separately from identity/admission
// failures. Only a genuine ENOTEMPTY/EEXIST may enter recursive traversal.
fn unlink_current(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    exact: bool,
    budget:Option<&CleanupBudget>,
) -> Result<std::io::Result<()>, String> {
    use std::os::fd::AsRawFd;
    check_budget(budget)?;
    verify_current(parent, name, expected, exact)?;
    check_budget(budget)?;
    let name = std::ffi::CString::new(name.as_bytes()).map_err(|e| e.to_string())?;
    let flags = if expected.is_dir() { libc::AT_REMOVEDIR } else { 0 };
    Ok(if unsafe { libc::unlinkat(parent.as_raw_fd(), name.as_ptr(), flags) } == 0 {
        Ok(())
    } else {
        Err(std::io::Error::last_os_error())
    })
}
// Count only observed payload entries and successful unlink/rmdir results.
// No recursive preflight, estimated total, per-file GUI update, or change to
// the existing safe task boundary (a Trash pair must finish transactionally).
pub(crate) struct DeleteProgress<'a> {
    control:&'a crate::task_control::Control,
    pub(crate) discovered:u64, pub(crate) deleted:u64, pub(crate) failed:u64,
    last:Option<Instant>, sent:(u64,u64,u64), display:PathBuf,
}
impl<'a> DeleteProgress<'a> {
    pub(crate) fn new(control:&'a crate::task_control::Control)->Self {Self{control,discovered:0,deleted:0,failed:0,last:None,sent:(u64::MAX,u64::MAX,u64::MAX),display:PathBuf::new()}}
    fn emit(&mut self,force:bool){let counts=(self.discovered,self.deleted,self.failed);if counts==self.sent{return;}let now=Instant::now();if !force&&self.last.is_some_and(|t|now.duration_since(t)<Duration::from_millis(100)){return;}
        self.sent=counts;self.last=Some(now);self.control.send_line(format_args!("delete-progress {} {} {}",counts.0,counts.1,counts.2));}
    pub(crate) fn flush(&mut self){self.emit(true);}
    fn discover(&mut self){self.discovered=self.discovered.saturating_add(1);self.emit(false);}
    fn removed(&mut self){self.deleted=self.deleted.saturating_add(1);self.emit(false);}
    fn failure(&mut self,error:String)->String {self.failed=self.failed.saturating_add(1);self.emit(false);format!("{:?}: {error}",self.display)}
    pub(crate) fn failed_request(&mut self,path:&Path,error:String,newly_observed:bool)->String {self.display.clear();self.display.push(path);if newly_observed{self.discover();}self.failure(error)}
}
fn remove_child(
    parent:&fs::File,name:&OsStr,expected:&fs::Metadata,depth:usize,budget:Option<&mut CleanupBudget>,mut progress:Option<&mut DeleteProgress<'_>>,
)->Result<(),String>{
    let before=progress.as_deref().map_or(0,|p|p.failed);
    if let Some(p)=progress.as_deref_mut(){if depth>0{p.display.push(name);p.discover();}}
    let result=remove_child_inner(parent,name,expected,depth,budget,progress.as_deref_mut());
    match progress {
        Some(p)=>{let result=match result {Ok(())=>{p.removed();Ok(())},Err(e) if p.failed==before=>Err(p.failure(e)),Err(e)=>Err(e)};if depth>0{p.display.pop();}result},
        None=>result,
    }
}
fn remove_child_inner(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    depth: usize,
    mut budget:Option<&mut CleanupBudget>,
    mut progress:Option<&mut DeleteProgress<'_>>,
) -> Result<(), String> {
    if let Some(budget)=budget.as_deref_mut(){budget.visit(depth)?;}
    if depth > 512 {
        return Err("Folder nesting exceeds safe traversal depth".into());
    }
    let child = open_child(parent, name)?;
    let meta = child.metadata().map_err(|e| format!("Inspect deletion candidate metadata: {e}"))?;
    if !same_inode(&meta, expected)
        || (meta.ctime(), meta.ctime_nsec(), meta.size())
            != (expected.ctime(), expected.ctime_nsec(), expected.size())
    {
        return Err("Selected object changed before deletion".into());
    }
    if meta.is_dir() {
        // Removing an empty directory is governed by its parent's unlink
        // permissions, not by permission to enumerate or enter the target.
        // Try the atomic rmdir after exact no-follow identity checks. A
        // genuine non-empty result is the only reason to walk contents.
        match unlink_current(parent, name, &meta, true,budget.as_deref())? {
            Ok(()) => return Ok(()),
            Err(e) if matches!(e.raw_os_error(), Some(libc::ENOTEMPTY | libc::EEXIST)) => {}
            Err(e) => return Err(format!("Remove directory: {e}")),
        }
        // The failed rmdir may have raced a rename of the original. Do
        // not start walking its pinned descriptor if its selected parent
        // name now resolves to a different object. The final unlink also
        // verifies identity; no pathname test makes arbitrary races atomic.
        check_budget(budget.as_deref())?;
        verify_current(parent, name, &meta, false)?;
        check_budget(budget.as_deref())?;
        // This traversal uses opened parent descriptors. Each next child is
        // independently checked by the kernel for mount crossings, including
        // same-device bind mounts, even if mounts change after preflight.
        for entry in fs::read_dir(held_path(&child))
            .map_err(|e| format!("Cannot enumerate non-empty folder: {e}"))?
        {
            check_budget(budget.as_deref())?;
            let entry = entry.map_err(|e| format!("Read directory entry: {e}"))?;
            let name=entry.file_name();
            let current=match entry.metadata(){Ok(m)=>m,Err(e)=>{
                let error=format!("Inspect directory entry metadata: {e}");
                if let Some(p)=progress.as_deref_mut(){p.display.push(&name);p.discover();let error=p.failure(error);p.display.pop();return Err(error);}
                return Err(error);
            }};
            remove_child(&child, &name, &current, depth + 1,budget.as_deref_mut(),progress.as_deref_mut())?;
        }
    }
    // Recursive traversal may change a directory's ctime/size, but its
    // original inode and type must still match the selected name.
    unlink_current(parent, name, &meta, false,budget.as_deref())?.map_err(|e| format!("Unlink selected entry: {e}"))
}
// A bounded accepted archive export can hold its selected directory and
// parent open across a delayed retirement. The checked traversal still
// refuses mounts and revalidates every selected child; no path reopen
// substitutes a new owner for the actual selected root.
pub(crate) fn remove_pinned_private_directory(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    deadline:Instant,
) -> Result<(), String> {
    // Count exported descendants, not the private container: same quota
    // as DragLeases::nodeQuota and the grouped native archive export.
    remove_pinned_private_directory_with_limit(parent,name,expected,deadline,10_000)
}
fn remove_pinned_private_directory_with_limit(
    parent: &fs::File,
    name: &OsStr,
    expected: &fs::Metadata,
    deadline:Instant,
    remaining:usize,
) -> Result<(), String> {
    if !expected.is_dir() || expected.uid() != unsafe { libc::geteuid() }
        || expected.mode() & 0o7777 != 0o700
    {
        return Err("Not an owned private export directory".into());
    }
    let mut budget=CleanupBudget{limit:CleanupLimit::Archive{remaining},deadline};
    remove_child(parent, name, expected, 0,Some(&mut budget),None)
}
pub fn remove(path: &Path) -> Result<(), String> {
    if !path.is_absolute() || path.file_name().is_none() {
        return Err("Refusing to permanently delete an invalid path or filesystem root".into());
    }
    remove_checked(path, None)
}
pub fn remove_checked(path: &Path, expected: Option<&str>) -> Result<(), String> {
    remove_checked_impl(path, expected, None,None)
}
pub(crate) fn remove_checked_until(path: &Path, expected: Option<&str>,
                                  deadline: Instant) -> Result<(), String> {
    remove_checked_impl(path, expected, Some(CleanupBudget{limit:CleanupLimit::CopyStage,deadline}),None)
}
pub(crate) fn remove_checked_progress(path:&Path,expected:Option<&str>,display:&Path,progress:&mut DeleteProgress<'_>)->Result<(),String>{
    progress.display.clear();progress.display.push(display);let before=progress.failed;
    let result=remove_checked_impl(path,expected,None,Some(progress));
    match result {Err(e) if progress.failed==before=>Err(progress.failure(e)),other=>other}
}
fn remove_checked_impl(path: &Path, expected: Option<&str>,
                       mut budget: Option<CleanupBudget>,mut progress:Option<&mut DeleteProgress<'_>>) -> Result<(), String> {
    check_budget(budget.as_ref())?;
    if !path.is_absolute() || path.file_name().is_none() {
        return Err("Refusing invalid delete path".into());
    }
    let meta = fs::symlink_metadata(path).map_err(|e| format!("Inspect selected deletion path: {e}"))?;
    if let Some(p)=progress.as_deref_mut(){p.discover();}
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
        budget.as_mut(),
        progress,
    )
    .map_err(|e| with_hint(path, e))
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn private_cleanup_expired_deadline_preserves_tree() {
        let root=std::env::current_dir().unwrap().join(".tmp")
            .join(format!("delete-cleanup-deadline-{}", std::process::id()));
        fs::create_dir_all(&root).unwrap();
        fs::write(root.join("retained"), b"exact").unwrap();
        let identity=crate::undo::identity(&root).unwrap();
        assert!(remove_checked_until(&root, Some(&identity), std::time::Instant::now())
            .is_err_and(|error| error.contains("cleanup deadline")));
        assert_eq!(fs::read(root.join("retained")).unwrap(), b"exact");
        remove_checked_until(&root, Some(&identity),
            std::time::Instant::now()+std::time::Duration::from_secs(5)).unwrap();
        assert!(!root.exists());
    }
    #[test]
    fn copy_stage_cleanup_budget_has_no_archive_entry_quota() {
        let mut budget=CleanupBudget {
            limit:CleanupLimit::CopyStage,
            deadline:Instant::now()+std::time::Duration::from_secs(5),
        };
        // Controlled local directory copies may validly exceed the separate
        // archive-export admission quota. This probes policy without I/O.
        for _ in 0..=10_000 { budget.visit(1).unwrap(); }
        budget.deadline=Instant::now();
        assert!(budget.visit(1).unwrap_err().contains("Private copy-stage cleanup deadline reached"));
    }
    #[test]
    fn archive_private_cleanup_enforces_descendant_quota_and_deadline(){
        use std::os::unix::fs::{DirBuilderExt,OpenOptionsExt};
        use std::time::Duration;
        let base=std::env::current_dir().unwrap().join(".tmp")
            .join(format!("archive-retire-budget-{}",std::process::id()));
        std::fs::create_dir_all(&base).unwrap();
        let parent=fs::OpenOptions::new().read(true)
            .custom_flags(libc::O_PATH|libc::O_DIRECTORY|libc::O_CLOEXEC).open(&base).unwrap();
        let target=base.join("myfm-drag-Budget");
        fs::DirBuilder::new().mode(0o700).create(&target).unwrap();
        fs::create_dir(target.join("nested")).unwrap();
        fs::write(target.join("nested/one"),b"one").unwrap();
        fs::write(target.join("two"),b"two").unwrap();
        fs::write(base.join("outside"),b"unrelated").unwrap();
        let meta=fs::symlink_metadata(&target).unwrap();
        let name=target.file_name().unwrap();
        let expired=remove_pinned_private_directory_with_limit(&parent,name,&meta,Instant::now(),3);
        assert!(expired.unwrap_err().contains("deadline exceeded"));
        assert!(target.join("nested/one").is_file()&&target.join("two").is_file());
        let limited=remove_pinned_private_directory_with_limit(&parent,name,&meta,Instant::now()+Duration::from_secs(5),1);
        assert!(limited.unwrap_err().contains("entry quota exceeded"));
        assert!(target.is_dir());
        assert!(target.join("nested/one").exists()||target.join("two").exists());
        assert_eq!(fs::read(base.join("outside")).unwrap(),b"unrelated");
        // Rebuild a separate exact tree; the private root does not count,
        // so three descendants exactly exhaust the budget and retire.
        let valid=base.join("myfm-drag-Exact3");
        fs::DirBuilder::new().mode(0o700).create(&valid).unwrap();
        fs::create_dir(valid.join("nested")).unwrap();
        fs::write(valid.join("nested/one"),b"one").unwrap();
        fs::write(valid.join("two"),b"two").unwrap();
        remove_pinned_private_directory_with_limit(&parent,valid.file_name().unwrap(),
            &fs::symlink_metadata(&valid).unwrap(),Instant::now()+Duration::from_secs(5),3).unwrap();
        assert!(!valid.exists()&&target.exists());
        std::fs::remove_dir_all(base).unwrap();
    }
    #[test]
    fn independently_disappeared_after_actual_discovery_is_not_our_deletion() {
        use std::os::unix::fs::OpenOptionsExt;
        let root=std::env::current_dir().unwrap().join(".tmp").join(format!("delete-disappeared-{}",std::process::id()));
        fs::create_dir_all(&root).unwrap();let path=root.join("gone");fs::write(&path,b"owned fixture").unwrap();
        let parent=fs::OpenOptions::new().read(true).custom_flags(libc::O_PATH|libc::O_DIRECTORY|libc::O_CLOEXEC).open(&root).unwrap();
        let actual=fs::symlink_metadata(&path).unwrap(); // genuine observation
        let control=crate::task_control::Control::start();let mut progress=DeleteProgress::new(&control);progress.display=path.clone();progress.discover();
        fs::remove_file(&path).unwrap(); // independent actor, not the worker
        let error=remove_child(&parent,path.file_name().unwrap(),&actual,0,None,Some(&mut progress)).unwrap_err();
        assert!(error.contains("os error 2")&&error.contains("gone"),"{error}");assert_eq!((progress.discovered,progress.deleted,progress.failed),(1,0,1));
        fs::remove_dir(&root).unwrap();
    }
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
    fn ordinary_rmdir_does_not_require_enumerating_empty_directory() {
        use std::os::unix::fs::PermissionsExt;
        let root = std::env::current_dir()
            .unwrap()
            .join(".tmp")
            .join(format!("delete-empty-inaccessible-{}", std::process::id()));
        fs::create_dir_all(&root).unwrap();
        let inaccessible = root.join("empty");
        fs::create_dir(&inaccessible).unwrap();
        fs::set_permissions(&inaccessible, fs::Permissions::from_mode(0)).unwrap();
        let identity = crate::undo::identity(&inaccessible).unwrap();
        // Ordinary user-owned empty directories can be unlinked from a
        // writable parent even if read_dir(target) returns EACCES.
        if unsafe { libc::geteuid() } != 0 {
            assert!(fs::read_dir(&inaccessible).is_err());
        }
        remove_checked(&inaccessible, Some(&identity)).unwrap();
        assert!(!inaccessible.exists());

        let nonempty = root.join("nonempty");
        fs::create_dir(&nonempty).unwrap();
        fs::write(nonempty.join("retained"), b"exact content").unwrap();
        fs::set_permissions(&nonempty, fs::Permissions::from_mode(0)).unwrap();
        if unsafe { libc::geteuid() } != 0 {
            // Do not expand privileges or treat a failed enumeration as
            // empty. The non-empty inaccessible tree must remain intact.
            assert!(remove(&nonempty).is_err());
        }
        fs::set_permissions(&nonempty, fs::Permissions::from_mode(0o700)).unwrap();
        assert_eq!(fs::read(nonempty.join("retained")).unwrap(), b"exact content");

        let nested = root.join("nested");
        fs::create_dir(&nested).unwrap();
        fs::create_dir(nested.join("unreadable-empty")).unwrap();
        fs::set_permissions(nested.join("unreadable-empty"), fs::Permissions::from_mode(0)).unwrap();
        remove(&nested).unwrap();
        assert!(!nested.exists());

        let stale = root.join("stale");
        fs::create_dir(&stale).unwrap();
        let old = crate::undo::identity(&stale).unwrap();
        use std::os::unix::fs::OpenOptionsExt;
        let parent = fs::OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC)
            .open(&root)
            .unwrap();
        let held = open_child(&parent, OsStr::new("stale")).unwrap();
        let before = held.metadata().unwrap();
        fs::rename(&stale, root.join("held-old")).unwrap();
        fs::create_dir(&stale).unwrap();
        // A deterministic name swap exercises the same predicate used
        // after a failed rmdir, without an unsafe timing-dependent race.
        assert!(verify_current(&parent, OsStr::new("stale"), &before, false).is_err());
        assert!(same_inode(&before, &held.metadata().unwrap()));
        drop(held);
        drop(parent);
        assert!(remove_checked(&stale, Some(&old)).is_err());
        assert!(stale.is_dir());
        let link = root.join("link");
        std::os::unix::fs::symlink(&nonempty, &link).unwrap();
        remove(&link).unwrap();
        assert!(!link.exists());
        assert_eq!(fs::read(nonempty.join("retained")).unwrap(), b"exact content");
        remove(&root).unwrap();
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
