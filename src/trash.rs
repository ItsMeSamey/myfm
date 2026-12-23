use serde_json::{Value, json};
use std::{
    collections::HashSet,
    env, fs, io,
    os::unix::{
        ffi::{OsStrExt, OsStringExt},
        fs::{MetadataExt, PermissionsExt},
    },
    path::{Path, PathBuf},
};
pub fn move_record(path: &str) -> Result<Option<(String,String)>,String> {
    let previous:HashSet<String>=items().into_iter()
        .filter(|item|item["original"].as_str()==Some(path))
        .filter_map(|item|item["file"].as_str().map(str::to_owned)).collect();
    let output=std::process::Command::new("gio").args(["trash","--"]).arg(path)
        .output().map_err(|e|e.to_string())?;
    if !output.status.success() {
        return Err(String::from_utf8_lossy(&output.stderr).into_owned());
    }
    let found:Vec<String>=items().into_iter()
        .filter(|item|item["original"].as_str()==Some(path))
        .filter_map(|item|item["file"].as_str().map(str::to_owned))
        .filter(|file|!previous.contains(file)).collect();
    if found.len()!=1 {return Ok(None);}
    let file=&found[0];
    let id=super::undo::identity(Path::new(file))?;
    Ok(Some((file.clone(),id)))
}
fn home() -> PathBuf {
    env::var_os("XDG_DATA_HOME")
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            PathBuf::from(env::var_os("HOME").unwrap_or_default()).join(".local/share")
        })
        .join("Trash")
}
fn decode(s: &str) -> Option<PathBuf> {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'%' {
            let h = std::str::from_utf8(b.get(i + 1..i + 3)?).ok()?;
            out.push(u8::from_str_radix(h, 16).ok()?);
            i += 3;
        } else {
            out.push(b[i]);
            i += 1;
        }
    }
    if out.contains(&0) {
        return None;
    }
    Some(PathBuf::from(std::ffi::OsString::from_vec(out)))
}
fn roots() -> Vec<(PathBuf, Option<PathBuf>)> {
    let uid = unsafe { libc::geteuid() };
    let mut out = vec![(home(), None)];
    // Test-only isolation of disposable XDG trash, without inspecting any
    // actual mounted-volume trash or deleting user items.
    if env::var_os("MYFM_TEST_TRASH_HOME_ONLY").is_some(){return out;}
    if let Ok(s) = fs::read_to_string("/proc/self/mountinfo") {
        for line in s.lines() {
            let Some(raw) = line.split_whitespace().nth(4) else {
                continue;
            };
            let mount = PathBuf::from(
                raw.replace("\\040", " ")
                    .replace("\\011", "\t")
                    .replace("\\134", "\\"),
            );
            for root in [
                mount.join(format!(".Trash/{uid}")),
                mount.join(format!(".Trash-{uid}")),
            ] {
                if root
                    .parent()
                    .is_some_and(|p| p.file_name().is_some_and(|n| n == ".Trash"))
                    && !root.parent().is_some_and(|p| {
                        fs::symlink_metadata(p)
                            .is_ok_and(|m| m.is_dir() && m.permissions().mode() & 0o1000 != 0)
                    })
                {
                    continue;
                }
                if fs::symlink_metadata(&root).is_ok_and(|m| {
                    m.is_dir() && m.uid() == uid && m.permissions().mode() & 0o077 == 0
                }) && !out.iter().any(|(r, _)| r == &root)
                {
                    out.push((root, Some(mount.clone())));
                }
            }
        }
    }
    out
}
fn items() -> Vec<Value> {
    let mut out = Vec::new();
    for (root, mount) in roots() {
        if !["files", "info"].iter().all(|n| {
            fs::symlink_metadata(root.join(n))
                .is_ok_and(|m| m.is_dir() && m.uid() == unsafe { libc::geteuid() })
        }) {
            continue;
        }
        let Ok(dir) = fs::read_dir(root.join("info")) else {
            continue;
        };
        for entry in dir.flatten() {
            let n = entry.file_name();
            let Some(n) = n.to_str().and_then(|s| s.strip_suffix(".trashinfo")) else {
                continue;
            };
            let file = root.join("files").join(n);
            let Ok(meta) = fs::symlink_metadata(&file) else {
                continue;
            };
            if !entry.file_type().is_ok_and(|t| t.is_file()) {
                continue;
            }
            if !entry.metadata().is_ok_and(|m| m.len() <= 65536) {
                continue;
            }
            let Ok(info) = fs::read_to_string(entry.path()) else {
                continue;
            };
            let mut original = None;
            let mut date = "";
            for line in info.lines() {
                if let Some(p) = line.strip_prefix("Path=") {
                    original = decode(p);
                }
                if let Some(d) = line.strip_prefix("DeletionDate=") {
                    date = d;
                }
            }
            let Some(mut original) = original else {
                continue;
            };
            if !original.is_absolute() {
                let Some(m) = &mount else { continue };
                if original
                    .components()
                    .any(|c| matches!(c, std::path::Component::ParentDir))
                {
                    continue;
                }
                original = m.join(original);
            }
            if original.to_str().is_none() || file.to_str().is_none() {
                continue;
            }
            out.push(json!({"name":original.file_name().unwrap_or_default().to_string_lossy(),"original":original,"date":date,"file":file,"info":entry.path(),"size":meta.size(),"dir":meta.is_dir(),"symlink":meta.file_type().is_symlink(),"identity":browse_identity(&meta)}));
        }
    }
    out
}
pub fn list() {
    println!("{}", json!(items()));
}
pub fn change(op: &str, file: &str) -> Result<(), String> {
    let entry = items()
        .into_iter()
        .find(|e| e["file"].as_str() == Some(file))
        .ok_or("Trash item not found")?;
    change_entry(op, &entry)
}
fn change_entry(op: &str, entry: &Value) -> Result<(), String> {
    let src = Path::new(entry["file"].as_str().unwrap());
    let info = Path::new(entry["info"].as_str().unwrap());
    if op == "restore" {
        let dst = Path::new(entry["original"].as_str().unwrap());
        if let Some(parent) = dst.parent() {
            fs::create_dir_all(parent).map_err(|e| e.to_string())?;
        }
        let a = std::ffi::CString::new(src.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        let b = std::ffi::CString::new(dst.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        if unsafe {
            libc::renameat2(
                libc::AT_FDCWD,
                a.as_ptr(),
                libc::AT_FDCWD,
                b.as_ptr(),
                libc::RENAME_NOREPLACE,
            )
        } != 0
        {
            return Err(io::Error::last_os_error().to_string());
        }
    } else {
        let m = fs::symlink_metadata(src).map_err(|e| e.to_string())?;
        if m.is_dir() {
            fs::remove_dir_all(src)
        } else {
            fs::remove_file(src)
        }
        .map_err(|e| e.to_string())?;
    }
    fs::remove_file(info).map_err(|e| e.to_string())
}

pub fn empty() -> Result<(), String> {
    let mut errors = Vec::new();
    for e in items() {
        if let Err(err) = change_entry("trash-delete", &e) {
            errors.push(err);
        }
    }
    if errors.is_empty() {
        Ok(())
    } else {
        Err(format!(
            "{} items could not be removed: {}",
            errors.len(),
            errors[0]
        ))
    }
}
pub fn watch_paths() {
    println!(
        "{}",
        json!(
            roots()
                .into_iter()
                .flat_map(|(r, _)| [r.join("files"), r.join("info")])
                .filter(|p| p.is_dir())
                .collect::<Vec<_>>()
        )
    );
}

/// Cheap event-driven empty/full icon state. No retained index and no writes.
pub fn state(){
 let mut full=false;let mut watch=Vec::new();let uid=unsafe{libc::geteuid()};
 for (root,_) in roots(){
  let info=root.join("info");let files=root.join("files");
  let valid=|p:&Path|fs::symlink_metadata(p).is_ok_and(|m|m.is_dir()&&m.uid()==uid);
  if valid(&files)&&valid(&info){watch.extend([files.clone(),info.clone()]);if !full{if let Ok(it)=fs::read_dir(&info){full=it.flatten().any(|e|{let n=e.file_name();n.to_str().and_then(|n|n.strip_suffix(".trashinfo")).is_some_and(|n|e.file_type().is_ok_and(|t|t.is_file())&&fs::symlink_metadata(files.join(n)).is_ok())});}}}
  else {let mut p=root.as_path();while !p.is_dir(){let Some(parent)=p.parent()else{break};if parent==p{break}p=parent;}if p.is_dir(){watch.push(p.to_path_buf());}}
 }
 println!("{}",json!({"full":full,"watch":watch}));
}

// Browsing is a separate read-only capability. The GUI supplies a previously
// listed top-level object and its identity, never an arbitrary filesystem root.
fn browse_identity(m: &fs::Metadata) -> String {
    format!("{}:{}:{}:{}:{}:{}", m.dev(), m.ino(), m.ctime(), m.ctime_nsec(), m.size(), m.mode())
}
fn browse_entry(stored: &str, expected: &str) -> Result<Value, String> {
    items().into_iter().find(|e| e["file"].as_str()==Some(stored) && e["identity"].as_str()==Some(expected))
        .ok_or_else(|| "Trash item no longer exists or changed".into())
}
fn still_listed(entry: &Value, expected: &str) -> Result<(), String> {
    let path=Path::new(entry["file"].as_str().ok_or("Invalid Trash item")?);
    let info=Path::new(entry["info"].as_str().ok_or("Invalid Trash item")?);
    if !fs::symlink_metadata(path).is_ok_and(|m| browse_identity(&m)==expected)
        || !fs::symlink_metadata(info).is_ok_and(|m| m.is_file()) {
        return Err("Trash item no longer exists or changed".into());
    }
    Ok(())
}
#[repr(C)]
struct BrowseOpenHow {flags:u64,mode:u64,resolve:u64}
fn browse_open(dir: i32, path: &Path, directory: bool, relative: bool) -> Result<fs::File,String> {
    use std::os::fd::FromRawFd;
    // No symlinks in any path component, no magic links, and no crossing a
    // mount boundary beneath the verified root. Fail closed on old kernels.
    let name=std::ffi::CString::new(path.as_os_str().as_bytes()).map_err(|_|"Invalid Trash path")?;
    let mut flags=libc::O_PATH|libc::O_CLOEXEC|libc::O_NOFOLLOW;
    if directory {flags|=libc::O_DIRECTORY;}
    let how=BrowseOpenHow{flags:flags as u64,mode:0,resolve:0x02|0x04|if relative{0x01|0x08}else{0}};
    let raw=unsafe{libc::syscall(libc::SYS_openat2,dir,name.as_ptr(),&how,std::mem::size_of::<BrowseOpenHow>())};
    if raw<0{return Err("Cannot safely open this Trash item or directory".into());}
    Ok(unsafe{fs::File::from_raw_fd(raw as i32)})
}
fn checked_relative(relative:&str)->Result<&Path,String>{
    if relative.is_empty(){return Ok(Path::new("."));}
    if relative.split('/').any(|part|part.is_empty()||part=="."||part==".."||part.contains('\0')){
        return Err("Invalid nested Trash path".into());
    }
    Ok(Path::new(relative))
}
fn open_browse(stored:&str,expected:&str,relative:&str,directory:bool)->Result<(Value,fs::File),String>{
    use std::os::fd::AsRawFd;
    let child=checked_relative(relative)?;
    let entry=browse_entry(stored,expected)?;
    let root_dir=entry["dir"].as_bool().unwrap_or(false);
    if (!relative.is_empty()||directory)&&!root_dir{return Err("Trash item is not a directory".into());}
    let root=browse_open(libc::AT_FDCWD,Path::new(stored),root_dir,false)?;
    let metadata=root.metadata().map_err(|e|e.to_string())?;
    if browse_identity(&metadata)!=expected{return Err("Trash item no longer exists or changed".into());}
    if relative.is_empty(){
        if directory&&!metadata.is_dir()||!directory&&!metadata.is_file(){return Err("No safe preview available".into());}
        return Ok((entry,root));
    }
    let leaf=browse_open(root.as_raw_fd(),child,directory,true)?;
    let meta=leaf.metadata().map_err(|e|e.to_string())?;
    if directory&&!meta.is_dir()||!directory&&!meta.is_file(){return Err("No safe preview available".into());}
    Ok((entry,leaf))
}
pub fn browse(stored:&str, expected:&str, relative:&str)->Result<(),String>{
    use std::os::fd::AsRawFd;
    let (entry,folder)=open_browse(stored,expected,relative,true)?;
    // Enumerate the already opened directory, not the original user-controlled
    // string. Metadata is lstat/no-follow; symlink-to-directory is never a dir.
    let mut names=Vec::new();let mut entries=Vec::new();
    for next in fs::read_dir(format!("/proc/self/fd/{}",folder.as_raw_fd())).map_err(|e|e.to_string())? {
        let next=next.map_err(|e|e.to_string())?;
        let name=next.file_name();let bytes=name.as_bytes();
        let meta=match next.metadata(){Ok(m)=>m,Err(e) if e.kind()==io::ErrorKind::NotFound=>continue,Err(e)=>return Err(e.to_string())};
        let offset=u32::try_from(names.len()).map_err(|_|"Trash listing too large")?;
        let len=u32::try_from(bytes.len()).map_err(|_|"Trash filename too large")?;
        if offset.checked_add(len).is_none()||entries.len()>=i32::MAX as usize{return Err("Trash listing too large".into());}
        names.try_reserve(bytes.len()).map_err(|_|"Trash listing allocation failed")?;
        entries.try_reserve(1).map_err(|_|"Trash listing allocation failed")?;
        names.extend_from_slice(bytes);
        entries.push(super::Entry{size:meta.size(),mtime:meta.mtime(),offset,len,flags:u32::from(meta.is_dir())|(u32::from(meta.file_type().is_symlink())<<1),reserved:0});
    }
    still_listed(&entry,expected)?;
    super::write_entries(entries,names).map_err(|e|e.to_string())
}
pub fn browse_preview(stored:&str,expected:&str,relative:&str,full:bool)->Result<(),String>{
    use std::{io::{Read,Write},os::{fd::AsRawFd,unix::fs::OpenOptionsExt}};
    let (entry,handle)=open_browse(stored,expected,relative,false)?;
    // The no-follow O_PATH lookup checked regular-file identity before any
    // read open. Open only our held descriptor, never a FIFO/device/replaced
    // pathname; the handle remains alive for the entire bounded read.
    let metadata=handle.metadata().map_err(|e|e.to_string())?;
    let file=fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK|libc::O_CLOEXEC)
        .open(format!("/proc/self/fd/{}",handle.as_raw_fd())).map_err(|e|e.to_string())?;
    let opened=file.metadata().map_err(|e|e.to_string())?;
    if !opened.is_file()||opened.dev()!=metadata.dev()||opened.ino()!=metadata.ino(){return Err("No safe preview available".into());}
    let size=opened.size();
    let cap=if full {32*1024*1024}else{65536};
    if full&&size>cap{return Err("Trash preview is too large".into());}
    let mut bytes=Vec::new();
    bytes.try_reserve_exact(size.min(cap) as usize).map_err(|_|"Trash preview allocation failed")?;
    file.take(cap).read_to_end(&mut bytes).map_err(|e|e.to_string())?;
    still_listed(&entry,expected)?;
    let mut out=io::stdout().lock();
    out.write_all(&size.to_le_bytes()).and_then(|_|out.write_all(&bytes)).map_err(|e|e.to_string())
}
