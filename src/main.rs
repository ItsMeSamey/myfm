#[cfg(all(feature="native-qa",not(debug_assertions)))]
compile_error!("native-qa is forbidden in the normal release profile");
mod access;
mod mount_id;
mod device_host;
mod gui;
mod properties;
mod archive;
mod archive_retire;
mod rename;
mod search;
mod fuzzy;
mod trash;
mod undo;
mod usage;
mod mtp_session;
mod usage_shared;
mod delete;
mod task_control;
mod self_copy;
mod summary_progress;
use serde_json::{Value, json};
use std::{
    env, fs,
    io::{self, Read, Write},
    os::unix::{ffi::OsStrExt, fs::MetadataExt},
    path::{Path, PathBuf},
    process::{Command, ExitCode},
};
#[repr(C)]
struct Entry {
    size: u64,
    mtime: i64,
    offset: u32,
    len: u32,
    flags: u32,
    reserved: u32,
}
unsafe extern "C" {
    fn mtp_run(
        bus: u32,
        dev: u32,
        storage: u32,
        parent: u32,
        op: *const libc::c_char,
        path: *const libc::c_char,
        emit: extern "C" fn(*mut libc::c_void, *const libc::c_char, u64, i64, u32, u32),
        ctx: *mut libc::c_void,
    ) -> i32;
}
extern "C" fn mtp_emit(
    ctx: *mut libc::c_void,
    name: *const libc::c_char,
    size: u64,
    mtime: i64,
    flags: u32,
    id: u32,
) {
    let (entries, names) = unsafe { &mut *(ctx as *mut (Vec<Entry>, Vec<u8>)) };
    let bytes = unsafe { std::ffi::CStr::from_ptr(name) }.to_bytes();
    entries.push(Entry {
        size,
        mtime,
        offset: names.len() as u32,
        len: bytes.len() as u32,
        flags,
        reserved: id,
    });
    names.extend_from_slice(bytes);
}
fn mtp(op: &str, uri: &str, dest: &str) -> Result<(), String> {
    let ids:Vec<u32>=if op=="detect"{Vec::new()}else{
        let tail=uri.strip_prefix("mtp:/").ok_or("Invalid MTP location")?;
        let ids=tail.split('/').map(|s|s.parse::<u32>().map_err(|_|"Invalid MTP object id")).collect::<Result<Vec<_>,_>>()?;
        let minimum=match op{"list"=>2,"get"=>4,_=>return Err("Invalid MTP operation".into())};
        if ids.len()<minimum||ids.len()>128||ids[0]==0||ids[1]==0||ids.get(2)==Some(&0){return Err("Invalid MTP location".into())}ids
    };
    let get = |i: usize, default: u32| ids.get(i).copied().unwrap_or(default);
    let mut data: (Vec<Entry>, Vec<u8>) = (Vec::new(), Vec::new());
    let op = std::ffi::CString::new(op).unwrap();
    let dest = std::ffi::CString::new(dest).map_err(|e| e.to_string())?;
    if unsafe {
        mtp_run(
            get(0, 0),
            get(1, 0),
            get(2, 0),
            if ids.len() > 3 {
                *ids.last().unwrap()
            } else {
                u32::MAX
            },
            op.as_ptr(),
            dest.as_ptr(),
            mtp_emit,
            &mut data as *mut _ as *mut _,
        )
    } != 0
    {
        return Err("MTP device unavailable or transfer failed".into());
    }
    if op.to_bytes() == b"detect" {
        let result:Vec<_>=data.0.iter().map(|e|json!({"label":String::from_utf8_lossy(&data.1[e.offset as usize..(e.offset+e.len) as usize]),"mount":format!("mtp:/{}/{}",e.size,e.mtime),"path":"","size":"","protected":true})).collect();
        println!("{}", json!(result));
        Ok(())
    } else if op.to_bytes() == b"list" {
        write_entries(data.0, data.1).map_err(|e| e.to_string())
    } else {
        Ok(())
    }
}
fn standard_folder_icons() -> Vec<(std::path::PathBuf, &'static str)> {
    let home = std::path::PathBuf::from(env::var_os("HOME").unwrap_or_default());
    let config = env::var_os("XDG_CONFIG_HOME")
        .map(std::path::PathBuf::from)
        .unwrap_or_else(|| home.join(".config"))
        .join("user-dirs.dirs");
    let content = fs::read_to_string(config).unwrap_or_default();
    [
        ("XDG_DESKTOP_DIR", "Desktop", "user-desktop"),
        ("XDG_DOCUMENTS_DIR", "Documents", "folder-documents"),
        ("XDG_DOWNLOAD_DIR", "Downloads", "folder-download"),
        ("XDG_MUSIC_DIR", "Music", "folder-music"),
        ("XDG_PICTURES_DIR", "Pictures", "folder-pictures"),
        ("XDG_VIDEOS_DIR", "Videos", "folder-videos"),
        ("XDG_TEMPLATES_DIR", "Templates", "folder-templates"),
        ("XDG_PUBLICSHARE_DIR", "Public", "folder-publicshare"),
    ]
    .into_iter()
    .map(|(key, default, icon)| {
        let setting = content.lines().find_map(|line| {
            let (name, value) = line.trim().split_once('=')?;
            (name == key).then(|| value.trim().trim_matches('"'))
        });
        let directory = match setting {
            Some("$HOME") => home.clone(),
            Some(value) if value.starts_with("$HOME/") => home.join(&value[6..]),
            Some(value) if value.starts_with('/') => std::path::PathBuf::from(value),
            _ => home.join(default),
        };
        (directory, icon)
    })
    .collect()
}
fn scan(path: &Path) -> io::Result<()> {
    let mut names = Vec::new();
    let mut entries = Vec::new();
    let standard_icons = standard_folder_icons();
    let parent_access=access::ParentAccess::new(path);
    for item in fs::read_dir(path)? {
        let Ok(item) = item else { continue };
        let name = item.file_name();
        let bytes = name.as_bytes();
        let Ok(meta) = parent_access.entry(&item,&name) else { continue };
        let symlink = meta.symlink();
        let flags = ((meta.dir()
            || (symlink && fs::metadata(item.path()).is_ok_and(|m| m.is_dir())))
            as u32)
            | ((symlink as u32) << 1) | parent_access.flags(&meta);
        let offset = names.len() as u32;
        names.extend_from_slice(bytes);
        let mut icon_len = 0;
        let directory = flags & 1 != 0;
        let desktop = !directory && !symlink && meta.regular() && bytes.ends_with(b".desktop");
        if directory || desktop {
            use std::os::unix::fs::OpenOptionsExt;
            let icon_config = if directory { item.path().join(".directory") } else { item.path() };
            if let Ok(f) = fs::OpenOptions::new()
                .read(true)
                .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW)
                .open(icon_config)
            {
                if f.metadata().is_ok_and(|m| m.is_file()) {
                    let mut content = String::new();
                    if f.take(16384).read_to_string(&mut content).is_ok() {
                        let mut group = false;
                        for line in content.lines() {
                            let line = line.trim();
                            if line.starts_with('[') {
                                group = line == "[Desktop Entry]";
                            } else if group {
                                if let Some(icon) = line.strip_prefix("Icon=") {
                                    let icon = icon.trim();
                                    if !icon.is_empty() && icon.len() < 4096 {
                                        let resolved = if icon.contains('/') {
                                            let base = if directory { item.path() } else { item.path().parent().unwrap_or(path).to_path_buf() };
                                            base.join(icon).to_string_lossy().into_owned()
                                        } else {
                                            icon.to_owned()
                                        };
                                        names.extend_from_slice(resolved.as_bytes());
                                        icon_len = resolved.len() as u32;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
        if directory && icon_len == 0 {
            if let Some((_, icon)) = standard_icons.iter().find(|(dir, _)| dir == &item.path()) {
                names.extend_from_slice(icon.as_bytes());
                icon_len = icon.len() as u32;
            }
        }
        entries.push(Entry {
            size: meta.size,
            mtime: meta.mtime,
            offset,
            len: bytes.len() as u32,
            flags: flags | (icon_len << 8),
            reserved: 0,
        });
    }
    write_entries(entries, names)
}
fn write_entries(entries: Vec<Entry>, names: Vec<u8>) -> io::Result<()> {
    let mut out = io::BufWriter::new(io::stdout().lock());
    write_entries_to(&mut out, entries, names)
}
fn write_entries_to(out: &mut impl io::Write, entries: Vec<Entry>, names: Vec<u8>) -> io::Result<()> {
    out.write_all(&(entries.len() as u32).to_le_bytes())?;
    for e in entries {
        out.write_all(&e.size.to_le_bytes())?;
        out.write_all(&e.mtime.to_le_bytes())?;
        for n in [e.offset, e.len, e.flags, e.reserved] {
            out.write_all(&n.to_le_bytes())?;
        }
    }
    out.write_all(&names)
}
fn run(program: &str, args: &[&str]) -> Result<String, String> {
    let o = Command::new(program)
        .args(args)
        .output()
        .map_err(|e| e.to_string())?;
    if !o.status.success() {
        return Err(String::from_utf8_lossy(&o.stderr).trim().to_owned());
    }
    Ok(String::from_utf8_lossy(&o.stdout).into_owned())
}
// Semantic device artwork belongs with the storage metadata, not a Qt
// guess based solely on whether a partition is currently mounted.
fn device_icon(path: &str, kind: &str, transport: &str, rotational: Option<bool>,
               removable: bool, mount: &str) -> &'static str {
    if mount == "/" { return "drive-harddisk-root"; }
    if kind == "rom" { return "drive-optical"; }
    if kind == "crypt" { return "drive-harddisk-encrypted"; }
    if transport == "mmc" || path.starts_with("/dev/mmcblk") {
        return "media-flash-sd-mmc";
    }
    if transport == "usb" {
        return if rotational == Some(true) { "drive-harddisk-usb" }
            else { "drive-removable-media-usb-pendrive" };
    }
    if removable { "drive-removable-media" } else { "drive-harddisk" }
}
fn block_bool(v: &Value) -> Option<bool> {
    v.as_bool().or_else(|| v.as_u64().map(|n| n != 0))
        .or_else(|| match v.as_str()? { "0" => Some(false), "1" => Some(true), _ => None })
}
// "Eject" is whole-media removal, not another spelling of unmount.
// Only explicitly supported optical/USB roots are eligible; a mounted
// partition anywhere in that device tree prohibits removal.
fn mounted_tree(d: &Value) -> bool {
    d["mountpoints"].as_array().is_none_or(|a| a.iter().filter_map(Value::as_str).any(|m| !m.is_empty()))
        || d["children"].as_array().is_some_and(|a| a.iter().any(mounted_tree))
}
fn removal_kind(d:&Value) -> &'static str {
    match (d["type"].as_str(),d["tran"].as_str()) {
        (Some("rom"),_) => "optical",
        (Some("disk"),Some("usb")) => "usb",
        _ => "",
    }
}
fn canonical_device_path(path:&str)->bool {
    path.starts_with("/dev/") && !path.contains('\0') &&
        path[5..].split('/').all(|part|!part.is_empty()&&part!="."&&part!="..")
}
fn validate_block_tree(tree:&Value)->Result<(),String>{
    let rows=tree.as_array().ok_or("Invalid block-device tree")?;
    for row in rows {
        if !row.is_object() ||
            !row["path"].as_str().is_some_and(canonical_device_path) ||
            !row["type"].as_str().is_some_and(|s|!s.is_empty()) ||
            !row["mountpoints"].as_array().is_some_and(|mounts|mounts.iter().all(|m|
                m.is_null()||m.as_str().is_some_and(|s|s.is_empty()||(s.starts_with('/')&&!s.contains('\0'))||
                    (s=="[SWAP]"&&row["fstype"]=="swap")))) {
            return Err("Invalid block-device identity or mount state".into());
        }
        if let Some(children)=row.get("children"){validate_block_tree(children)?;}
    }
    Ok(())
}
// lsblk --tree can repeat a filesystem under several parent devices.
// Normalize before *any* caller can use these rows as action authority.
fn normalize_device_rows(rows:Vec<Value>)->Result<Vec<Value>,String>{
    use std::collections::{HashMap,HashSet};
    let mut positions=HashMap::<String,usize>::new();
    let mut blocked_targets=HashSet::<String>::new();
    let mut output=Vec::<Value>::new();
    let mut root_seen=false;
    for mut row in rows {
        let path=row["path"].as_str().filter(|p|canonical_device_path(p)).ok_or("Invalid device path")?.to_owned();
        let kind=row["eject_kind"].as_str().unwrap_or("").to_owned();
        let target=row["eject_target"].as_str().unwrap_or("").to_owned();
        let authority=matches!(kind.as_str(),"usb"|"optical")&&canonical_device_path(&target);
        if !authority {
            row["eject_kind"]=json!("");row["eject_target"]=json!("");row["eject_ready"]=json!(false);
        }else if row["protected"]==true||row["eject_ready"]!=true{
            blocked_targets.insert(target.clone());
        }
        if let Some(&i)=positions.get(&path){
            let prior=&mut output[i];
            for field in ["mount","label","filesystem"]{
                if prior[field]!=row[field]{return Err("Contradictory block-device identity".into());}
            }
            let protected=prior["protected"]==true||row["protected"]==true;
            let removable=prior["removable"]==true||row["removable"]==true;
            prior["protected"]=json!(protected);prior["removable"]=json!(removable);
            let prior_target=prior["eject_target"].as_str().unwrap_or("").to_owned();
            let same=authority&&prior["eject_kind"]==row["eject_kind"]&&prior["eject_target"]==row["eject_target"];
            if !same{
                // An ambiguous child must not leave either possible parent
                // eligible via a different sibling's action.
                if canonical_device_path(&prior_target){blocked_targets.insert(prior_target);}
                if authority{blocked_targets.insert(target);}
                prior["eject_kind"]=json!("");prior["eject_target"]=json!("");prior["eject_ready"]=json!(false);
            }else{
                let ready=!protected&&prior["eject_ready"]==true&&row["eject_ready"]==true;
                prior["eject_ready"]=json!(ready);
                if !ready{blocked_targets.insert(target);}
            }
        }else{
            if row["mount"]=="/"{
                if root_seen{return Err("Conflicting root device identities".into());}
                root_seen=true;
            }
            positions.insert(path,output.len());output.push(row);
        }
    }
    for row in &mut output{
        if row["protected"]==true||row["eject_target"].as_str().is_some_and(|t|blocked_targets.contains(t)){
            row["eject_ready"]=json!(false);
        }
    }
    Ok(output)
}
const DEVICE_TREE_ARGS: &[&str] = &[
    "-J",
    "--tree", // PATH alone does not request a nested block-device tree.
    "-o",
    "PATH,TYPE,FSTYPE,LABEL,SIZE,MOUNTPOINTS,RM,TRAN,ROTA",
];
fn device_list() -> Result<Vec<Value>, String> {
    let raw=run("lsblk",DEVICE_TREE_ARGS)?;
    let v:Value=serde_json::from_str(&raw).map_err(|e|e.to_string())?;
    device_rows(&v,&PathBuf::from(env::var_os("HOME").unwrap_or_default()),device_usage)
}
fn device_rows_without_usage(v:&Value,home:&Path)->Result<Vec<Value>,String>{
    device_rows(v,home,|_|(0,0,0))
}
fn device_usage(mount:&str)->(u64,u64,u64){
    if let Ok(c)=std::ffi::CString::new(mount) {
        let mut stat=std::mem::MaybeUninit::<libc::statvfs>::uninit();
        if !mount.is_empty()&&unsafe{libc::statvfs(c.as_ptr(),stat.as_mut_ptr())}==0 {
            let st=unsafe{stat.assume_init()};
            let block=st.f_frsize as u64;
            return (st.f_blocks as u64*block,(st.f_blocks-st.f_bfree) as u64*block,st.f_bavail as u64*block);
        }
    }
    (0,0,0)
}
// Shared exact block topology normalization. Only the local presentation
// asks for filesystem space usage; host disk authority does not consume it.
fn device_rows(v:&Value,home:&Path,mut usage:impl FnMut(&str)->(u64,u64,u64))->Result<Vec<Value>,String>{
    validate_block_tree(&v["blockdevices"])?;
    fn walk(v: &Value, out: &mut Vec<Value>, inherited_removable:bool,
            inherited_transport:&str, inherited_rotational:Option<bool>, home:&Path,
            remove_target:&str, remove_kind:&str, remove_ready:bool,usage:&mut impl FnMut(&str)->(u64,u64,u64)) {
        if let Some(a) = v.as_array() {
            for d in a {
                let transport=d["tran"].as_str().filter(|s|!s.is_empty()).unwrap_or(inherited_transport);
                let own_kind=if remove_target.is_empty(){removal_kind(d)}else{""};
                let (target,kind,ready)=if !own_kind.is_empty(){
                    (d["path"].as_str().unwrap_or(""),own_kind,!mounted_tree(d))
                }else{(remove_target,remove_kind,remove_ready)};
                let rotational=block_bool(&d["rota"]).or(inherited_rotational);
                let removable=inherited_removable||block_bool(&d["rm"]).unwrap_or(false)||transport=="usb";
                let fs = d["fstype"].as_str().unwrap_or("");
                if !fs.is_empty()
                    && !matches!(
                        fs,
                        "swap" | "crypto_LUKS" | "LVM2_member" | "linux_raid_member" | "zfs_member"
                    )
                    && d["type"].as_str() != Some("loop")
                {
                    let mount = d["mountpoints"]
                        .as_array()
                        .and_then(|a| a.iter().find_map(Value::as_str))
                        .unwrap_or("");
                    let (total,used,available)=if mount.is_empty(){(0,0,0)}else{usage(mount)};
                    out.push(json!({"total":total,"used":used,"available":available,"path":d["path"],"label":d["label"].as_str().filter(|s|!s.is_empty()).map(str::to_owned).unwrap_or_else(||if mount=="/"{"Root".into()}else{format!("{} Drive",d["size"].as_str().unwrap_or(""))}),"removable":removable,"size":d["size"],"filesystem":fs,"mount":mount,"eject_kind":kind,"eject_target":target,"eject_ready":ready&&!target.is_empty()&&!kind.is_empty(),"icon":device_icon(d["path"].as_str().unwrap_or(""),d["type"].as_str().unwrap_or(""),transport,rotational,removable,mount),"protected":d["mountpoints"].as_array().is_some_and(|a|a.iter().filter_map(Value::as_str).any(|m|matches!(m,"/"|"/boot"|"/boot/efi"|"/home"|"/usr"|"/var")||(!m.is_empty()&&home.starts_with(Path::new(m)))))}));
                }
                walk(&d["children"], out,removable,transport,rotational,home,target,kind,ready,usage);
            }
        }
    }
    let mut out = Vec::new();
    walk(&v["blockdevices"],&mut out,false,"",None,home,"","",false,&mut usage);
    normalize_device_rows(out)
}
fn devices() -> Result<(), String> {
    println!("{}", json!(device_list()?));
    Ok(())
}
// Byte tracking is optional presentation work, not a second unbounded
// filesystem traversal. Share this budget among all selected sources so
// empty directory trees, deep trees and many folders cannot delay the
// actual operation or retain arbitrarily many paths.
const PROGRESS_SCAN_ENTRIES:usize=8192;
const PROGRESS_SCAN_NAMES:usize=8*1024*1024;
const PROGRESS_SCAN_DEPTH:usize=128;
const PROGRESS_CHECKPOINT:usize=256;
#[derive(Default)]
struct ProgressBudget { entries:usize, names:usize }
impl ProgressBudget {
    fn charge(&mut self,relative:&Path,checkpoint:&mut impl FnMut()->bool)->bool {
        if self.entries>=PROGRESS_SCAN_ENTRIES {return false;}
        let Some(names)=self.names.checked_add(relative.as_os_str().as_bytes().len())
            .filter(|n|*n<=PROGRESS_SCAN_NAMES) else{return false;};
        self.entries+=1;
        self.names=names;
        self.entries%PROGRESS_CHECKPOINT!=0||checkpoint()
    }
}
struct ProgressTracker {
    files: Vec<(PathBuf, u64)>,
    regular: bool,
    total: u64,
}
impl ProgressTracker {
    fn new(src: &Path,budget:&mut ProgressBudget,checkpoint:&mut impl FnMut()->bool) -> Option<Self> {
        let meta = fs::symlink_metadata(src).ok()?;
        if meta.is_file() {
            return Some(Self { files: vec![], regular: true, total: meta.len() });
        }
        if !meta.is_dir() {
            return Some(Self { files: vec![], regular: false, total: 0 });
        }
        let mut stack = vec![(PathBuf::new(),0usize)];
        let mut files = Vec::new();
        let mut total = 0u64;
        while let Some((relative,depth)) = stack.pop() {
            for entry in fs::read_dir(src.join(&relative)).ok()? {
                let entry = entry.ok()?;
                let child = relative.join(entry.file_name());
                if !budget.charge(&child,checkpoint){return None;}
                let kind = entry.file_type().ok()?;
                if kind.is_dir() {
                    if depth>=PROGRESS_SCAN_DEPTH{return None;}
                    stack.push((child,depth+1));
                } else if kind.is_file() {
                    let size = entry.metadata().ok()?.len();
                    total = total.checked_add(size)?;
                    files.push((child, size));
                }
            }
        }
        Some(Self { files, regular: false, total })
    }

    fn current(&self, dest: &Path) -> u64 {
        if self.regular {
            return fs::symlink_metadata(dest).ok().filter(|m| m.is_file()).map_or(0, |m| m.len().min(self.total));
        }
        self.files.iter().map(|(relative, size)| {
            fs::symlink_metadata(dest.join(relative)).ok().filter(|m| m.is_file()).map_or(0, |m| m.len().min(*size))
        }).sum()
    }

    fn interval(&self) -> std::time::Duration {
        let count = self.files.len();
        std::time::Duration::from_millis(if self.regular { 50 } else if count > 2000 { 1000 } else if count > 300 { 500 } else { 150 })
    }
}
fn plan_progress(paths:&[String], moving:bool, target_dev:Option<u64>, budget:&mut ProgressBudget,
                 checkpoint:&mut impl FnMut()->bool)->Option<(Vec<ProgressTracker>,u64)> {
    let mut trackers=Vec::new();
    let mut total=0u64;
    for p in paths {
        let src=Path::new(p);
        // Selected roots count too: a batch of only regular files,
        // symlinks or empty directories must not evade the shared bound.
        if !checkpoint()||!budget.charge(src,checkpoint){return None;}
        // A same-filesystem move is normally instantaneous; an unknown
        // byte total means use item progress for the entire batch.
        if moving&&target_dev.is_some()&&fs::symlink_metadata(src).ok().map(|m|m.dev())==target_dev{return None;}
        let tracker=ProgressTracker::new(src,budget,checkpoint)?;
        total=total.checked_add(tracker.total)?;
        trackers.push(tracker);
    }
    Some((trackers,total))
}

fn transfer(src: &Path, dst: &Path, moving: bool) -> Result<(), String> {
    transfer_progress(src, dst, moving, None, |_| {}).map(|_|())
}
fn transfer_progress(src: &Path,dst:&Path,moving:bool,interval:Option<std::time::Duration>,progress:impl FnMut(&Path))->Result<PathBuf,String>{
    transfer_progress_attempt(src,dst,moving,interval,&mut None,progress,None)
}
// Only mark a potentially affected path once a mutating stage/child may
// have been attempted. Failure never implies that nothing was written.
fn transfer_progress_attempt(src: &Path,dst:&Path,moving:bool,interval:Option<std::time::Duration>,attempted:&mut Option<PathBuf>,mut progress:impl FnMut(&Path),io_control:Option<&task_control::Control>)->Result<PathBuf,String>{
    // cp -a and mv operate on the link itself, not its referent.
    // Only real source directories can recursively contain the destination.
    if fs::symlink_metadata(src).is_ok_and(|m| m.is_dir())
        && dst
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new("."))
            .canonicalize().ok()
            .is_some_and(|p| src.canonicalize().is_ok_and(|s| p.starts_with(s)))
    {
        return Err("Cannot copy into itself".into());
    }
    // GNU coreutils handles cross-device moves, sparse files, metadata and no-clobber.
    let program = if moving { "mv" } else { "cp" };
    let mut cmd = Command::new(program);
    if moving {
        cmd.args(["--update=none-fail", "--no-target-directory"]);
    } else {
        cmd.args([
            "-a",
            "--reflink=auto",
            "--update=none-fail",
            "--no-target-directory",
        ]);
    }
    if fs::symlink_metadata(dst).is_ok() {
        if !moving {
            if let Some(target)=self_copy::duplicate(src,dst,interval,attempted,&mut progress,io_control)? {
                return Ok(target);
            }
        }
        return Err(format!("Destination exists: {}", dst.display()));
    }
    let mut child=cmd.arg("--").arg(src).arg(dst).spawn().map_err(|e|e.to_string())?;
    *attempted=Some(dst.to_owned());
    let status=wait_transfer(&mut child,dst,interval,progress,io_control)?;
    if !status.success()
        || !dst.symlink_metadata().is_ok()
        || (moving && src.symlink_metadata().is_ok())
    {
        return Err("Transfer failed or destination exists".into());
    }
    Ok(dst.to_owned())
}
// Process I/O counters are kernel-reported operations, not bytes of a
// directory completed. Reflinks/sparse copies and metadata can differ.
fn parse_copy_io(text:&str)->Option<(u64,u64)>{
    let mut read=None;let mut written=None;
    for line in text.lines(){
        if let Some(value)=line.strip_prefix("rchar: "){
            if read.is_some(){return None;}read=Some(value.parse::<u64>().ok()?);
        }else if let Some(value)=line.strip_prefix("wchar: "){
            if written.is_some(){return None;}written=Some(value.parse::<u64>().ok()?);
        }
    }
    Some((read?,written?))
}
fn owned_copy_io(child:&std::process::Child)->Option<(u64,u64)>{
    // The Child remains the only reaper. Until try_wait/wait reaps it, the
    // kernel cannot reuse this PID; never enumerate any other process.
    let text=fs::read_to_string(format!("/proc/{}/io",child.id())).ok()?;
    parse_copy_io(&text)
}
// Exact unreaped direct child only. A pidfd's exit readiness removes the
// fixed 30ms tail (especially noticeable across many small files) without
// shortening the actual byte-reporting cadence. Restricted/older kernels
// retain the bounded fallback, and Child remains the sole status reaper.
struct ChildExitWait {
    pidfd:Option<std::os::fd::OwnedFd>,
}
fn child_wait_timeout_ms(delay:std::time::Duration)->i32 {
    // Round UP so the last fractional millisecond does not busy-poll.
    let rounding=if delay.subsec_nanos()%1_000_000==0 {0}else{1};
    delay.as_millis().saturating_add(rounding).min(i32::MAX as u128) as i32
}
impl ChildExitWait {
    fn new(child:&std::process::Child)->Self {
        use std::os::fd::{FromRawFd,OwnedFd};
        let raw=unsafe{libc::syscall(libc::SYS_pidfd_open,child.id(),0)};
        Self{pidfd:(raw>=0).then(||unsafe{OwnedFd::from_raw_fd(raw as i32)})}
    }
    // Return true only on actual exit readiness. A deadline or signal
    // interruption returns to try_wait; do not reap/signal from poll.
    fn until(&mut self,deadline:std::time::Instant)->bool {
        self.until_with_fallback(deadline,std::time::Duration::from_millis(30))
    }
    fn until_with_fallback(&mut self,deadline:std::time::Instant,fallback:std::time::Duration)->bool {
        use std::os::fd::AsRawFd;
        use std::time::Instant;
        let delay=deadline.saturating_duration_since(Instant::now());
        if delay.is_zero(){return false;}
        if let Some(fd)=self.pidfd.as_ref(){
            let mut event=libc::pollfd{fd:fd.as_raw_fd(),events:libc::POLLIN,revents:0};
            let result=unsafe{libc::poll(&mut event,1,child_wait_timeout_ms(delay))};
            if result>0&&event.revents&(libc::POLLERR|libc::POLLNVAL)==0
                &&event.revents&(libc::POLLIN|libc::POLLHUP)!=0 {return true;}
            if result==0||(result<0&&io::Error::last_os_error().kind()==io::ErrorKind::Interrupted) {return false;}
            // Invalid/unexpected fd readiness: retain the old direct Child
            // fallback. Recompute remaining time after any blocked poll.
            self.pidfd=None;
        }
        std::thread::sleep(deadline.saturating_duration_since(Instant::now()).min(fallback));
        false
    }
}
fn wait_unknown_copy(child:&mut std::process::Child,control:&task_control::Control)->Result<std::process::ExitStatus,String>{
    use std::time::{Duration,Instant};
    let mut wait=ChildExitWait::new(child);
    let mut next=Instant::now();let mut previous=None;
    loop{
        if let Some(status)=child.try_wait().map_err(|e|e.to_string())?{return Ok(status);}
        let now=Instant::now();
        if now>=next{
            if let Some(io)=owned_copy_io(child).filter(|io|Some(*io)!=previous){
                if !control.send_line(format_args!("task-io {} {}",io.0,io.1)) {
                    // Reporting owner is gone. Preserve ordinary in-flight
                    // item semantics; no periodic wake or additional /proc
                    // reads are useful while awaiting its terminal status.
                    return child.wait().map_err(|e|e.to_string());
                }
                previous=Some(io);
            }
            next=now+Duration::from_secs(1);
        }
        wait.until(next);
    }
}
fn wait_transfer(child:&mut std::process::Child,dst:&Path,interval:Option<std::time::Duration>,mut progress:impl FnMut(&Path),io_control:Option<&task_control::Control>)->Result<std::process::ExitStatus,String>{
    let status=if let Some(interval)=interval {
        let mut wait=ChildExitWait::new(child);
        let mut next_report=std::time::Instant::now();
        loop {
            if let Some(status)=child.try_wait().map_err(|e|e.to_string())? {break status;}
            if std::time::Instant::now()>=next_report {
                progress(dst);
                next_report=std::time::Instant::now()+interval;
            }
            wait.until(next_report);
        }
    } else if let Some(control)=io_control {
        return wait_unknown_copy(child,control);
    } else {
        // No byte progress is possible or requested: wait directly rather
        // than imposing a 30ms poll round-trip on every fast rename.
        child.wait().map_err(|e|e.to_string())?
    };
    Ok(status)
}
#[cfg(test)]
mod copy_child_wait_tests {
    use super::*;
    use std::{io::Write,process::{Command,Stdio},time::{Duration,Instant}};
    #[test]
    fn copy_wait_rounds_up_and_bounds_poll_timeout() {
        assert_eq!(child_wait_timeout_ms(Duration::ZERO),0);
        assert_eq!(child_wait_timeout_ms(Duration::from_nanos(1)),1);
        assert_eq!(child_wait_timeout_ms(Duration::from_millis(30)),30);
        assert_eq!(child_wait_timeout_ms(Duration::from_micros(30_001)),31);
        assert_eq!(child_wait_timeout_ms(Duration::MAX),i32::MAX);
    }
    #[test]
    fn copy_wait_uses_owned_pidfd_exit_readiness_and_exact_status() {
        let mut child=Command::new("/usr/bin/bash").args(["-c","read -r line; exit 7"])
            .stdin(Stdio::piped()).spawn().unwrap();
        let mut waiter=ChildExitWait::new(&child);
        let supported=waiter.pidfd.is_some();
        drop(child.stdin.take());
        let deadline=Instant::now()+Duration::from_secs(5);
        let ready=loop {
            if waiter.until(deadline){break true;}
            if waiter.pidfd.is_none()||Instant::now()>=deadline{break false;}
        };
        let status=child.wait().unwrap();
        if supported {
            assert!(ready,"owned pidfd did not report its actual child exit");
            println!("MYFM_COPY_PIDFD_EXIT_READY");
        } else {
            assert!(!ready);
            println!("MYFM_COPY_PIDFD_UNAVAILABLE_FALLBACK");
        }
        assert_eq!(status.code(),Some(7));
        let mut fallback=ChildExitWait{pidfd:None};
        assert!(!fallback.until(Instant::now()));
    }
    #[test]
    fn copy_wait_known_reporting_reaps_without_waiting_for_next_report() {
        let mut child=Command::new("/usr/bin/bash").args(["-c","read -r line; test \"$line\" = continue; exit $?"])
            .stdin(Stdio::piped()).spawn().unwrap();
        let mut input=child.stdin.take();let mut reports=0;
        let target=Path::new("synthetic-progress-target");
        let result=wait_transfer(&mut child,target,Some(Duration::from_secs(5)),|path|{
            assert_eq!(path,target);reports+=1;
            if let Some(mut writer)=input.take(){writer.write_all(b"continue\n").unwrap();}
        },None).unwrap();
        assert!(result.success());assert_eq!(reports,1);
    }
}
mod local_link;
mod drop_ingress;
mod linked_copy_stage;
fn batch(op: &str, dest: &str, paths: &[String]) -> Result<(), String> {batch_impl(op,dest,paths,false,None)}
fn batch_impl(op:&str,dest:&str,paths:&[String],bytes:bool,control:Option<&task_control::Control>)->Result<(),String>{
    batch_impl_admitted(op,dest,paths,bytes,control,None)
}
fn batch_impl_admitted(op:&str,dest:&str,paths:&[String],bytes:bool,control:Option<&task_control::Control>,drop:Option<&drop_ingress::Drop>)->Result<(),String>{
    if control.is_some_and(|c| !c.boundary()) { return Ok(()); }
    if let Some(drop)=drop {drop.check_all()?;}
    let mutation_ids: Option<Vec<String>>=if matches!(op,"delete"|"trash") && !dest.is_empty() {
        let ids:Vec<String>=serde_json::from_str(dest).map_err(|_|"Invalid mutation identities")?;
        if ids.len()!=paths.len() || ids.iter().any(String::is_empty) {return Err("Invalid mutation identities".into());}
        Some(ids)
    } else {None};
    let (trackers,total)=if bytes&&(op=="copy"||op=="move"){
        if let Some(c)=control{c.send_line(format_args!("task-phase preparing"));}
        let target_dev=fs::metadata(dest).ok().map(|m|m.dev());
        let mut budget=ProgressBudget::default();
        let mut cancelled=false;
        let mut checkpoint=||{
            let run=control.is_none_or(|c|c.boundary());
            cancelled|=!run;
            run
        };
        let plan=plan_progress(paths,op=="move",target_dev,&mut budget,&mut checkpoint);
        if cancelled{return Ok(());} // no source has started
        plan.unwrap_or_default()
    }else{(Vec::new(),0)};
    let mut done=0u64;
    let mut deletion=if op=="delete"{control.map(delete::DeleteProgress::new)}else{None};
    let mut errors = Vec::new();
    if total>0{if let Some(c)=control{c.send_line(format_args!("bytes 0 {}",total));}}
    for (i, p) in paths.iter().enumerate() {
        if control.is_some_and(|c|c.requested()!=task_control::Command::Run){if let Some(progress)=deletion.as_mut(){progress.flush();}}
        if control.is_some_and(|c| !c.boundary()) {
            // Preserve previous item errors and already emitted undo/clipboard
            // records; the GUI distinguishes acknowledged cancellation.
            break;
        }
        if let Some(drop)=drop {
            if let Err(e)=drop.check_one(i) {
                // Retain earlier item failures and receipts. This item never
                // started; leave progress at the previous attempted item.
                errors.push(format!("{p}: {e}"));
                break;
            }
        }
        let deleted_before=deletion.as_ref().map_or(0,|p|p.deleted);
        let mut cancelled_copy=false;
        let mut actual_target=None;
        let mut attempted_target=None;
        let mut link_identity=None;
        let result = match op {
            "copy" | "move" => {
                let src = Path::new(p);
                match src.file_name() {
                    Some(n) => {
                        let tracker=trackers.get(i);
                        let interval=tracker.filter(|_|total>0).map(ProgressTracker::interval);
                        let io_control=control.filter(|_|interval.is_none());
                        if let Some(c)=control{
                            let phase=match (op,interval.is_some()){
                                ("copy",true)=>"copy-known",("copy",false)=>"copy-unknown",
                                ("move",true)=>"move-known",_=>"move-unknown",
                            };
                            c.send_line(format_args!("task-phase {phase}"));
                        }
                        let mut last_report=None;
                        let dst=Path::new(dest).join(n);
                        let mut progress=|target:&Path|{
                            if let Some(tracker)=tracker.filter(|_|total>0){
                                let current=done+tracker.current(target);
                                if last_report!=Some(current){
                                    // Owner pipe failure is cancellation, not a panic
                                    // that could unwind past the live copy child.
                                    let ok=if let Some(c)=control {
                                        c.send_line(format_args!("bytes {} {}",current,total))
                                    } else {task_control::write_line(format_args!("bytes {} {}",current,total))};
                                    if ok {last_report=Some(current);}
                                }
                            }
                        };
                        // Each eligible copy has its own private staged child;
                        // earlier committed items are never rolled back. Tiny/
                        // unsupported types retain the ordinary safe boundary.
                        if let Some(control)=control.filter(|_|op=="copy") {
                            match self_copy::controlled_copy(src,&dst,interval,&mut attempted_target,control,&mut progress) {
                                Ok(self_copy::ControlledCopy::Published(target))=>{actual_target=Some(target);Ok(())}
                                Ok(self_copy::ControlledCopy::Cancelled)=>{cancelled_copy=true;Ok(())}
                                Ok(self_copy::ControlledCopy::NotApplicable)=>
                                    transfer_progress_attempt(src,&dst,false,interval,&mut attempted_target,progress,io_control).map(|target|{actual_target=Some(target);}),
                                Err(e)=>Err(e),
                            }
                        } else {
                            transfer_progress_attempt(src,&dst,op=="move",interval,&mut attempted_target,progress,io_control).map(|target|{actual_target=Some(target);})
                        }
                    },
                    None => Err("Invalid source".into()),
                }
            }
            "link" => match drop {
                Some(admitted)=>local_link::create(Path::new(p),Path::new(dest),
                        admitted.destination_identity(),admitted.source_identity(i),&mut attempted_target)
                    .map(|(target,identity)|{actual_target=Some(target);link_identity=Some(identity);}),
                None=>Err("Link requires an admitted local drop".into()),
            },
            "trash" => {
                let result=if let Some(ids)=mutation_ids.as_ref(){trash::move_checked(Path::new(p),&ids[i])}else{trash::move_record(p)};
                result.map(|(file,identity,info)|{
                    if bytes {println!("undo-trash {}",json!({"from":file,"to":p,"identity":identity,"info":info}));}
                })
            }
            "restore" | "trash-delete" => trash::change(op, p),
            "delete" => {
                let expected=mutation_ids.as_ref().map(|ids|ids[i].as_str());
                if let Some(progress)=deletion.as_mut(){delete::remove_checked_progress(Path::new(p),expected,Path::new(p),progress)}else{delete::remove_checked(Path::new(p),expected)}
            },
            _ => Err("Unknown operation".into()),
        };
        if op=="copy"||op=="move"{if let Some(c)=control{c.send_line(format_args!("task-phase finalizing"));}}
        if cancelled_copy {
            // The staged child was reaped and its private destination
            // retired; no item/undo receipt can be emitted. Any transient
            // directory/usage observation must still be invalidated.
            if let Some(target)=attempted_target.as_ref(){
                println!("changed {}",json!({"path":target.to_string_lossy(),"recursive":true}));
            }
            if total>0 { println!("bytes {} {}",done,total); }
            let _=io::stdout().flush();
            break;
        }
        let success=result.is_ok();
        if let Err(e) = result {
            errors.push(format!("{p}: {e}"));
        }
        if success{done+=trackers.get(i).map_or(0,|t|t.total);}
        if success && bytes && op == "move" {
            // Clipboard consumption is independent of whether obtaining an
            // undo identity succeeds after the move.
            println!("move-consumed {}",i);
            if let Some(moved)=actual_target.as_ref() {
                if let Ok(identity)=undo::identity(moved) {
                    println!("undo {}",json!({"from":moved.to_string_lossy(),"to":p,"identity":identity}));
                }
            }
        }
        if success && bytes && op == "copy" {
            if let Some(copied)=actual_target.as_ref() {
                if let Ok(meta)=fs::symlink_metadata(copied) {
                    if (meta.is_file()||meta.file_type().is_symlink()) && let Ok(identity)=undo::identity(copied) {
                        println!("undo-copy {}",json!({"from":copied.to_string_lossy(),"identity":identity}));
                    }
                }
            }
        }
        if success && bytes && op == "link" {
            if let (Some(link),Some(identity))=(actual_target.as_ref(),link_identity.as_ref()) {
                println!("undo-copy {}",json!({"from":link.to_string_lossy(),"identity":identity}));
            }
        }
        if !success&&bytes {
            // GNU cp/mv may leave partial destination data (or change the
            // cross-device move source) before reporting failure. No undo,
            // consumed receipt or success is emitted for this item; only
            // invalidate the touched scope, including any failed private
            // same-folder staging/publication whose exact name is unknown.
            if let Some(target)=attempted_target.as_ref(){
                if op=="move"{println!("changed {}",json!({"path":p,"recursive":true}));}
                println!("changed {}",json!({"path":target.to_string_lossy(),"recursive":true}));
            }
            // A failed controlled recursive delete may already have
            // unlinked descendants. Invalidate only if this exact item's
            // actual deletion receipt advanced; no-effect stale/denied
            // selections do not dirty the cache, and success below emits
            // the normal single recursive receipt.
            if op=="delete"&&deletion.as_ref().is_some_and(|progress|progress.deleted>deleted_before){
                println!("changed {}",json!({"path":p,"recursive":true}));
            }
        }
        if success&&bytes { match op {
            "copy"|"move"=>{if op=="move"{println!("changed {}",json!({"path":p,"recursive":true}));}if let Some(target)=actual_target.as_ref(){println!("changed {}",json!({"path":target.to_string_lossy(),"recursive":true}));}},
            "link"=>{if let Some(target)=actual_target.as_ref(){println!("changed {}",json!({"path":target.to_string_lossy(),"recursive":false}));}},
            "trash"|"delete"=>println!("changed {}",json!({"path":p,"recursive":true})),
            _=>{},
        }}
        if bytes&&total>0{println!("bytes {} {}",done,total);}
        println!("{} {}", i + 1, paths.len());
        if op=="copy" {
            if let Some(control)=control {
                // Publish the scope transition only after this item's exact
                // success/failure/invalidation and progress receipts. A
                // late Cancel after commit preserves that item and stops at
                // the next boundary, never a clean cancellation of it.
                let scope=if i+1<paths.len(){"item-boundary"}else{"final-item"};
                control.send_line(format_args!("task-scope {scope}"));
            }
        }
        let _ = io::stdout().flush();
    }
    if let Some(progress)=deletion.as_mut(){progress.flush();}
    if errors.is_empty() {
        Ok(())
    } else {
        Err(errors.join("\n"))
    }
}
fn main() -> ExitCode {
    let raw: Vec<_>=env::args_os().collect();
    let mode=raw.get(1).and_then(|s|s.to_str());
    if mode==Some("--version")&&raw.len()==2{println!("myfm 0.1.0");return ExitCode::SUCCESS;}
    if !matches!(mode,Some("--core"|"devices"|"--devices-digest-worker")){return gui::main(raw);}
    let a:Vec<String>=match raw.into_iter().map(std::ffi::OsString::into_string).collect::<Result<_,_>>(){Ok(v)=>v,Err(_)=>{eprintln!("MyFm command requires UTF-8 arguments");return ExitCode::FAILURE;}};
    match a.get(1).map(String::as_str){
        Some("devices")=>match device_host::run(&a[2..]){Ok(())=>ExitCode::SUCCESS,Err(e)=>{eprintln!("MyFm device access failed: {e}");ExitCode::FAILURE}},
        Some("--devices-digest-worker")=>match a.get(2).and_then(|s|s.parse().ok()).filter(|_|a.len()==3){Some(size) if device_host::digest_worker(size).is_ok()=>ExitCode::SUCCESS,_=>ExitCode::FAILURE},
        Some("--core")=>core_main(std::iter::once(a[0].clone()).chain(a.into_iter().skip(2)).collect()),
        _=>ExitCode::FAILURE
    }
}
fn core_main(a:Vec<String>)->ExitCode{
    let result = (|| -> Result<(), String> {
        let arg = |i: usize| {
            a.get(i)
                .map(String::as_str)
                .ok_or("Missing argument".to_string())
        };
        let ioerr = |e: io::Error| e.to_string();
        match arg(1)? {
            "scan" => {
                let p = arg(2)?;
                if p.starts_with("archive:/") {
                    archive::cancellation();archive::scan(p,a.get(3).map(String::as_str))
                } else if p.starts_with("mtp:/") {
                    mtp("list", p, "")
                } else {
                    scan(Path::new(p)).map_err(ioerr)
                }
            }
            "archive-folder-summary" | "archive-folder-summary-progress" => {archive::cancellation();archive::summarize_folder(arg(2)?,arg(3)?,arg(1)?.ends_with("-progress"))},
            "archive-locate" => {archive::cancellation();archive::locate(arg(2)?,arg(3)?)},
            "archive-transfer-paste" => {archive::cancellation();archive::transfer_paste(Path::new(arg(2)?),&a[3..])},
            "archive-member" => {archive::cancellation();archive::member(arg(2)?,Path::new(arg(3)?),a.get(4).map(String::as_str))},
            "archive-extract" => {archive::cancellation();archive::extract(arg(2)?,Path::new(arg(3)?))},
            "archive-extract-here" => {archive::cancellation();let mode=arg(4)?;if mode!="keep"&&mode!="trash"{return Err("Invalid extraction mode".into());}archive::extract_here(arg(2)?,Path::new(arg(3)?),mode=="trash",a.get(5).map(String::as_str))},
            "archive-export" => {archive::cancellation();archive::export(arg(2)?,Path::new(arg(3)?),arg(4)?,arg(5)?.parse().map_err(|_| "Invalid archive export byte budget")?,arg(6)?.parse().map_err(|_| "Invalid archive export entry budget")?,arg(7)?)},
            "archive-retire-leases" => {
                if a.len() != 3 {return Err("Invalid archive retirement arguments".into());}
                archive_retire::run(arg(2)?)
            }
            "archive-export-group" => {
                archive::cancellation();
                let root=arg(5)?;
                archive::export_group(Path::new(arg(2)?),&a[6..],arg(3)?.parse().map_err(|_|"Invalid archive export byte budget")?,arg(4)?.parse().map_err(|_|"Invalid archive export entry budget")?,root)
            },
            "archive-vfs" => {archive::cancellation();archive::mount_stream(Path::new(arg(2)?),arg(3)?,Path::new(arg(4)?))},
            "mtp-detect" => mtp("detect", "", ""),
            "mtp-session" => mtp_session::run(arg(2)?),
            "mtp-get" => mtp("get", arg(2)?, arg(3)?),
            "mtp-put" | "mtp-mkdir" | "mtp-rename" | "mtp-delete" => Err("MTP writes require an admitted mtp-session; reopen the device in MyFm".into()),
            "devices" => devices(),
            "usage" => usage::scan(Path::new(arg(2)?)).map_err(ioerr),
            "usage-session" => usage_shared::session().map_err(ioerr),
            "bulk-rename-preview" | "bulk-rename" => {
                rename::run(&a[3..], arg(2)?, arg(1)? == "bulk-rename-preview")
            }
            "properties" => properties::inspect(Path::new(arg(2)?)),
            "properties-change" => properties::change(Path::new(arg(2)?),[arg(3)?,arg(4)?,arg(5)?,arg(6)?,arg(7)?,arg(8)?,arg(9)?,arg(10)?],arg(11)?,arg(12)?),
            "privileged-probe" => access::privileged_probe(Path::new(arg(2)?)),
            "privileged-unlink" => access::privileged_unlink(Path::new(arg(2)?),[arg(3)?,arg(4)?,arg(5)?,arg(6)?]),
            "trash-state"=>{trash::state();Ok(())},
            "trash-list" => {
                trash::list(a.get(2).is_some_and(|flag|flag=="--sizes"));
                Ok(())
            }
            "trash-transfer-describe" => trash::transfer_describe(&a[2..]),
            "trash-transfer-describe-checked" => trash::transfer_describe_checked(&a[2..]),
            "trash-transfer-paste" => trash::transfer_paste(arg(2)?, arg(3)?, &a[4..]),
            "trash-transfer-paste-task" => trash::transfer_paste_controlled(arg(2)?,arg(3)?,&a[4..],Some(&task_control::Control::start())),
            "trash-folder-summary" | "trash-folder-summary-progress" => trash::summarize_folder(arg(2)?,arg(3)?,arg(4)?,arg(5)?,arg(6)?,arg(1)?.ends_with("-progress")),
            "trash-browse" => trash::browse(arg(2)?, arg(3)?, arg(4)?),
            "trash-browse-receipts" => trash::browse_receipts(arg(2)?, arg(3)?, arg(4)?, arg(5)?),
            "trash-browse-transfer-receipts" => trash::browse_transfer_receipts(arg(2)?, arg(3)?, arg(4)?, arg(5)?),
            "trash-browse-preview" => {let mode=arg(5)?;if mode!="prefix"&&mode!="full"{return Err("Invalid Trash preview mode".into());}trash::browse_preview(arg(2)?,arg(3)?,arg(4)?,mode=="full")},
            "trash-browse-preview-checked" => {let mode=arg(5)?;if mode!="prefix"&&mode!="full"{return Err("Invalid Trash preview mode".into());}trash::browse_preview_checked(arg(2)?,arg(3)?,arg(4)?,mode=="full",arg(6)?,arg(7)?)},
            "restore" | "trash-delete" => trash::change(arg(1)?, arg(2)?),
            "trash-empty" => trash::empty(),
            "trash-delete-task" => trash::delete_snapshot_task(),
            "trash-restore-task" => trash::restore_snapshot_task(),
            "trash-watch" => {
                trash::watch_paths();
                Ok(())
            }
            "mount" | "unmount" => {
                let op = arg(1)?;
                let dev = arg(2)?;
                if !canonical_device_path(dev) {
                    return Err("Invalid device".into());
                }
                let devices=device_list()?;
                let device=devices.iter().find(|d|d["path"]==dev).ok_or_else(||"Device no longer available".to_owned())?;
                if device["protected"]==true{return Err("Protected system mount".into());}
                let mounted=device["mount"].as_str().is_some_and(|p|!p.is_empty());
                if (op=="mount"&&mounted)||(op=="unmount"&&!mounted){return Err("Device mount state changed".into());}
                print!("{}", run("udisksctl", &[op, "-b", dev])?);
                Ok(())
            }
            "eject" => {
                let dev=arg(2)?;
                if !canonical_device_path(dev){return Err("Invalid device".into());}
                // Re-read current topology just before acting; no UI-supplied
                // parent device or stale mount state is trusted.
                let devices=device_list()?;
                let row=devices.iter().find(|d|d["path"]==dev&&d["eject_ready"]==true&&d["protected"]!=true)
                    .ok_or_else(||"Unmount all partitions on this removable device before ejecting".to_owned())?;
                let target=row["eject_target"].as_str().filter(|p|canonical_device_path(p)).ok_or_else(||"Invalid removal target".to_owned())?;
                match row["eject_kind"].as_str(){
                    Some("usb")=>print!("{}",run("udisksctl",&["power-off","-b",target])?),
                    // Never let eject itself unmount a filesystem or other
                    // partitions: the explicit unmount action is separate.
                    Some("optical")=>print!("{}",run("eject",&["--no-unmount","--no-partitions-unmount","--cdrom",target])?),
                    _=>return Err("Device does not support safe removal".into()),
                }
                Ok(())
            }
            "mkdir" => fs::create_dir(arg(2)?).map_err(ioerr),
            "search-session" => search::session(Path::new(arg(2)?)),
            "search" => search::once(Path::new(arg(2)?),arg(3)?),
            "terminal" => {
                let term = env::var("TERMINAL").unwrap_or_else(|_| "myterm".into());
                Command::new(term)
                    .current_dir(arg(2)?)
                    .spawn()
                    .map_err(ioerr)?;
                Ok(())
            }
            "archive" => {archive::cancellation();archive::compress(Path::new(arg(2)?),Path::new(arg(3)?),&a[4..])},
            "archive-list" => {
                let status = Command::new("bsdtar")
                    .args(["-tf", arg(2)?])
                    .status()
                    .map_err(ioerr)?;
                if status.success() {
                    Ok(())
                } else {
                    Err("Cannot read archive".into())
                }
            }
            "extract" => {
                let archive = Path::new(arg(2)?).canonicalize().map_err(ioerr)?;
                let dest = Path::new(arg(3)?);
                fs::create_dir(dest).map_err(ioerr)?;
                let status = Command::new("bsdtar")
                    .args(["-xf"])
                    .arg(archive)
                    .args(["--no-same-owner", "--no-same-permissions", "-k", "-C"])
                    .arg(dest)
                    .status()
                    .map_err(ioerr)?;
                if status.success() {
                    Ok(())
                } else {
                    Err("Extraction incomplete; partial files retained".into())
                }
            }
            "chmod" => properties::chmod(Path::new(arg(2)?),arg(3)?),
            "new-file" => fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(arg(2)?)
                .map(|_| ())
                .map_err(ioerr),
            "folder-color" => {
                let dir = Path::new(arg(2)?);
                let icon = arg(3)?;
                if !dir.is_dir()
                    || !icon.starts_with("folder")
                    || !icon.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
                {
                    return Err("Invalid folder or icon".into());
                }
                let file = dir.join(".directory");
                if fs::symlink_metadata(&file).is_ok_and(|m| !m.is_file()) {
                    return Err("Invalid .directory file".into());
                }
                let old = match fs::read_to_string(&file) {
                    Ok(s) => s,
                    Err(e) if e.kind() == io::ErrorKind::NotFound => String::new(),
                    Err(e) => return Err(e.to_string()),
                };
                let mut lines = Vec::new();
                let mut group = false;
                let mut found = false;
                for line in old.lines() {
                    if line.starts_with('[') {
                        if group && !found {
                            lines.push(format!("Icon={icon}"));
                            found = true;
                        }
                        group = line == "[Desktop Entry]";
                    }
                    if group && line.starts_with("Icon=") {
                        if !found {
                            lines.push(format!("Icon={icon}"));
                            found = true;
                        }
                    } else {
                        lines.push(line.to_owned());
                    }
                }
                if !found {
                    if !group {
                        lines.push("[Desktop Entry]".into());
                    }
                    lines.push(format!("Icon={icon}"));
                }
                fs::write(file, lines.join("\n") + "\n").map_err(ioerr)
            }
            "batch" => batch(arg(2)?, arg(3)?, &a[4..]),
            "batch-progress" => batch_impl(arg(2)?,arg(3)?,&a[4..],true,None),
            "batch-task" => batch_impl(arg(2)?,arg(3)?,&a[4..],true,Some(&task_control::Control::start())),
            "mutation-batch-task" => {
                use std::io::BufRead;
                const LIMIT:u64=32*1024*1024;
                if a.len()!=2{return Err("Unexpected mutation arguments".into());}
                let mut raw=Vec::new();io::stdin().lock().take(LIMIT+1).read_until(b'\n',&mut raw).map_err(ioerr)?;
                if raw.len() as u64>LIMIT||raw.last()!=Some(&b'\n'){return Err("Missing or oversized mutation receipt".into());}
                let mut receipt:Value=serde_json::from_slice(&raw).map_err(|_|"Invalid mutation receipt")?;drop(raw);
                let obj=receipt.as_object_mut().filter(|v|v.len()==3).ok_or("Invalid mutation receipt fields")?;
                let op=obj.remove("op").and_then(|v|v.as_str().map(str::to_owned)).filter(|v|matches!(v.as_str(),"delete"|"trash")).ok_or("Invalid mutation operation")?;
                let paths:Vec<String>=serde_json::from_value(obj.remove("paths").ok_or("Missing mutation paths")?).map_err(|_|"Invalid mutation paths")?;
                let ids:Vec<String>=serde_json::from_value(obj.remove("identities").ok_or("Missing mutation identities")?).map_err(|_|"Invalid mutation identities")?;
                let mut seen=std::collections::HashSet::with_capacity(paths.len());
                if paths.is_empty()||paths.len()!=ids.len()||ids.iter().any(|id|id.is_empty()||id.len()>160)||paths.iter().any(|p|!Path::new(p).is_absolute()||Path::new(p).file_name().is_none()||p.contains('\0')||!seen.insert(p)) {return Err("Invalid or duplicate mutation selection".into());}
                drop(seen);let dest=serde_json::to_string(&ids).map_err(|e|e.to_string())?;drop(ids);
                batch_impl(&op,&dest,&paths,true,Some(&task_control::Control::start()))
            },
            "linked-copy-stage" => {
                if a.len()!=2{return Err("Unexpected linked copy stage arguments".into());}
                linked_copy_stage::run(&mut io::stdin().lock(),&mut io::stdout().lock())
            },
            "virtual-drop-task" => {
                if a.len()!=2{return Err("Unexpected virtual drop arguments".into());}
                let drop=drop_ingress::VirtualDrop::read_stdin()?;
                let dest=drop.pin_destination()?;
                if drop.kind=="archive"{
                    archive::cancellation();archive::transfer_paste_checked(&dest,&drop.rows)
                }else{
                    trash::transfer_paste_checked(&drop.op,&dest,&drop.rows,&task_control::Control::start())
                }
            },
            "drop-batch-task" | "queued-batch-task" => {
                if a.len()!=2 {return Err("Unexpected transfer arguments".into());}
                let drop=if arg(1)?=="queued-batch-task"{drop_ingress::Drop::read_queued_stdin()?}else{drop_ingress::Drop::read_stdin()?};
                batch_impl_admitted(&drop.op,&drop.dest,&drop.paths,true,Some(&task_control::Control::start()),Some(&drop))
            },
            "identity" => {
                println!("{}", undo::identity(Path::new(arg(2)?))?);
                Ok(())
            }
            "rename-record" => {
                let source = Path::new(arg(2)?);
                let destination = Path::new(arg(3)?);
                undo::rename_record(source, destination)
            }
            "undo-move" => undo::reverse(Path::new(arg(2)?), Path::new(arg(3)?), arg(4)?),
            "undo-copy" => undo::uncopy(Path::new(arg(2)?), arg(3)?),
            "undo-trash" => trash::undo_restore(arg(2)?,arg(3)?,arg(4)?,arg(5)?),
            "undo-trash-nested" => trash::undo_nested_move(arg(2)?),
            "undo-trash-cross-mount" => {if a.len()!=2{return Err("Unexpected cross-mount undo arguments".into());}trash::undo_cross_mount_move()},
            "undo-trash-nested-cross" => {if a.len()!=2{return Err("Unexpected nested cross-mount undo arguments".into());}trash::undo_nested_cross_mount_move()},
            "rename" => {
                let s = std::ffi::CString::new(arg(2)?).map_err(|e| e.to_string())?;
                let d = std::ffi::CString::new(arg(3)?).map_err(|e| e.to_string())?;
                if unsafe {
                    libc::renameat2(
                        libc::AT_FDCWD,
                        s.as_ptr(),
                        libc::AT_FDCWD,
                        d.as_ptr(),
                        libc::RENAME_NOREPLACE,
                    )
                } == 0
                {
                    Ok(())
                } else {
                    Err(io::Error::last_os_error().to_string())
                }
            }
            "copy" => transfer(Path::new(arg(2)?), Path::new(arg(3)?), false),
            "device-trash-checked" => {if a.len()!=4{return Err("Invalid checked Trash arguments".into());}trash::move_checked(Path::new(arg(2)?),arg(3)?)?;Ok(())},
            "trash" => {
                trash::move_record(arg(2)?)?;
                Ok(())
            }
            "text" => {
                let mut f = fs::File::open(arg(2)?).map_err(ioerr)?;
                let mut buf = Vec::new();
                Read::by_ref(&mut f)
                    .take(65536)
                    .read_to_end(&mut buf)
                    .map_err(ioerr)?;
                io::stdout().write_all(&buf).map_err(ioerr)
            }
            _ => Err("Unknown command".into()),
        }
    })();
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod progress_planning_tests {
    use super::*;
    // Synthetic project-local trees only; caller runs these under private
    // cwd/HOME. Individual budget failures avoid a large fixture.
    struct Fixture(PathBuf);
    impl Fixture {
        fn new()->Self {
            let parent=std::env::current_dir().unwrap().join(".tmp");
            fs::create_dir_all(&parent).unwrap();
            let nonce=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let root=parent.join(format!("progress-plan-{}-{nonce}",std::process::id()));
            fs::create_dir(&root).unwrap();
            Self(root)
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}
    }
    #[test]
    fn unknown_copy_process_io_parser_is_exact(){
        assert_eq!(parse_copy_io("rchar: 123\nwchar: 456\nread_bytes: 0\n"),Some((123,456)));
        assert_eq!(parse_copy_io("rchar: 0\nwchar: 0\n"),Some((0,0)));
        for text in ["rchar: 1\n","rchar: 1\nrchar: 2\nwchar: 3\n","rchar: 18446744073709551616\nwchar: 1\n","rchar: -1\nwchar: 1\n"]{
            assert_eq!(parse_copy_io(text),None,"{text}");
        }
    }
    #[test]
    fn progress_planning_bounds_empty_dirs_depth_and_names() {
        let fixture=Fixture::new();
        let root=&fixture.0;
        for i in 0..3{fs::create_dir(root.join(format!("empty-{i}"))).unwrap();}
        let mut budget=ProgressBudget{entries:PROGRESS_SCAN_ENTRIES-2,names:0};
        assert!(ProgressTracker::new(root,&mut budget,&mut ||true).is_none());
        assert_eq!(budget.entries,PROGRESS_SCAN_ENTRIES);
        let mut budget=ProgressBudget{entries:0,names:PROGRESS_SCAN_NAMES};
        assert!(ProgressTracker::new(root,&mut budget,&mut ||true).is_none());
        assert_eq!(budget.entries,0);
        let mut deep=root.join("deep");
        fs::create_dir(&deep).unwrap();
        for _ in 0..=PROGRESS_SCAN_DEPTH {
            deep.push("d");
            fs::create_dir(&deep).unwrap();
        }
        assert!(ProgressTracker::new(root,&mut ProgressBudget::default(),&mut ||true).is_none());
    }
    #[test]
    fn progress_planning_counts_selected_roots_without_descendants() {
        let fixture=Fixture::new();
        let file=fixture.0.join("file");
        let empty=fixture.0.join("empty");
        let link=fixture.0.join("link");
        fs::write(&file,b"exact").unwrap();
        fs::create_dir(&empty).unwrap();
        std::os::unix::fs::symlink(&file,&link).unwrap();
        let paths=[&file,&empty,&link].map(|p|p.to_str().unwrap().to_owned());
        let mut budget=ProgressBudget{entries:PROGRESS_SCAN_ENTRIES-2,names:0};
        assert!(plan_progress(&paths,false,None,&mut budget,&mut ||true).is_none());
        assert_eq!(budget.entries,PROGRESS_SCAN_ENTRIES);
        let mut budget=ProgressBudget::default();
        let (trackers,total)=plan_progress(&paths,false,None,&mut budget,&mut ||true).unwrap();
        assert_eq!(budget.entries,3);
        assert_eq!(trackers.len(),3);
        assert_eq!(total,5);
        assert!(fs::symlink_metadata(&link).unwrap().file_type().is_symlink());
    }
    #[test]
    fn progress_planning_checkpoint_stops_before_more_entries() {
        let fixture=Fixture::new();
        for i in 0..3{fs::create_dir(fixture.0.join(format!("empty-{i}"))).unwrap();}
        let mut budget=ProgressBudget{entries:PROGRESS_CHECKPOINT-1,names:0};
        let mut calls=0;
        assert!(ProgressTracker::new(&fixture.0,&mut budget,&mut ||{calls+=1;false}).is_none());
        assert_eq!(calls,1);
        assert_eq!(budget.entries,PROGRESS_CHECKPOINT);
        assert_eq!(fs::read_dir(&fixture.0).unwrap().count(),3);
    }
}

#[cfg(test)]
mod device_icon_tests {
    use super::*;
    #[test]
    fn device_artwork_tracks_media_not_just_mount_state() {
        assert_eq!(device_icon("/dev/nvme0n1p5","part","nvme",Some(false),false,"/"),"drive-harddisk-root");
        assert_eq!(device_icon("/dev/sda1","part","usb",Some(false),true,""),"drive-removable-media-usb-pendrive");
        assert_eq!(device_icon("/dev/sda1","part","usb",Some(true),true,"/mnt/backup"),"drive-harddisk-usb");
        assert_eq!(device_icon("/dev/mmcblk0p1","part","",None,true,""),"media-flash-sd-mmc");
        assert_eq!(device_icon("/dev/sr0","rom","sata",None,true,""),"drive-optical");
        assert_eq!(device_icon("/dev/mapper/private","crypt","sata",Some(true),false,""),"drive-harddisk-encrypted");
        assert_eq!(device_icon("/dev/sda2","part","sata",Some(true),false,""),"drive-harddisk");
        assert_eq!(block_bool(&json!("1")),Some(true));
        assert_eq!(block_bool(&json!(0)),Some(false));
    }
}
