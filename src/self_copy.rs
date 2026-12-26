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
    pinned_tree: Option<File>,
    // Successful legacy duplicate payload identity remains pinned until
    // publication or checked cleanup, including symlinks and small files.
    pinned_duplicate: Option<File>,
    cleanup_control: Option<&'a super::task_control::Control>,
    retired: bool,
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
            pinned_tree: None,
            pinned_duplicate: None,
            cleanup_control: None,
            retired: false,
        })
    }
    fn payload(&self) -> PathBuf {
        fd_path(&self.dir).join("payload")
    }
}
impl Stage<'_> {
    fn verify_tree(&self, meta: &fs::Metadata) -> Result<(), String> {
        if let Some(tree) = self.pinned_tree.as_ref().or(self.pinned_duplicate.as_ref()) {
            if !same_inode(meta, &tree.metadata().map_err(|e| e.to_string())?) {
                return Err("Private copy tree replaced; refusing to touch replacement".into());
            }
        }
        Ok(())
    }
    fn checked_name(&self) -> Result<PathBuf, String> {
        let named = fd_path(self.parent).join(&self.name);
        let current = fs::symlink_metadata(&named).map_err(|e| e.to_string())?;
        let original = self.dir.metadata().map_err(|e| e.to_string())?;
        if !current.is_dir() || !same_inode(&current, &original) {
            return Err("Private copy stage identity changed".into());
        }
        // The initial mkdtemp guarantee is not enough if a later
        // permission/ownership change made the stage accessible to others.
        // Refuse cleanup/publication; never chmod an ambiguous stage.
        if current.uid() != unsafe { libc::geteuid() } || current.mode() & 0o077 != 0 {
            return Err("Copy staging directory is no longer private".into());
        }
        Ok(named)
    }
    fn retire(&mut self) -> Result<(), String> {
        if self.retired { return Ok(()); }
        if self.owns_payload {
            if let Some(control) = self.cleanup_control {
                control.send_line(format_args!("task-phase retiring-copy"));
            }
        }
        let result = self.retire_inner();
        if result.is_err() {
            // Every staged cleanup has one checked attempt. Never repeat it
            // from Drop after a refusal or partially retired directory.
            self.preserve();
            return result.map_err(|error| format!("Private copy-stage cleanup incomplete; possible residue at the original destination: {error}"));
        }
        result
    }
    fn retire_inner(&mut self) -> Result<(), String> {
        // Every staged copy requires its exact named private root before
        // touching payload. A noncontrolled duplicate may have lost its
        // name or privacy too. Never search for displaced stages.
        self.checked_name()?;
        // Only remove an attempted payload from our pinned private directory.
        // The identity/mount-checked remover does not follow copied symlinks.
        let payload = self.payload();
        if self.owns_payload {
            match fs::symlink_metadata(&payload) {
                Ok(meta) => {
                    self.verify_tree(&meta)?;
                    let expected = format!(
                        "{}:{}:{}:{}:{}:{}", meta.dev(), meta.ino(), meta.ctime(),
                        meta.ctime_nsec(), meta.size(), meta.mode());
                    if self.pinned_tree.is_some() {
                        super::delete::remove_checked_until(&payload, Some(&expected),
                            std::time::Instant::now() + Duration::from_secs(30))?;
                    } else {
                        super::delete::remove_checked(&payload, Some(&expected))?;
                    }
                }
                Err(e) if e.kind() == io::ErrorKind::NotFound => {
                    if self.pinned_tree.is_some() || self.pinned_duplicate.is_some() {
                        return Err("Private copy payload moved or missing; cleanup unverified".into());
                    }
                }
                Err(e) => return Err(e.to_string()),
            }
            self.owns_payload = false;
        }
        let named = self.checked_name()?;
        fs::remove_dir(&named).map_err(|e| e.to_string())?;
        self.retired = true;
        Ok(())
    }

    // Without proof the child has stopped writing, preserve the private
    // directory and report failure rather than unlinking active data.
    fn preserve(&mut self) { self.retired = true; }
}
impl Drop for Stage<'_> {
    fn drop(&mut self) {
        if let Err(e) = self.retire() {
            let _=std::io::Write::write_fmt(&mut std::io::stderr().lock(),format_args!("Unable to remove private copy stage: {e}\n"));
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
    progress: impl FnMut(&Path),
    io_control:Option<&super::task_control::Control>,
) -> Result<Option<PathBuf>, String> {
    // This stage's direct child must be the copy itself, not a PATH
    // launcher with unowned descendants. The test seam is private.
    duplicate_with(src,dst,interval,attempted,progress,io_control,Command::new("/usr/bin/cp"))
}
fn duplicate_with(
    src: &Path,
    dst: &Path,
    interval: Option<Duration>,
    attempted: &mut Option<PathBuf>,
    mut progress: impl FnMut(&Path),
    io_control:Option<&super::task_control::Control>,
    mut cmd:Command,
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

    // Same-directory tree duplicates can pre-pin an empty payload just
    // like controlled copies. If that entry is moved/replaced while cp
    // runs, neither publication nor cleanup may touch the replacement.
    if initial.is_dir() {
        fs::create_dir(&payload).map_err(|e| e.to_string())?;
        stage.pinned_tree=Some(dir(&payload,true).map_err(|e|e.to_string())?);
        stage.owns_payload=true;
    }
    cmd.args([
        "-a",
        "--reflink=auto",
        "--update=none-fail",
        "--no-target-directory",
        "--",
    ])
    .arg(&source);
    let output=stage.pinned_tree.as_ref().unwrap_or(&stage.dir);
    cmd.arg(if initial.is_dir(){fd_path(output).join(".")}else{payload.clone()});
    // Preserve only these exact descriptors in the direct cp; close the
    // fork/prctl owner-death race, as in the controlled path.
    let fds = [target_parent.as_raw_fd(), output.as_raw_fd()];
    let owner=std::process::id() as libc::pid_t;
    unsafe {
        cmd.pre_exec(move || {
            if libc::prctl(libc::PR_SET_PDEATHSIG,libc::SIGKILL)!=0 {
                return Err(io::Error::last_os_error());
            }
            if libc::getppid()!=owner {
                return Err(io::Error::from_raw_os_error(libc::ECANCELED));
            }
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
    let status={
        let child=cmd.spawn().map_err(|e|e.to_string())?;
        let mut owned=StagedChild{child,stage:&mut stage,settled:false};
        match super::wait_transfer(&mut owned.child,&payload,interval,&mut progress,io_control) {
            Ok(status)=>{owned.settled=true;status}
            Err(error)=>{
                if let Err(cleanup)=owned.settle() {
                    return Err(format!("Copy wait failed: {error}; unable to reap copy child: {cleanup}; private stage retained"));
                }
                return Err(format!("Copy wait failed: {error}"));
            }
        }
    };
    if !status.success() || fs::symlink_metadata(&payload).is_err() {
        return Err("Copy failed; original not overwritten".into());
    }
    if let Err(error) = stage.checked_name() {
        stage.preserve();
        return Err(format!("{error}; refusing to publish; private stage retained"));
    }
    let copied = super::delete::open_child(&stage.dir, OsStr::new("payload"))?;
    let copied_identity = copied.metadata().map_err(|e| e.to_string())?;
    stage.verify_tree(&copied_identity)?;
    if stage.pinned_tree.is_none() { stage.pinned_duplicate=Some(copied); }
    // The costly data copy is already complete. Never recopy on a name
    // collision and never fall back to ordinary rename (which could replace
    // an independent file or merge into an existing directory).
    for n in names.first..=MAX_COPIES {
        let candidate = names.candidate(n)?;
        let target = CString::new(candidate.as_bytes()).map_err(|e| e.to_string())?;
        // Revalidate on every no-clobber candidate, not merely once before
        // a potentially long collision sequence. Never publish a payload
        // from a displaced/nonprivate stage or a changed source/parent.
        if let Err(error) = stage.checked_name() {
            stage.preserve();
            return Err(format!("{error}; refusing to publish; private stage retained"));
        }
        if !fs::symlink_metadata(&payload).is_ok_and(|m| stamp(&m) == stamp(&copied_identity)) {
            // Do not let Drop remove an ambiguous or modified payload.
            stage.preserve();
            return Err("Private copy payload changed; refusing to publish; private stage retained".into());
        }
        if stamp(&fs::symlink_metadata(&source).map_err(|e| e.to_string())?) != stamp(&initial)
            || !fs::metadata(parent(src)).is_ok_and(|m| same_inode(&m, &parent_identity))
            || !fs::metadata(parent_path).is_ok_and(|m| same_inode(&m, &parent_identity)) {
            return Err("Source or destination folder changed while copying; refusing to publish".into());
        }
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

// Single directories and sufficiently large regular files take this path.
// The existing kernel-assisted coreutils transfer is retained. An extra
// sibling directory for every small copy would needlessly mutate metadata.
const CONTROLLED_MIN_BYTES: u64 = 16 * 1024 * 1024;
pub(super) enum ControlledCopy {
    NotApplicable,
    Published(PathBuf),
    Cancelled,
}

enum ChildResult {
    Completed(std::process::ExitStatus),
    Cancelled,
}

fn end_child(child: &mut std::process::Child) -> io::Result<()> {
    if child.try_wait()?.is_none() {
        match child.kill() {
            Ok(()) => {}
            Err(e) if e.raw_os_error() == Some(libc::ESRCH) => {}
            Err(e) => return Err(e),
        }
        child.wait()?;
    }
    Ok(())
}

// The guard owns the child and a mutable borrow of its stage. Its Drop
// precedes Stage::Drop even during callback unwinding. Never delete a
// stage whose child cannot be proved reaped.
struct StagedChild<'a,'p> {
    child:std::process::Child,
    stage:&'a mut Stage<'p>,
    settled:bool,
}
impl StagedChild<'_,'_> {
    fn settle(&mut self)->io::Result<()> {
        let result=end_child(&mut self.child);
        if result.is_err() { self.stage.preserve(); }
        self.settled=true;
        result
    }
}
impl Drop for StagedChild<'_,'_> {
    fn drop(&mut self) {
        if !self.settled {
            if let Err(e)=self.settle() {
                let _=std::io::Write::write_fmt(&mut std::io::stderr().lock(),format_args!("Unable to reap private copy child: {e}; stage retained\n"));
            }
        }
    }
}

fn signal_owned(child: &std::process::Child, signal: libc::c_int) -> io::Result<()> {
    // The unreaped direct child owns this PID even if it has just exited.
    // No other wait/reaper runs in this worker; never signal a process group.
    if unsafe { libc::kill(child.id() as libc::pid_t, signal) } == 0 { Ok(()) }
    else {
        let e=io::Error::last_os_error();
        if e.raw_os_error()==Some(libc::ESRCH) { Ok(()) } else { Err(e) }
    }
}

// The caller must reap/retire the owned child before touching its stage on
// every error path. Do not acknowledge Pause until the kernel's stopped
// child receipt, even when a disk syscall delays the stop.
fn wait_staged_child(child: &mut std::process::Child, control: &super::task_control::Control,
                     payload: &Path, interval: Option<Duration>,
                     mut progress: impl FnMut(&Path),
                     mut pause_boundary:impl FnMut(&super::task_control::Control)->bool) -> io::Result<ChildResult> {
    use super::task_control::Command as Intent;
    let mut next_report=std::time::Instant::now();
    let mut previous_io=None;
    loop {
        if let Some(status)=child.try_wait()? { return Ok(ChildResult::Completed(status)); }
        match control.requested() {
            Intent::Cancel => { end_child(child)?; return Ok(ChildResult::Cancelled); }
            Intent::Pause => {
                signal_owned(child,libc::SIGSTOP)?;
                loop {
                    if let Some(status)=child.try_wait()? { return Ok(ChildResult::Completed(status)); }
                    if control.requested()==Intent::Cancel {
                        end_child(child)?;return Ok(ChildResult::Cancelled);
                    }
                    // Consume only stop events; Child remains the sole
                    // owner/reaper of terminal exit status. WNOHANG keeps
                    // the control reader responsive during slow I/O.
                    let mut info:libc::siginfo_t=unsafe { std::mem::zeroed() };
                    let rc=unsafe { libc::waitid(libc::P_PID,child.id(),&mut info,
                                                libc::WSTOPPED|libc::WNOHANG) };
                    if rc<0 {
                        let e=io::Error::last_os_error();
                        if e.kind()==io::ErrorKind::Interrupted { continue; }
                        // Exit can race this stop-only wait. Do not signal a
                        // reaped PID; Child's receipt resolves that race.
                        if let Some(status)=child.try_wait()? { return Ok(ChildResult::Completed(status)); }
                        return Err(e);
                    }
                    if unsafe { info.si_pid() } != 0 {
                        if unsafe { info.si_pid() } != child.id() as libc::pid_t {
                            return Err(io::Error::new(io::ErrorKind::InvalidData,"Unexpected copy child stop receipt"));
                        }
                        if !pause_boundary(control) {
                            end_child(child)?;return Ok(ChildResult::Cancelled);
                        }
                        // Even if Resume superseded Pause before SIGSTOP
                        // took effect, release only this confirmed child.
                        signal_owned(child,libc::SIGCONT)?;
                        break;
                    }
                    std::thread::sleep(Duration::from_millis(20));
                }
            }
            Intent::Run => {}
        }
        if std::time::Instant::now() >= next_report {
            if let Some(interval) = interval {
                progress(payload);
                next_report=std::time::Instant::now()+interval;
            } else {
                // The exact owned child hasn't been reaped. Preserve FM53's
                // honest unknown progress; this is process I/O, not bytes
                // copied. Paused children incur no sampling.
                if let Some(io)=super::owned_copy_io(child).filter(|io|Some(*io)!=previous_io) {
                    if control.send_line(format_args!("task-io {} {}",io.0,io.1)) {
                        previous_io=Some(io);
                    }
                }
                next_report=std::time::Instant::now()+Duration::from_secs(1);
            }
        }
        std::thread::sleep(Duration::from_millis(20));
    }
}

pub(super) fn controlled_copy(
    src:&Path,dst:&Path,interval:Option<Duration>,attempted:&mut Option<PathBuf>,
    control:&super::task_control::Control,progress:impl FnMut(&Path),
)->Result<ControlledCopy,String> {
    // Fixed system coreutils executable: the controlled child is the copy
    // itself, never a shell/launcher with unknown descendants.
    controlled_copy_with(src,dst,interval,attempted,control,progress,Command::new("/usr/bin/cp"),
                            super::task_control::Control::staged_boundary)
}
fn controlled_copy_with(
    src:&Path,dst:&Path,interval:Option<Duration>,attempted:&mut Option<PathBuf>,
    control:&super::task_control::Control,progress:impl FnMut(&Path),mut cmd:Command,
    pause_boundary:impl FnMut(&super::task_control::Control)->bool,
)->Result<ControlledCopy,String> {
    let Ok(selected) = fs::symlink_metadata(src) else {
        return Ok(ControlledCopy::NotApplicable);
    };
    if !selected.is_dir() && !(selected.is_file() && selected.len() >= CONTROLLED_MIN_BYTES) {
        return Ok(ControlledCopy::NotApplicable);
    }
    let name=src.file_name().ok_or("Invalid source")?;
    let target_name=dst.file_name().ok_or("Invalid destination")?;
    let source_path=parent(src);
    let target_path=parent(dst);
    let source_parent=dir(source_path,false).map_err(|e|e.to_string())?;
    let target_parent=dir(target_path,false).map_err(|e|e.to_string())?;
    let source_identity=source_parent.metadata().map_err(|e|e.to_string())?;
    let target_identity=target_parent.metadata().map_err(|e|e.to_string())?;
    let source=fd_path(&source_parent).join(name);
    let initial=fs::symlink_metadata(&source).map_err(|e|e.to_string())?;
    if stamp(&initial) != stamp(&selected) {
        return Err("Source changed before copying".into());
    }
    if initial.is_dir() {
        // Check the pinned destination ancestry before creating anything.
        // Comparing identities also catches symlink aliases to descendants.
        let mut ancestor = target_parent.try_clone().map_err(|e| e.to_string())?;
        loop {
            let here = ancestor.metadata().map_err(|e| e.to_string())?;
            if same_inode(&here, &initial) {
                return Err("Cannot copy into itself".into());
            }
            let up = dir(&fd_path(&ancestor).join(".."), false).map_err(|e| e.to_string())?;
            if same_inode(&here, &up.metadata().map_err(|e| e.to_string())?) {
                break;
            }
            ancestor = up;
        }
    }
    let duplicate=same_inode(&source_identity,&target_identity)&&name==target_name;
    let names=if duplicate {
        let limit=unsafe { libc::fpathconf(target_parent.as_raw_fd(),libc::_PC_NAME_MAX) };
        let max_len=usize::try_from(limit).ok().filter(|&n|n>0).unwrap_or(255);
        let names=CopyName::new(name,initial.is_dir(),max_len);
        names.candidate(names.first)?;
        Some(names)
    } else {
        match fs::symlink_metadata(fd_path(&target_parent).join(target_name)) {
            Err(e) if e.kind()==io::ErrorKind::NotFound => {}
            Ok(_)=>return Err(format!("Destination exists: {}",dst.display())),
            Err(e)=>return Err(e.to_string()),
        }
        None
    };
    // The preexisting task boundary was before selecting the item. Once
    // this scope is announced, only a clean, retired stage may report
    // cancellation. Deliberate Copy commits remain irreversible.
    let _=control.send_line(format_args!("task-scope current-copy"));
    if !control.staged_boundary() {
        control.staged_cancelled();
        return Ok(ControlledCopy::Cancelled);
    }
    *attempted=Some(target_path.to_owned());
    let mut stage=Stage::new(&target_parent)?;
    stage.cleanup_control=Some(control);
    let payload=stage.payload();
    match fs::symlink_metadata(&payload) {
        Err(e) if e.kind()==io::ErrorKind::NotFound => {}
        _=>return Err("Private copy stage payload is not empty".into()),
    }
    // Pin the empty tree before cp can populate it. A single archive
    // invocation preserves links across sibling subdirectories.
    if initial.is_dir() {
        fs::create_dir(&payload).map_err(|e| e.to_string())?;
        stage.pinned_tree = Some(dir(&payload, true).map_err(|e| e.to_string())?);
        stage.owns_payload = true;
    }
    cmd.args(["-a","--reflink=auto","--update=none-fail","--no-target-directory","--"])
       .arg(&source);
    let output = stage.pinned_tree.as_ref().unwrap_or(&stage.dir);
    cmd.arg(if initial.is_dir() { fd_path(output).join(".") } else { payload.clone() });
    let fds=[source_parent.as_raw_fd(),output.as_raw_fd()];
    let owner = std::process::id() as libc::pid_t;
    unsafe { cmd.pre_exec(move || {
        // A killed worker cannot resume or reap a stopped cp. Close the
        // fork-to-prctl race too. Never attempt orphan cleanup by name.
        if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL) != 0 {
            return Err(io::Error::last_os_error());
        }
        if libc::getppid() != owner {
            return Err(io::Error::from_raw_os_error(libc::ECANCELED));
        }
        for fd in fds {
            let flags=libc::fcntl(fd,libc::F_GETFD);
            if flags<0||libc::fcntl(fd,libc::F_SETFD,flags&!libc::FD_CLOEXEC)<0 {
                return Err(io::Error::last_os_error());
            }
        }
        Ok(())
    }); }
    if !control.staged_boundary() {
        stage.retire()?;
        control.staged_cancelled();
        return Ok(ControlledCopy::Cancelled);
    }
    stage.owns_payload=true;
    let result={
        let child=cmd.spawn().map_err(|e|e.to_string())?;
        let mut owned=StagedChild{child,stage:&mut stage,settled:false};
        match wait_staged_child(&mut owned.child,control,&payload,interval,progress,pause_boundary) {
            Ok(value)=>{owned.settled=true;value}
            Err(e)=>{
                if let Err(cleanup)=owned.settle() {
                    return Err(format!("Copy control failed: {e}; unable to reap copy child: {cleanup}; private stage retained"));
                }
                return Err(format!("Copy control failed: {e}"));
            }
        }
    };
    let status=match result {
        ChildResult::Cancelled=>{
            stage.retire()?;
            control.staged_cancelled();
            return Ok(ControlledCopy::Cancelled);
        }
        ChildResult::Completed(status)=>status,
    };
    if !status.success() || fs::symlink_metadata(&payload).is_err() {
        return Err("Copy failed; destination not published".into());
    }
    let copied=super::delete::open_child(&stage.dir,OsStr::new("payload"))?;
    let copied_identity=copied.metadata().map_err(|e|e.to_string())?;
    stage.verify_tree(&copied_identity)?;
    if !initial.is_dir() && (!copied_identity.is_file() || copied_identity.len()!=initial.len()) {
        return Err("Copy stage is not the expected regular file".into());
    }
    // A fast copy may have completed before the stop request. Check the
    // current intent before any publication and on every collision retry.
    // Once renameat2 succeeds, a later Cancel cannot undo the commit.
    let (first,last)=names.as_ref().map_or((1,1),|n|(n.first,MAX_COPIES));
    for n in first..=last {
        let candidate=match &names {Some(names)=>names.candidate(n)?,None=>target_name.to_owned()};
        let target=CString::new(candidate.as_bytes()).map_err(|e|e.to_string())?;
        let publication=loop {
            if !control.staged_boundary() {
                stage.retire()?;
                control.staged_cancelled();
                return Ok(ControlledCopy::Cancelled);
            }
            stage.checked_name()?;
            if stamp(&fs::symlink_metadata(&source).map_err(|e|e.to_string())?)!=stamp(&initial)
                || !fs::metadata(source_path).is_ok_and(|m|same_inode(&m,&source_identity))
                || !fs::metadata(target_path).is_ok_and(|m|same_inode(&m,&target_identity))
                || !fs::symlink_metadata(&payload).is_ok_and(|m|stamp(&m)==stamp(&copied_identity)) {
                return Err("Source or destination changed while copying; refusing to publish".into());
            }
            if let Some(result)=control.staged_commit(||{
                if unsafe { libc::renameat2(stage.dir.as_raw_fd(),c"payload".as_ptr(),
                                            target_parent.as_raw_fd(),target.as_ptr(),libc::RENAME_NOREPLACE) }==0 {
                    Ok(())
                } else { Err(io::Error::last_os_error()) }
            }) { break result; }
        };
        match publication {
            Ok(())=>{
                stage.owns_payload=false;
                let actual=target_path.join(candidate);
                if !fs::metadata(target_path).is_ok_and(|m|same_inode(&m,&target_identity))
                  || !fs::symlink_metadata(&actual).is_ok_and(|m|same_inode(&m,&copied_identity)) {
                    return Err("Copy was published in the original directory but its path changed; refresh before retrying".into());
                }
                // Commit already occurred. Cleanup failure cannot imply that no
                // destination exists; Drop will report the exceptional residue.
                return Ok(ControlledCopy::Published(actual));
            }
            Err(e)=>{
                if !matches!(e.raw_os_error(),Some(libc::EEXIST|libc::ENOTEMPTY)) {
                    return Err(format!("Cannot atomically publish the copy without overwriting: {e}"));
                }
                if names.is_none() { return Err(format!("Destination exists: {}",dst.display())); }
            }
        }
    }
    Err("No unused copy name within the supported numbering range".into())
}

#[cfg(test)]
mod controlled_tests {
    use super::*;
    use super::super::task_control::{Command as Intent,Control};
    use std::{io::{Read,Seek,SeekFrom,Write},thread,time::Instant};

    struct Temp(PathBuf);
    impl Temp {
        fn new()->Self {
            let mut raw=CString::new(std::env::temp_dir().join("myfm-controlled-copy-XXXXXX").as_os_str().as_bytes()).unwrap().into_bytes_with_nul();
            assert!(!unsafe { libc::mkdtemp(raw.as_mut_ptr().cast()) }.is_null());
            Self(PathBuf::from(OsString::from_vec(unsafe { CStr::from_ptr(raw.as_ptr().cast()) }.to_bytes().to_vec())))
        }
    }
    impl Drop for Temp {fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}

    fn wait(mut predicate:impl FnMut()->bool) {
        let until=Instant::now()+Duration::from_secs(8);
        while !predicate() {
            assert!(Instant::now()<until,"controlled fixture timed out");
            thread::sleep(Duration::from_millis(10));
        }
    }
    fn sparse(path:&Path) {
        let mut f=File::create(path).unwrap();
        f.write_all(b"begin").unwrap();
        f.seek(SeekFrom::Start(CONTROLLED_MIN_BYTES-4)).unwrap();
        f.write_all(b"tail").unwrap();
        fs::set_permissions(path,fs::Permissions::from_mode(0o640)).unwrap();
    }
    use std::os::unix::fs::PermissionsExt;
    fn check_copy(source:&Path,target:&Path) {
        let a=fs::metadata(source).unwrap();let b=fs::metadata(target).unwrap();
        assert_eq!(a.len(),b.len());assert_eq!(a.mode(),b.mode());
        assert_eq!((a.mtime(),a.mtime_nsec()),(b.mtime(),b.mtime_nsec()));
        if a.blocks()<2048 {assert!(b.blocks()<2048,"sparse file inflated");}
        let mut left=File::open(source).unwrap();let mut right=File::open(target).unwrap();
        let (mut a,mut b)=([0u8;65536],[0u8;65536]);
        loop {let n=left.read(&mut a).unwrap();right.read_exact(&mut b[..n]).unwrap();
            assert_eq!(&a[..n],&b[..n]);if n==0 { break; }}
    }
    fn no_stages(path:&Path) {
        assert!(!fs::read_dir(path).unwrap().any(|p|p.unwrap().file_name().as_bytes().starts_with(b".myfm-copy-")));
    }

    // Only the test binary can substitute a child. This shell uses builtins
    // while held. For the post-copy gate the real cp has already exited;
    // the controlled child has no descendants when Pause/Cancel is tested.
    struct Held {
        owner:Control,
        worker:Option<thread::JoinHandle<Result<ControlledCopy,String>>>,
        marker:PathBuf,
        gate:PathBuf,
    }
    impl Held {
        fn start(root:&Path,source:&Path,target:&Path,after_copy:bool)->Self {
            Self::start_with(root,source,target,after_copy,|_|{},Control::staged_boundary)
        }
        fn start_with(root:&Path,source:&Path,target:&Path,after_copy:bool,
                      progress:impl FnMut(&Path)+Send+'static,
                      pause_boundary:impl FnMut(&Control)->bool+Send+'static)->Self {
            let (owner,control)=Control::test_pair();
            let marker=root.join("child-ready");let gate=root.join("child-gate");
            let c=CString::new(gate.as_os_str().as_bytes()).unwrap();
            assert_eq!(unsafe { libc::mkfifo(c.as_ptr(),0o600) },0);
            let mut cmd=Command::new("/bin/sh");
            let script=if after_copy {
                r#"marker=$1; gate=$2; shift 2; /usr/bin/cp "$@" || exit; printf '%s\n' "$$" >> "$marker"; read line < "$gate""#
            }else{
                r#"marker=$1; gate=$2; shift 2; printf '%s\n' "$$" >> "$marker"; read line < "$gate"; exec /usr/bin/cp "$@""#
            };
            cmd.args(["-c",script,"fixture"]).arg(&marker).arg(&gate);
            let (source,target)=(source.to_owned(),target.to_owned());
            let worker=thread::spawn(move||controlled_copy_with(&source,&target,Some(Duration::from_millis(50)),
                &mut None,&control,progress,cmd,pause_boundary));
            let held=Self{owner,worker:Some(worker),marker,gate};
            wait(||fs::read_to_string(&held.marker).ok().is_some_and(|s|s.trim().parse::<u32>().is_ok()));
            held
        }
        fn pid(&self)->u32 {fs::read_to_string(&self.marker).unwrap().trim().parse().unwrap()}
        fn pause(&self,epoch:u64){
            assert!(self.owner.test_command(Intent::Pause,epoch));
            wait(||fs::read_to_string(format!("/proc/{}/status",self.pid())).ok()
                .is_some_and(|s|s.lines().any(|line|line.starts_with("State:")&&line.split_whitespace().nth(1)==Some("T"))));
            wait(||self.owner.test_pause_ack(epoch));
        }
        fn release(&self){
            let mut writer=None;
            wait(||{
                writer=OpenOptions::new().write(true).custom_flags(libc::O_NONBLOCK).open(&self.gate).ok();
                writer.is_some()
            });
            writer.unwrap().write_all(b"continue\n").unwrap();
        }
        fn finish(mut self)->Result<ControlledCopy,String> {
            wait(||self.worker.as_ref().unwrap().is_finished());
            let result=self.worker.take().unwrap().join().unwrap();
            assert_eq!(fs::read_to_string(&self.marker).unwrap().lines().count(),1,"copy was restarted");
            result
        }
    }
    impl Drop for Held {
        fn drop(&mut self){
            if let Some(worker)=self.worker.take(){
                self.owner.test_command(Intent::Cancel,u64::MAX);
                let _=worker.join();
            }
        }
    }

    // Private test-only command injection. The real cp exits before the
    // shell holds its FIFO; the held test child has no descendants. A
    // bounded builtin read prevents fixture teardown from hanging.
    struct LegacyHeld {
        marker:PathBuf,
        gate:PathBuf,
        worker:Option<thread::JoinHandle<Result<Option<PathBuf>,String>>>,
    }
    impl LegacyHeld {
        fn start(root:&Path,src:&Path,exit_code:i32,progress:impl FnMut(&Path)+Send+'static)->Self {
            let marker=root.join("legacy-child-ready");
            let gate=root.join("legacy-child-gate");
            let c=CString::new(gate.as_os_str().as_bytes()).unwrap();
            assert_eq!(unsafe{libc::mkfifo(c.as_ptr(),0o600)},0);
            let mut command=Command::new("/usr/bin/bash");
            command.args(["-c",r#"marker=$1; gate=$2; code=$3; shift 3; /usr/bin/cp "$@" || exit; exec 3<>"$gate"; printf '%s\n' "$$" > "$marker"; read -r -t 8 line <&3 || exit 8; exit "$code""#,"fixture"])
                .arg(&marker).arg(&gate).arg(exit_code.to_string());
            let source=src.to_owned();
            let worker=thread::spawn(move||duplicate_with(&source,&source,Some(Duration::from_millis(50)),&mut None,progress,None,command));
            let held=Self{marker,gate,worker:Some(worker)};
            wait(||fs::read_to_string(&held.marker).ok().is_some_and(|s|s.trim().parse::<u32>().is_ok()));
            held
        }
        fn pid(&self)->u32 {fs::read_to_string(&self.marker).unwrap().trim().parse().unwrap()}
        fn release(&self) {
            let mut writer=OpenOptions::new().write(true).custom_flags(libc::O_NONBLOCK).open(&self.gate).unwrap();
            writer.write_all(b"continue\n").unwrap();
        }
        fn finish(mut self)->thread::Result<Result<Option<PathBuf>,String>> {
            wait(||self.worker.as_ref().unwrap().is_finished());
            let result=self.worker.take().unwrap().join();
            assert_eq!(fs::read_to_string(&self.marker).unwrap().lines().count(),1,"copy was restarted");
            result
        }
    }
    impl Drop for LegacyHeld {
        fn drop(&mut self) {
            if let Some(worker)=self.worker.take() {
                if !worker.is_finished() {
                    if let Ok(mut gate)=OpenOptions::new().write(true).custom_flags(libc::O_NONBLOCK).open(&self.gate) {let _=gate.write_all(b"continue\n");}
                }
                let _=worker.join();
            }
        }
    }
    fn only_stage(root:&Path)->PathBuf {
        let stages:Vec<_>=fs::read_dir(root).unwrap().map(|p|p.unwrap().path())
            .filter(|p|p.file_name().unwrap().as_bytes().starts_with(b".myfm-copy-")).collect();
        assert_eq!(stages.len(),1);stages.into_iter().next().unwrap()
    }
    #[test]
    fn legacy_duplicate_stage_refuses_displaced_or_nonprivate_root() {
        for displaced in [false,true] {
            for child_exit in [0,9] {
                let t=Temp::new();let src=t.0.join("item.txt");fs::write(&src,b"original").unwrap();
                let held=LegacyHeld::start(&t.0,&src,child_exit,|_|{});
                let stage=only_stage(&t.0);let identity=fs::metadata(&stage).unwrap().ino();
                let residue=if displaced {
                    let moved=t.0.join("displaced-stage");fs::rename(&stage,&moved).unwrap();
                    fs::create_dir(&stage).unwrap();fs::write(stage.join("payload"),b"independent").unwrap();moved
                }else{fs::set_permissions(&stage,fs::Permissions::from_mode(0o755)).unwrap();stage.clone()};
                held.release();assert!(held.finish().unwrap().is_err());
                assert!(!t.0.join("item (copy).txt").exists());
                assert_eq!(fs::read(&src).unwrap(),b"original");
                assert_eq!(fs::metadata(&residue).unwrap().ino(),identity);
                assert_eq!(fs::read(residue.join("payload")).unwrap(),b"original");
                if displaced {assert_eq!(fs::read(stage.join("payload")).unwrap(),b"independent");}
                else {assert_eq!(fs::metadata(&stage).unwrap().mode()&0o777,0o755);}
            }
        }
    }
    #[test]
    fn legacy_duplicate_late_collision_reuses_completed_copy() {
        let t=Temp::new();let src=t.0.join("item.txt");fs::write(&src,b"original").unwrap();
        let held=LegacyHeld::start(&t.0,&src,0,|_|{});
        let collision=t.0.join("item (copy).txt");fs::write(&collision,b"independent").unwrap();
        held.release();let actual=held.finish().unwrap().unwrap().unwrap();
        assert_eq!(actual,t.0.join("item (copy 2).txt"));
        assert_eq!(fs::read(actual).unwrap(),b"original");assert_eq!(fs::read(collision).unwrap(),b"independent");
        assert_eq!(fs::read(src).unwrap(),b"original");no_stages(&t.0);
    }
    #[test]
    fn legacy_duplicate_callback_unwind_reaps_exact_copy_child_before_cleanup() {
        let t=Temp::new();let src=t.0.join("item.txt");fs::write(&src,b"original").unwrap();
        let marker=t.0.join("legacy-child-ready");
        let held=LegacyHeld::start(&t.0,&src,0,move |_| {
            if fs::read_to_string(&marker).ok().is_some_and(|s|s.trim().parse::<u32>().is_ok()) {panic!("synthetic duplicate progress unwind");}
        });
        let pid=held.pid();assert!(held.finish().is_err());
        assert!(!Path::new(&format!("/proc/{pid}")).exists());no_stages(&t.0);
        assert!(!t.0.join("item (copy).txt").exists());assert_eq!(fs::read(src).unwrap(),b"original");
    }
    #[test]
    fn legacy_duplicate_pinned_tree_rejects_replaced_payload() {
        let t=Temp::new();let src=t.0.join("tree");fs::create_dir(&src).unwrap();fs::write(src.join("item"),b"original").unwrap();
        let held=LegacyHeld::start(&t.0,&src,0,|_|{});let stage=only_stage(&t.0);
        let payload=stage.join("payload");let displaced=stage.join("displaced-tree");
        fs::rename(&payload,&displaced).unwrap();fs::create_dir(&payload).unwrap();fs::write(payload.join("item"),b"replacement").unwrap();
        held.release();assert!(held.finish().unwrap().is_err());assert!(!t.0.join("tree (copy)").exists());
        assert_eq!(fs::read(src.join("item")).unwrap(),b"original");
        assert_eq!(fs::read(displaced.join("item")).unwrap(),b"original");
        assert_eq!(fs::read(payload.join("item")).unwrap(),b"replacement");
    }
    #[test]
    fn legacy_duplicate_failed_tree_copy_retires_and_reports_attempted_parent() {
        let t=Temp::new();let src=t.0.join("tree");fs::create_dir(&src).unwrap();fs::write(src.join("item"),b"original").unwrap();
        let mut child=Command::new("/usr/bin/bash");
        child.args(["-c",r#"for output; do :; done; printf 'partial' > "$output/partial"; exit 9"#,"fixture"]);
        let mut attempted=None;
        assert!(duplicate_with(&src,&src,None,&mut attempted,|_|{},None,child).is_err());
        assert_eq!(attempted,Some(t.0.clone()));assert!(!t.0.join("tree (copy)").exists());
        assert_eq!(fs::read(src.join("item")).unwrap(),b"original");no_stages(&t.0);
    }

    #[test]
    fn paused_owned_copy_resumes_and_preserves_sparse_metadata() {
        let t=Temp::new();let source=t.0.join("source");let dest=t.0.join("dest");
        fs::create_dir(&source).unwrap();fs::create_dir(&dest).unwrap();
        let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
        let held=Held::start(&t.0,&src,&dst,false);
        held.pause(1);
        assert!(!dst.exists());
        assert!(!held.owner.test_command(Intent::Run,1));
        assert!(held.owner.test_command(Intent::Run,2));
        held.release();
        assert!(matches!(held.finish().unwrap(),ControlledCopy::Published(p) if p==dst));
        check_copy(&src,&dst);no_stages(&dest);
    }
    #[test]
    fn cancel_stopped_child_and_completed_payload_retires_exact_stage() {
        for after_copy in [false,true] {
            let t=Temp::new();let source=t.0.join("source");let dest=t.0.join("dest");
            fs::create_dir(&source).unwrap();fs::create_dir(&dest).unwrap();
            let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
            let held=Held::start(&t.0,&src,&dst,after_copy);
            held.pause(1);
            assert!(held.owner.test_command(Intent::Cancel,2));
            assert!(!held.owner.test_command(Intent::Run,3));
            assert!(matches!(held.finish().unwrap(),ControlledCopy::Cancelled));
            assert!(!dst.exists()&&src.exists());no_stages(&dest);
        }
    }
    #[test]
    fn controlled_regular_stage_mutation_refuses_payload_cleanup() {
        for displaced in [false,true] {
            let t=Temp::new();let source=t.0.join("source");let dest=t.0.join("dest");
            fs::create_dir(&source).unwrap();fs::create_dir(&dest).unwrap();
            let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
            let held=Held::start(&t.0,&src,&dst,true);
            held.pause(1);
            let stage=fs::read_dir(&dest).unwrap().map(|p|p.unwrap().path())
                .find(|p|p.file_name().unwrap().as_bytes().starts_with(b".myfm-copy-")).unwrap();
            let original=if displaced {
                let moved=t.0.join("displaced");
                fs::rename(&stage,&moved).unwrap();
                fs::create_dir(&stage).unwrap();
                fs::write(stage.join("sentinel"),b"independent").unwrap();
                moved
            }else{
                fs::set_permissions(&stage,fs::Permissions::from_mode(0o755)).unwrap();
                stage.clone()
            };
            assert!(held.owner.test_command(Intent::Cancel,2));
            let expected=if displaced {"stage identity changed"}else{"no longer private"};
            assert!(matches!(held.finish(),Err(e) if e.contains(expected)));
            assert!(!dst.exists());
            check_copy(&src,&original.join("payload"));
            if displaced {
                assert_eq!(fs::read(stage.join("sentinel")).unwrap(),b"independent");
            }else{
                assert_eq!(fs::metadata(&stage).unwrap().mode()&0o777,0o755);
                fs::set_permissions(&stage,fs::Permissions::from_mode(0o700)).unwrap();
            }
        }
    }
    #[test]
    fn staged_tree_cancel_or_late_collision_keeps_independent_entries() {
        for cancel in [true, false] {
            let t = Temp::new();
            let src = t.0.join("tree");
            let dst = t.0.join("dest");
            fs::create_dir(&src).unwrap();
            fs::write(src.join("item"), "original").unwrap();
            std::os::unix::fs::symlink(&dst, src.join("link")).unwrap();
            let held = Held::start(&t.0, &src, &dst, true);
            held.pause(1);
            assert!(!dst.exists());
            fs::create_dir(&dst).unwrap();
            fs::write(dst.join("item"), "other").unwrap();
            if cancel {
                assert!(held.owner.test_command(Intent::Cancel, 2));
                assert!(matches!(held.finish().unwrap(), ControlledCopy::Cancelled));
            } else {
                assert!(held.owner.test_command(Intent::Run, 2));
                held.release();
                assert!(matches!(held.finish(), Err(e) if e.contains("Destination exists")));
            }
            assert_eq!(fs::read_to_string(src.join("item")).unwrap(), "original");
            assert_eq!(fs::read_to_string(dst.join("item")).unwrap(), "other");
            no_stages(&t.0);
        }
    }
    #[test]
    fn late_collision_never_overwrites_or_recopies_same_folder() {
        for duplicate in [false,true] {
            let t=Temp::new();let source=t.0.join("source");let dest=if duplicate{source.clone()}else{t.0.join("dest")};
            fs::create_dir(&source).unwrap();if !duplicate {fs::create_dir(&dest).unwrap();}
            let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
            let held=Held::start(&t.0,&src,&dst,true);
            let collision=if duplicate{dest.join("sparse (copy).bin")}else{dst.clone()};
            fs::write(&collision,b"independent").unwrap();
            held.release();
            let result=held.finish();
            assert_eq!(fs::read(&collision).unwrap(),b"independent");
            if duplicate {
                let published=dest.join("sparse (copy 2).bin");
                assert!(matches!(result.unwrap(),ControlledCopy::Published(p) if p==published));
                check_copy(&src,&published);
            } else {assert!(result.is_err());}
            no_stages(&dest);
        }
    }
    #[test]
    fn broken_pause_pipe_reaps_stopped_child_before_stage_cleanup() {
        use std::os::fd::FromRawFd;
        let t=Temp::new();let source=t.0.join("source");let dest=t.0.join("dest");
        fs::create_dir(&source).unwrap();fs::create_dir(&dest).unwrap();
        let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
        let mut fds=[-1;2];
        assert_eq!(unsafe {libc::pipe2(fds.as_mut_ptr(),libc::O_CLOEXEC)},0);
        unsafe {libc::close(fds[0]);}
        let mut writer=unsafe {File::from_raw_fd(fds[1])};
        let marker=t.0.join("child-ready");
        let held=Held::start_with(&t.0,&src,&dst,false,|_|{},move|control|{
            let pid=fs::read_to_string(&marker).unwrap();
            let state=fs::read_to_string(format!("/proc/{}/status",pid.trim())).unwrap();
            assert!(state.lines().any(|l|l.starts_with("State:")&&l.split_whitespace().nth(1)==Some("T")));
            control.test_boundary_with(|state,epoch|
                writeln!(writer,"task-state {state} {epoch}").and_then(|_|writer.flush()).is_ok())
        });
        let pid=held.pid();
        assert!(held.owner.test_command(Intent::Pause,1));
        assert!(matches!(held.finish().unwrap(),ControlledCopy::Cancelled));
        assert!(!Path::new(&format!("/proc/{pid}")).exists());
        assert!(!dst.exists()&&src.exists());no_stages(&dest);
    }
    #[test]
    fn progress_unwind_reaps_held_child_before_stage_cleanup() {
        let t=Temp::new();let source=t.0.join("source");let dest=t.0.join("dest");
        fs::create_dir(&source).unwrap();fs::create_dir(&dest).unwrap();
        let src=source.join("sparse.bin");let dst=dest.join("sparse.bin");sparse(&src);
        let marker=t.0.join("child-ready");
        let mut held=Held::start_with(&t.0,&src,&dst,false,
            move|_|{if fs::read_to_string(&marker).ok().is_some_and(|s|s.trim().parse::<u32>().is_ok()){
                panic!("synthetic progress callback unwind");
            }},Control::staged_boundary);
        let pid=held.pid();
        wait(||held.worker.as_ref().unwrap().is_finished());
        assert!(held.worker.take().unwrap().join().is_err());
        assert!(!Path::new(&format!("/proc/{pid}")).exists());
        assert!(!dst.exists()&&src.exists());no_stages(&dest);
    }

    #[test]
    fn cancellation_admission_precedes_commit_but_never_undoes_commit() {
        let (owner,worker)=Control::test_pair();
        assert!(owner.test_command(Intent::Pause,1));
        assert_eq!(worker.staged_commit(|| panic!("paused commit")),None::<()>);
        assert!(owner.test_command(Intent::Run,2));
        assert_eq!(worker.staged_commit(|| 7),Some(7));
        assert!(owner.test_command(Intent::Cancel,3));
        assert_eq!(worker.staged_commit(|| panic!("cancelled commit")),None::<()>);
    }
}
