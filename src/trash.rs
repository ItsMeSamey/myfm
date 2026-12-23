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
            out.push(json!({"name":original.file_name().unwrap_or_default().to_string_lossy(),"original":original,"date":date,"file":file,"info":entry.path(),"size":meta.size(),"dir":meta.is_dir()}));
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
