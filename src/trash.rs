use serde_json::{Value, json};
mod nested_move;
mod cross_mount_verify;
mod cross_mount_move;
#[cfg(test)]
mod cross_mount_verify_tests;
use std::{
    collections::{HashMap,HashSet},
    env, fs, io,
    os::unix::{
        ffi::{OsStrExt, OsStringExt},
        fs::{MetadataExt, PermissionsExt},
    },
    path::{Path, PathBuf},
};
fn mount_id(file:&fs::File)->Result<u64,String>{
    crate::mount_id::mount_id(file).map_err(|e|e.to_string())?.ok_or_else(||"Cannot identify Trash mount".into())
}
fn mounts()->Result<HashMap<u64,PathBuf>,String>{
    let data=fs::read("/proc/self/mountinfo").map_err(|e|e.to_string())?;
    Ok(data.split(|&b|b==b'\n').filter_map(|line|{
        let mut fields=line.split(|&b|b==b' ');
        let id=std::str::from_utf8(fields.next()?).ok()?.parse().ok()?;
        Some((id,crate::delete::mount_path(fields.nth(3)?)))
    }).collect())
}
fn private_dir(file:&fs::File)->bool{
    file.metadata().is_ok_and(|m|m.is_dir()&&m.uid()==unsafe{libc::geteuid()}&&m.mode()&0o077==0)
}
fn owner_controlled(file:&fs::File)->bool{
    file.metadata().is_ok_and(|m|m.is_dir()&&m.uid()==unsafe{libc::geteuid()}&&m.mode()&0o022==0)
}
// Desktop tools may create 0755 Trash below a 0700 ~/.local. Walk pinned
// ancestors up to the first private directory. A volume root must itself be private.
fn safe_root(root:&fs::File,home:bool)->bool{
    use std::os::fd::AsRawFd;
    if private_dir(root){return true;}
    if !home||!owner_controlled(root){return false;}
    let Ok(id)=mount_id(root) else{return false;};
    let Ok(mut current)=root.try_clone() else{return false;};
    for _ in 0..128{
        let Ok(parent)=browse_open(current.as_raw_fd(),Path::new(".."),true,false) else{return false;};
        if mount_id(&parent).ok()!=Some(id)||!owner_controlled(&parent){return false;}
        if private_dir(&parent){return true;}
        current=parent;
    }
    false
}
// Create only below a pinned directory. Cross-mount and symlink children are refused.
fn ensure_dir(parent:&fs::File,name:&std::ffi::OsStr)->Result<fs::File,String>{
    use std::os::fd::AsRawFd;
    let n=std::ffi::CString::new(name.as_bytes()).map_err(|e|e.to_string())?;
    if unsafe{libc::mkdirat(parent.as_raw_fd(),n.as_ptr(),0o700)}!=0 {
        let err=io::Error::last_os_error();
        if err.kind()!=io::ErrorKind::AlreadyExists{return Err(err.to_string());}
    }
    let child=crate::delete::open_child(parent,name)?;
    if !owner_controlled(&child){return Err("Trash directories must be owned by this user and writable only by them".into());}
    Ok(child)
}
fn volume_root(top:&Path)->PathBuf{
    let shared=top.join(".Trash");
    let uid=unsafe{libc::geteuid()};
    if fs::symlink_metadata(&shared).is_ok_and(|m|m.is_dir()&&m.mode()&0o1000!=0){
        shared.join(uid.to_string())
    }else{top.join(format!(".Trash-{uid}"))}
}
fn destination(path:&Path)->Result<(PathBuf,Option<PathBuf>),String>{
    let parent=browse_open(libc::AT_FDCWD,path.parent().ok_or("Missing parent")?,true,false)?;
    let id=mount_id(&parent)?;
    let home=home();
    if !home.is_absolute()||home.components().any(|c|matches!(c,std::path::Component::ParentDir)){
        return Err("Invalid home Trash location".into());
    }
    let base=home.parent().ok_or("Missing Trash parent")?;
    let existing=base.ancestors().find(|p|fs::symlink_metadata(p).is_ok()).ok_or("Cannot locate home Trash")?;
    let mut handle=browse_open(libc::AT_FDCWD,existing,true,false)?;
    let (root,volume)=if mount_id(&handle)?==id {
        if home.starts_with(path)||path.starts_with(&home){return Err("Cannot trash the Trash itself or its contents".into());}
        for name in base.strip_prefix(existing).unwrap().iter(){handle=ensure_dir(&handle,name)?;}
        (home,None)
    }else{
        #[cfg(any(test, feature="native-qa"))]
        if env::var_os("MYFM_TEST_TRASH_HOME_ONLY").is_some(){return Err("No Trash on this mount".into());}
        let top=mounts()?.remove(&id).ok_or("Cannot identify source mount")?;
        let root=volume_root(&top);
        if !path.starts_with(&top)||root.starts_with(path)||path.starts_with(&root){
            return Err("Invalid volume Trash source".into());
        }
        handle=browse_open(libc::AT_FDCWD,root.parent().unwrap(),true,false)?;
        if mount_id(&handle)?!=id{return Err("Trash is on a different mount".into());}
        (root,Some(top))
    };
    let dir=ensure_dir(&handle,root.file_name().unwrap())?;
    if !safe_root(&dir,volume.is_none()){return Err("Trash needs a private location".into());}
    for sub in ["files","info"]{ensure_dir(&dir,sub.as_ref())?;}
    Ok((root,volume))
}

pub fn move_record(path:&str)->Result<(String,String,String),String>{
    let path=std::path::absolute(path).map_err(|e|e.to_string())?;
    move_checked(&path,&crate::undo::identity(&path)?)
}
pub fn move_checked(path:&Path,expected:&str)->Result<(String,String,String),String>{
    if !path.is_absolute()||path.components().any(|c|matches!(c,std::path::Component::ParentDir)){
        return Err("Invalid Trash source".into());
    }
    let meta=fs::symlink_metadata(path).map_err(|e|e.to_string())?;
    if browse_identity(&meta)!=expected{return Err("Source changed before Trash".into());}
    if meta.is_dir(){crate::delete::guard_mounts(path)?;}
    let target=destination(path).map_err(|e|format!("No safe Trash on this volume. Source retained. {e}"))?;
    move_in(path,expected,vec![target])
}
pub fn move_record_checked(path:&str,expected:Option<&str>)->Result<Option<(String,String)>,String>{
    let result=if let Some(id)=expected{
        let source=Path::new(path);
        if !fs::symlink_metadata(source).is_ok_and(|m|m.is_file()){return Err("Archive changed before Trash".into());}
        move_checked(source,id)?
    }else{move_record(path)?};
    Ok(Some((result.0,result.1)))
}
fn move_in(path: &Path, expected: &str, candidates:Vec<(PathBuf,Option<PathBuf>)>) -> Result<(String,String,String),String> {
    move_in_boundaries(path,expected,candidates,||{},||{})
}
fn move_in_boundaries(path:&Path,expected:&str,candidates:Vec<(PathBuf,Option<PathBuf>)>,
    before_rename:impl FnOnce(),after_rename:impl FnOnce())->Result<(String,String,String),String>{
    use std::{io::{Read,Seek,SeekFrom,Write},os::{fd::AsRawFd,unix::fs::OpenOptionsExt}};
    if !path.is_absolute() || path.components().any(|c|matches!(c,std::path::Component::ParentDir)) {
        return Err("Invalid checked Trash source".into());
    }
    let name=path.file_name().ok_or("Missing source filename")?;
    let parent_path=path.parent().ok_or("Missing source parent")?;
    let parent=browse_open(libc::AT_FDCWD,parent_path,true,false)?;
    let original=crate::delete::open_child(&parent,name)?;
    let meta=original.metadata().map_err(|e|e.to_string())?;
    if browse_identity(&meta)!=expected {return Err("Source changed before Trash".into());}
    let stamp=detached_stamp(&meta);
    let mount=mount_id(&parent)?;
    let mut destination=None;
    for (root,volume) in candidates{
        let Ok(handle)=browse_open(libc::AT_FDCWD,&root,true,false) else{continue;};
        if !safe_root(&handle,volume.is_none())||mount_id(&handle).ok()!=Some(mount){continue;}
        let Ok(files)=crate::delete::open_child(&handle,std::ffi::OsStr::new("files")) else{continue;};
        let Ok(info)=crate::delete::open_child(&handle,std::ffi::OsStr::new("info")) else{continue;};
        if !owner_controlled(&files)||!owner_controlled(&info)||mount_id(&files).ok()!=Some(mount)||mount_id(&info).ok()!=Some(mount){continue;}
        let is_home=volume.is_none();
        let original_path=if let Some(volume)=volume{
            let Ok(relative)=path.strip_prefix(&volume) else{continue;};
            if relative.as_os_str().is_empty(){continue;} relative.to_path_buf()
        }else{path.to_path_buf()};
        destination=Some((root,handle,files,info,original_path,is_home));break;
    }
    let (root,root_handle,files,info,original_path,is_home)=destination.ok_or("No existing private Trash directory on this mount; source retained")?;
    let mut escaped=String::new();
    for &b in original_path.as_os_str().as_bytes(){
        if b.is_ascii_alphanumeric()||matches!(b,b'/'|b'-'|b'_'|b'.'|b'~'){escaped.push(char::from(b));}
        else{use std::fmt::Write as _;let _=write!(escaped,"%{b:02X}");}
    }
    let date={
        let now=unsafe{libc::time(std::ptr::null_mut())};
        let mut tm=std::mem::MaybeUninit::<libc::tm>::zeroed();let mut out=[0u8;32];
        if unsafe{libc::localtime_r(&now,tm.as_mut_ptr())}.is_null(){return Err("Cannot determine Trash deletion time".into());}
        let n=unsafe{libc::strftime(out.as_mut_ptr().cast(),out.len(),c"%Y-%m-%dT%H:%M:%S".as_ptr(),tm.as_ptr())};
        if n==0{return Err("Cannot format Trash deletion time".into());}
        std::str::from_utf8(&out[..n]).map_err(|e|e.to_string())?.to_owned()
    };
    // Freedesktop Trash reserves the normal info name first with O_EXCL.
    // The only payload move is directly from its original name into files/.
    // Process interruption before that atomic rename leaves the original in
    // place; interruption after it leaves a normal Trash pair.
    let absent=|p:&Path|match fs::symlink_metadata(p){
        Ok(_)=>Ok(false),
        Err(e) if e.kind()==io::ErrorKind::NotFound=>Ok(true),
        Err(e)=>Err(format!("Cannot verify Trash filename absence: {e}")),
    };
    let same_dir=|a:&fs::File,b:&fs::File|a.metadata().ok().zip(b.metadata().ok())
        .is_some_and(|(x,y)|x.is_dir()&&y.is_dir()&&(x.dev(),x.ino())==(y.dev(),y.ino()));
    let visible_parent=||browse_open(libc::AT_FDCWD,parent_path,true,false)
        .is_ok_and(|current|same_dir(&parent,&current)&&mount_id(&current).ok()==Some(mount));
    let visible_trash=||browse_open(libc::AT_FDCWD,&root,true,false).is_ok_and(|current|
        same_dir(&root_handle,&current)&&safe_root(&current,is_home)&&mount_id(&current).ok()==Some(mount)&&
        crate::delete::open_child(&current,std::ffi::OsStr::new("files")).is_ok_and(|f|same_dir(&files,&f)&&owner_controlled(&f)&&mount_id(&f).ok()==Some(mount))&&
        crate::delete::open_child(&current,std::ffi::OsStr::new("info")).is_ok_and(|f|same_dir(&info,&f)&&owner_controlled(&f)&&mount_id(&f).ok()==Some(mount)));
    let source=held_path(&parent).join(name);
    let source_matches=||visible_parent()&&fs::symlink_metadata(&source).is_ok_and(|m|browse_identity(&m)==expected)&&
        original.metadata().is_ok_and(|m|browse_identity(&m)==expected);
    if !source_matches()||!visible_trash(){return Err("Source or Trash changed; source retained".into());}
    let mut reserved=None;
    for attempt in 0..16{
        let unique=if attempt==0{
            if let Some(n)=name.to_str().filter(|n|n.len()<=245){n.to_owned()}else{
                continue
            }
        }else{
            let mut nonce=[0u8;16];fs::File::open("/dev/urandom").and_then(|mut f|f.read_exact(&mut nonce)).map_err(|e|e.to_string())?;
            let mut text=String::from("myfm-");use std::fmt::Write as _;for byte in nonce{let _=write!(text,"{byte:02x}");}text
        };
        let target=held_path(&files).join(&unique);
        if !absent(&target)?{continue;}
        let info_name=format!("{unique}.trashinfo");let target_info=held_path(&info).join(&info_name);
        let meta_file=match fs::OpenOptions::new().read(true).write(true).create_new(true).mode(0o600)
            .custom_flags(libc::O_NOFOLLOW|libc::O_CLOEXEC).open(&target_info){
            Ok(f)=>f,Err(e) if e.kind()==io::ErrorKind::AlreadyExists=>continue,
            Err(e)=>return Err(format!("Cannot reserve Trash metadata: {e}; source retained")),
        };
        reserved=Some((unique,target,target_info,meta_file));break;
    }
    let (unique,target,target_info,meta_file)=reserved.ok_or("Cannot reserve a unique normal Trash name; source retained")?;
    let own_metadata=||meta_file.metadata().ok().filter(|m|m.is_file()).map(|m|browse_identity(&m));
    let exact_metadata=|identity:&str|own_metadata().as_deref()==Some(identity)&&
        fs::symlink_metadata(&target_info).is_ok_and(|m|m.is_file()&&browse_identity(&m)==identity);
    let clean_info=|id:&str|->bool{
        visible_trash()&&absent(&target).ok()==Some(true)&&exact_metadata(id)&&
            crate::delete::remove_checked(&target_info,Some(id)).is_ok()
    };
    let retained=|message:&str,id:Option<&str>|->String{
        if id.is_some_and(|id|clean_info(id)){format!("{message}; no source payload moved by MyFM")}
        else{format!("{message}; no source payload moved by MyFM, ordinary Trash metadata left untouched; inspect normal Trash")}
    };
    let created_id=own_metadata().ok_or_else(||retained("Cannot identify reserved Trash metadata",None))?;
    if !visible_trash()||absent(&target).ok()!=Some(true)||!exact_metadata(&created_id){
        return Err(retained("Trash name changed after metadata reservation",Some(&created_id)));
    }
    let expected_text=format!("[Trash Info]\nPath={escaped}\nDeletionDate={date}\n");
    if let Err(e)=(&meta_file).write_all(expected_text.as_bytes()){
        // A failed partial write has no sealed complete metadata identity.
        // Leave the ordinary orphan rather than guess at its current owner.
        return Err(retained(&format!("Cannot write Trash metadata: {e}"),None));
    }
    let info_id=own_metadata().ok_or_else(||retained("Cannot identify written Trash metadata",None))?;
    let mut readback=Vec::new();
    if (&meta_file).seek(SeekFrom::Start(0)).and_then(|_|(&meta_file).take(expected_text.len() as u64+1).read_to_end(&mut readback)).is_err()||
        readback.as_slice()!=expected_text.as_bytes()||!exact_metadata(&info_id){
        return Err(retained("Trash metadata changed while writing",None));
    }
    if let Err(e)=meta_file.sync_all(){return Err(retained(&format!("Cannot synchronize Trash metadata: {e}"),Some(&info_id)));}
    // Persist the metadata directory entry before any payload mutation.
    let info_directory=match fs::File::open(held_path(&info)){
        Ok(f) if same_dir(&info,&f)=>f,_=>return Err(retained("Cannot reopen exact Trash metadata directory",Some(&info_id))),
    };
    if let Err(e)=info_directory.sync_all(){return Err(retained(&format!("Cannot synchronize Trash metadata directory: {e}"),Some(&info_id)));}
    let source_name=std::ffi::CString::new(name.as_bytes()).map_err(|_|retained("Invalid source filename",Some(&info_id)))?;
    let target_name=std::ffi::CString::new(unique.as_bytes()).map_err(|_|retained("Invalid Trash filename",Some(&info_id)))?;
    before_rename();
    if meta.is_dir(){crate::delete::guard_mounts(&source).map_err(|e|retained(&e,Some(&info_id)))?;}
    if !source_matches()||!visible_trash()||!exact_metadata(&info_id)||absent(&target).ok()!=Some(true){
        return Err(retained("Source or Trash publication changed before move",Some(&info_id)));
    }
    // Linux has no compare-inode-and-rename primitive. Recheck the held
    // source immediately before the descriptor-relative no-replace move;
    // never mutate an unexpected inode during recovery.
    if unsafe{libc::renameat2(parent.as_raw_fd(),source_name.as_ptr(),files.as_raw_fd(),target_name.as_ptr(),libc::RENAME_NOREPLACE)}!=0{
        return Err(retained(&format!("Cannot publish Trash file: {}",io::Error::last_os_error()),Some(&info_id)));
    }
    after_rename();
    let real=root.join("files").join(&unique);
    let moved_matches=||fs::symlink_metadata(&target).is_ok_and(|m|detached_stamp(&m)==stamp)&&
        original.metadata().is_ok_and(|m|detached_stamp(&m)==stamp);
    if !moved_matches(){
        return Err(format!("Trash publication changed; no recovery mutation performed; inspect {}",real.display()));
    }
    if !visible_trash()||!exact_metadata(&info_id){
        // Only the exact originally selected inode may be returned to its
        // still-visible empty original name, without replacing anything.
        if visible_parent()&&absent(&source).ok()==Some(true)&&moved_matches()&&
            unsafe{libc::renameat2(files.as_raw_fd(),target_name.as_ptr(),parent.as_raw_fd(),source_name.as_ptr(),libc::RENAME_NOREPLACE)}==0&&
            fs::symlink_metadata(&source).is_ok_and(|m|detached_stamp(&m)==stamp){
            let _=clean_info(&info_id);
            return Err("Trash metadata or directory changed after move; exact source restored".into());
        }
        return Err(format!("Trash publication changed after move; data retained at its moved location; inspect {}",real.display()));
    }
    let id=original.metadata().map_err(|e|e.to_string()).map(|m|browse_identity(&m))?;
    if !visible_parent()||!visible_trash()||!exact_metadata(&info_id)||
        !fs::symlink_metadata(&target).is_ok_and(|m|browse_identity(&m)==id&&detached_stamp(&m)==stamp){
        return Err(format!("Trash publication changed during receipt; data retained at its moved location; inspect {}",real.display()));
    }
    Ok((real.to_str().ok_or("Invalid Trash path")?.to_owned(),id,info_id))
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
            let hex = b.get(i + 1..i + 3)?;
            if !hex.iter().all(u8::is_ascii_hexdigit) {return None;}
            let h = std::str::from_utf8(hex).ok()?;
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
    #[cfg(any(test, feature="native-qa"))]
    if env::var_os("MYFM_TEST_TRASH_HOME_ONLY").is_some(){return out;}
    if let Ok(table)=mounts(){
        for mount in table.into_values(){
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
// FreeDesktop Trash specification §6: a relative Path is based on the
// Trash parent for home Trash, or the top directory for a mounted volume.
// Ignore repeated keys after the first, even if the first is malformed.
fn parse_trash_info<'a>(info:&'a str,base:&Path)->Option<(PathBuf,&'a str)>{
    let mut lines=info.lines();
    if lines.next()? != "[Trash Info]" {return None;}
    let(mut encoded,mut date)=(None,None);
    for line in lines {
        if encoded.is_none(){encoded=line.strip_prefix("Path=");}
        if date.is_none(){date=line.strip_prefix("DeletionDate=");}
        if encoded.is_some()&&date.is_some(){break;}
    }
    let mut original=decode(encoded?)?;
    if original.as_os_str().is_empty()||original.file_name().is_none()||
        original.components().any(|c|matches!(c,std::path::Component::ParentDir)){return None;}
    if !original.is_absolute(){
        if !base.is_absolute()||base.components().any(|c|matches!(c,std::path::Component::ParentDir)){return None;}
        original=base.join(original);
    }
    // Some damaged older records lack the non-authoritative date; retain
    // their safely resolved path and show an unknown date for recovery.
    Some((original,date.unwrap_or_default()))
}
// Full listing and exact single-item lookup use the same metadata parser and
// bounded read/identity checks. The latter does not enumerate Trash names.
fn read_trash_row(root:&Path,file:&Path,info_path:&Path,mount:Option<&Path>,meta:&fs::Metadata,
                  info_meta:&fs::Metadata,mut handle:fs::File)->Option<Value>{
    use std::io::Read;
    if !info_meta.is_file()||info_meta.len()>65536{return None;}
    let info_id=browse_identity(info_meta);
    if !handle.metadata().is_ok_and(|m|m.is_file()&&browse_identity(&m)==info_id){return None;}
    let mut info=String::new();
    if (&mut handle).take(65537).read_to_string(&mut info).is_err()||info.len()>65536{return None;}
    if !handle.metadata().is_ok_and(|m|browse_identity(&m)==info_id)
        || !fs::symlink_metadata(info_path).is_ok_and(|m|browse_identity(&m)==info_id){return None;}
    let (original,date)=parse_trash_info(&info,mount.or_else(||root.parent())?)?;
    if original.to_str().is_none()||file.to_str().is_none(){return None;}
    Some(json!({"name":original.file_name().unwrap_or_default().to_string_lossy(),"original":original,"date":date,
        "volume":mount,"file":file,"info":info_path,"size":meta.size(),"dir":meta.is_dir(),"symlink":meta.file_type().is_symlink(),
        "identity":browse_identity(meta),"info_identity":info_id}))
}
fn items() -> Vec<Value> {items_from(roots())}
fn items_from(locations:Vec<(PathBuf,Option<PathBuf>)>) -> Vec<Value> {
    use std::os::unix::fs::OpenOptionsExt;
    let mut out=Vec::new();
    for (root,mount) in locations{
        if !["files","info"].iter().all(|n|fs::symlink_metadata(root.join(n))
            .is_ok_and(|m|m.is_dir()&&m.uid()==unsafe{libc::geteuid()})){continue;}
        let Ok(dir)=fs::read_dir(root.join("info")) else {continue;};
        for entry in dir.flatten(){
            let n=entry.file_name();
            let Some(n)=n.to_str().and_then(|s|s.strip_suffix(".trashinfo")) else {continue;};
            let file=root.join("files").join(n);
            let Ok(meta)=fs::symlink_metadata(&file) else {continue;};
            if !entry.file_type().is_ok_and(|t|t.is_file()){continue;}
            let info_path=entry.path();
            let Ok(info_meta)=fs::symlink_metadata(&info_path) else {continue;};
            if !info_meta.is_file()||info_meta.len()>65536{continue;}
            let Ok(handle)=fs::OpenOptions::new().read(true)
                .custom_flags(libc::O_NOFOLLOW|libc::O_NONBLOCK|libc::O_CLOEXEC).open(&info_path) else {continue;};
            if let Some(row)=read_trash_row(&root,&file,&info_path,mount.as_deref(),&meta,&info_meta,handle){out.push(row);}
        }
    }
    out
}
// Path::strip_prefix treats repeated separators and dot components as
// equivalent. Require the reconstructed canonical lexical form as well:
// only one literal basename below this admitted root's files directory.
fn exact_trash_name<'a>(root:&Path,stored:&'a str)->Option<&'a str>{
    let files=root.join("files");
    let relative=Path::new(stored).strip_prefix(&files).ok()?;
    let mut components=relative.components();
    let std::path::Component::Normal(name)=components.next()? else {return None;};
    if components.next().is_some(){return None;}
    let name=name.to_str()?;
    if name.is_empty()||name.contains('\0')||files.join(name).to_str()!=Some(stored){return None;}
    Some(name)
}
fn exact_trash_row(root:&Path,mount:Option<&Path>,stored:&str,expected:&str)->Option<Value>{
    use std::os::{fd::AsRawFd,unix::fs::OpenOptionsExt};
    let name=exact_trash_name(root,stored)?;
    let files=browse_open(libc::AT_FDCWD,&root.join("files"),true,false).ok()?;
    let infos=browse_open(libc::AT_FDCWD,&root.join("info"),true,false).ok()?;
    let owned=|dir:&fs::File|dir.metadata().is_ok_and(|m|m.is_dir()&&m.uid()==unsafe{libc::geteuid()});
    if !owned(&files)||!owned(&infos){return None;}
    let object=browse_open(files.as_raw_fd(),Path::new(name),false,true).ok()?;
    let meta=object.metadata().ok()?;
    if browse_identity(&meta)!=expected{return None;}
    let info_name=format!("{name}.trashinfo");
    let info_path=root.join("info").join(&info_name);
    let pin=browse_open(infos.as_raw_fd(),Path::new(&info_name),false,true).ok()?;
    let info_meta=pin.metadata().ok()?;
    if !info_meta.is_file()||info_meta.len()>65536{return None;}
    let handle=fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_NONBLOCK|libc::O_CLOEXEC)
        .open(format!("/proc/self/fd/{}",pin.as_raw_fd())).ok()?;
    let row=read_trash_row(root,Path::new(stored),&info_path,mount,&meta,&info_meta,handle)?;
    // The pinned object must still be the exact listed path after reading
    // its metadata; no unrelated entries or mutable directory walk.
    if !object.metadata().is_ok_and(|m|browse_identity(&m)==expected)
        || !fs::symlink_metadata(stored).is_ok_and(|m|browse_identity(&m)==expected){return None;}
    Some(row)
}
pub fn list(sizes:bool) {
    let mut rows=items();
    let table=mounts().unwrap_or_default();
    let home_mount=browse_open(libc::AT_FDCWD,&home(),true,false).ok()
        .and_then(|f|mount_id(&f).ok()).and_then(|id|table.get(&id));
    for row in &mut rows {
        if row["volume"].is_null(){row["volume"]=json!(home_mount);}
        if sizes&&row["dir"]==true {
            let id=row["identity"].as_str().unwrap();
            let mut summary=TrashSummary::default();
            let result=open_browse_entry(row,id,"",true).and_then(|folder|{
                let meta=folder.metadata().map_err(|e|e.to_string())?;
                summary.add(&meta)?;
                summary.walk(&folder,meta.dev(),0,&mut crate::summary_progress::SummaryProgress::new(false))
            });
            row["incomplete"]=json!(result.is_err()||summary.errors>0||summary.limited);
            row["size"]=json!(summary.apparent);
        }
    }
    println!("{}",json!(rows));
}
pub fn change(op: &str, file: &str) -> Result<(), String> {
    let entry = items()
        .into_iter()
        .find(|e| e["file"].as_str() == Some(file))
        .ok_or("Trash item not found")?;
    change_entry(op, &entry)
}
// Review the normal Trash payload and metadata together. Keep both in the
// normal Trash namespace until an actual payload mutation succeeds.
fn checked_delete_entry(entry: &Value) -> Result<(), String> {
    checked_delete_entry_at_boundary(entry, || {})
}
// Boundary callback is monomorphized to a no-op in production; the private
// unit test replaces metadata at this exact point without racing a thread.
fn checked_delete_entry_at_boundary(entry:&Value, before_mutation:impl FnOnce()) -> Result<(),String> {
    checked_trash_entry_at_boundary(entry,None,before_mutation)
}
pub fn undo_restore(stored:&str, expected:&str, expected_info:&str, original:&str)->Result<(),String>{
    let entry=items().into_iter().find(|e|e["file"].as_str()==Some(stored)&&e["identity"].as_str()==Some(expected)&&e["info_identity"].as_str()==Some(expected_info)&&e["original"].as_str()==Some(original))
        .ok_or("Trash item, metadata or original path changed since operation; undo refused")?;
    let dst=Path::new(original);
    if !dst.is_absolute()||dst.components().any(|c|matches!(c,std::path::Component::ParentDir)){return Err("Invalid original Trash path".into());}
    let parent=dst.parent().ok_or("Missing original parent")?;
    // An undo may only publish into the recorded, existing directory. Do
    // not create paths or follow a new symlink while undoing a mutation.
    let handle=browse_open(libc::AT_FDCWD,parent,true,false).map_err(|e|format!("Cannot open original directory: {e}"))?;
    let target=held_path(&handle).join(dst.file_name().ok_or("Missing original filename")?);
    if fs::symlink_metadata(&target).is_ok(){return Err("Original path already exists; undo refused".into());}
    checked_trash_entry_at_boundary(&entry,Some((&target,dst)),||{})
}
// The ordinary Restore may create missing original directories, unlike
// undo. Resolve each existing component without following symlinks, retain
// the exact parent descriptor, and never publish over a live destination.
struct RestoreDestination {
    original:PathBuf,
    parent:fs::File,
    created:CreatedRestoreParents,
}
struct CreatedRestoreParents {dirs:Vec<(fs::File,std::ffi::OsString,(u64,u64))>,keep:bool}
impl Drop for CreatedRestoreParents {
    fn drop(&mut self){
        use std::os::fd::AsRawFd;
        if self.keep{return;}
        for (parent,name,identity) in self.dirs.iter().rev(){
            // Only an exact, still-empty directory created by this operation.
            // As with other name-based cleanup, fail closed on substitution.
            if crate::delete::open_child(parent,name).ok().and_then(|f|f.metadata().ok()).is_some_and(|m|m.is_dir()&&(m.dev(),m.ino())==*identity){
                if let Ok(name)=std::ffi::CString::new(name.as_bytes()){unsafe{libc::unlinkat(parent.as_raw_fd(),name.as_ptr(),libc::AT_REMOVEDIR);}}
            }
        }
    }
}
fn restore_dir_child(parent:&fs::File,name:&std::ffi::OsStr)->io::Result<fs::File>{
    use std::os::fd::{AsRawFd,FromRawFd};
    let name=std::ffi::CString::new(name.as_bytes()).map_err(|_|io::Error::new(io::ErrorKind::InvalidInput,"Invalid original folder"))?;
    let fd=unsafe{libc::openat(parent.as_raw_fd(),name.as_ptr(),libc::O_PATH|libc::O_DIRECTORY|libc::O_NOFOLLOW|libc::O_CLOEXEC)};
    if fd<0{Err(io::Error::last_os_error())}else{Ok(unsafe{fs::File::from_raw_fd(fd)})}
}
fn restore_original_path(original:&str)->Result<PathBuf,String>{
    let p=PathBuf::from(original);
    if original.contains('\0')||!p.is_absolute()||p.file_name().is_none()||p.components().any(|c|matches!(c,std::path::Component::ParentDir|std::path::Component::Prefix(_))){return Err("Invalid original Trash path".into());}
    Ok(p)
}
fn visible_restore_parent(parent:&fs::File,path:&Path)->bool{
    let expected=parent.metadata();
    browse_open(libc::AT_FDCWD,path,true,false).ok().and_then(|p|p.metadata().ok()).zip(expected.ok()).is_some_and(|(a,b)|(a.dev(),a.ino())==(b.dev(),b.ino()))
}
fn prepare_restore_destination(original:&Path)->Result<RestoreDestination,String>{
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::PermissionsExt;
    let parent_path=original.parent().ok_or("Missing original directory")?;
    let mut parent=browse_open(libc::AT_FDCWD,Path::new("/"),true,false)?;
    let mut visible=PathBuf::from("/");let mut missing=Vec::new();
    for component in parent_path.components(){
        let std::path::Component::Normal(name)=component else{continue};
        if !missing.is_empty(){missing.push(name.to_owned());continue;}
        match restore_dir_child(&parent,name){
            Ok(child)=>{parent=child;visible.push(name);},
            Err(e) if e.kind()==io::ErrorKind::NotFound=>missing.push(name.to_owned()),
            Err(e)=>return Err(format!("Cannot safely open original directory: {e}")),
        }
    }
    let mut created=CreatedRestoreParents{dirs:Vec::new(),keep:false};
    if !visible_restore_parent(&parent,&visible){return Err("Original directory changed; restore refused".into());}
    if !missing.is_empty(){
        // Create the missing chain beneath one private, pinned, randomly
        // named directory. Publish its first component with NOREPLACE
        // only after all children have been created and pinned.
        let mut pattern=std::ffi::CString::new(held_path(&parent).join(".myfm-restore-parent-XXXXXX").as_os_str().as_bytes()).map_err(|e|e.to_string())?.into_bytes_with_nul();
        if unsafe{libc::mkdtemp(pattern.as_mut_ptr().cast())}.is_null(){return Err(io::Error::last_os_error().to_string());}
        pattern.pop();let staged=PathBuf::from(std::ffi::OsString::from_vec(pattern));
        let random=staged.file_name().ok_or("Invalid restore parent stage")?.to_owned();
        let top=restore_dir_child(&parent,&random).map_err(|e|e.to_string())?;
        let top_meta=top.metadata().map_err(|e|e.to_string())?;
        if !top_meta.is_dir()||top_meta.uid()!=unsafe{libc::geteuid()}||top_meta.mode()&0o077!=0{return Err("Restore parent stage changed; no publication".into());}
        created.dirs.push((parent.try_clone().map_err(|e|e.to_string())?,random.clone(),(top_meta.dev(),top_meta.ino())));
        let mut deepest=top.try_clone().map_err(|e|e.to_string())?;let mut top_mode=None;
        for name in &missing[1..]{
            let c=std::ffi::CString::new(name.as_bytes()).map_err(|e|e.to_string())?;
            if unsafe{libc::mkdirat(deepest.as_raw_fd(),c.as_ptr(),0o777)}!=0{return Err(io::Error::last_os_error().to_string());}
            let child=restore_dir_child(&deepest,name).map_err(|e|e.to_string())?;let m=child.metadata().map_err(|e|e.to_string())?;
            if !m.is_dir()||m.uid()!=unsafe{libc::geteuid()}{return Err("Restore parent stage changed; no publication".into());}
            if top_mode.is_none(){top_mode=Some(m.mode()&0o7777);}
            created.dirs.push((deepest,name.clone(),(m.dev(),m.ino())));deepest=child;
        }
        // The first real nested mkdir inherits the same default ACL and
        // setgid policy as the top directory. For a single missing level,
        // use one empty private probe rather than guessing from umask and
        // accidentally overriding a parent's default ACL mask.
        let top_mode=match top_mode{Some(mode)=>mode,None=>{
            let probe=c".myfm-mode-probe";
            if unsafe{libc::mkdirat(top.as_raw_fd(),probe.as_ptr(),0o777)}!=0{return Err(io::Error::last_os_error().to_string());}
            let observed=restore_dir_child(&top,std::ffi::OsStr::new(".myfm-mode-probe")).map_err(|e|e.to_string())?;
            let m=observed.metadata().map_err(|e|e.to_string())?;
            let current=restore_dir_child(&top,std::ffi::OsStr::new(".myfm-mode-probe")).and_then(|f|f.metadata()).map_err(|e|e.to_string())?;
            if !m.is_dir()||m.uid()!=unsafe{libc::geteuid()}||(m.dev(),m.ino())!=(current.dev(),current.ino())||unsafe{libc::unlinkat(top.as_raw_fd(),probe.as_ptr(),libc::AT_REMOVEDIR)}!=0{return Err("Restore parent permissions probe changed; no publication".into());}
            m.mode()&0o7777
        }};
        if !visible_restore_parent(&parent,&visible){return Err("Original directory changed; restore refused".into());}
        let top_name=held_path(&parent).join(&random);let published=held_path(&parent).join(&missing[0]);
        if !fs::symlink_metadata(&top_name).is_ok_and(|m|(m.dev(),m.ino())==(top_meta.dev(),top_meta.ino())){return Err("Restore parent stage changed; no publication".into());}
        rename_noreplace(&top_name,&published).map_err(|e|format!("Cannot create original directory: {e}"))?;
        created.dirs[0].1=missing[0].clone();
        if !fs::symlink_metadata(&published).is_ok_and(|m|(m.dev(),m.ino())==(top_meta.dev(),top_meta.ino())){return Err("Published original directory changed; restore refused".into());}
        // mkdtemp is intentionally private while building. After publication
        // give the top directory the same permissions as ordinary mkdir,
        // including inherited setgid, on its verified opened inode.
        let chmod=fs::File::open(held_path(&top)).map_err(|e|e.to_string())?;
        chmod.set_permissions(fs::Permissions::from_mode(top_mode)).map_err(|e|e.to_string())?;
        parent=deepest;
    }
    if !visible_restore_parent(&parent,parent_path){return Err("Original directory changed; restore refused".into());}
    let target=held_path(&parent).join(original.file_name().ok_or("Missing original filename")?);
    match fs::symlink_metadata(&target){Ok(_)=>return Err("Original path already exists; restore refused".into()),Err(e) if e.kind()==io::ErrorKind::NotFound=>{},Err(e)=>return Err(format!("Cannot verify original path absence: {e}"))}
    Ok(RestoreDestination{original:original.to_path_buf(),parent,created})
}
fn restore_checked_entry(entry:&Value)->Result<(),String>{
    let original=restore_original_path(entry["original"].as_str().ok_or("Missing original Trash path")?)?;
    let stored=entry["file"].as_str().ok_or("Missing Trash object")?;
    let identity=entry["identity"].as_str().ok_or("Missing Trash identity")?;
    let info=entry["info_identity"].as_str().ok_or("Missing Trash metadata identity")?;
    // Check exact displayed pair before creating any original directory.
    if !fs::symlink_metadata(stored).is_ok_and(|m|browse_identity(&m)==identity){return Err("Trash item changed; restore refused".into());}
    transfer_info_identity(entry,Some(info))?;
    let mut destination=prepare_restore_destination(&original)?;
    let target=held_path(&destination.parent).join(destination.original.file_name().unwrap());
    checked_trash_entry_at_boundary(entry,Some((&target,&destination.original)),||{})?;
    destination.created.keep=true;Ok(())
}
fn checked_trash_entry_at_boundary(entry:&Value, restore:Option<(&Path,&Path)>, before_mutation:impl FnOnce()) -> Result<(),String> {
    checked_trash_entry_guarded(entry,restore,before_mutation,||Ok(()))
}
fn checked_trash_entry_guarded(entry:&Value,restore:Option<(&Path,&Path)>,before_mutation:impl FnOnce(),verify_destination:impl Fn()->Result<(),String>)->Result<(),String>{
    checked_trash_entry_progress(entry,restore,before_mutation,verify_destination,None)
}
fn checked_trash_entry_progress(entry:&Value,restore:Option<(&Path,&Path)>,before_mutation:impl FnOnce(),verify_destination:impl Fn()->Result<(),String>,progress:Option<&mut crate::delete::DeleteProgress<'_>>)->Result<(),String>{
    checked_trash_entry_boundaries(entry,restore,before_mutation,||{},verify_destination,progress)
}
fn checked_trash_entry_boundaries(entry:&Value,restore:Option<(&Path,&Path)>,before_mutation:impl FnOnce(),after_payload:impl FnOnce(),verify_destination:impl Fn()->Result<(),String>,progress:Option<&mut crate::delete::DeleteProgress<'_>>)->Result<(),String>{
    let stored=Path::new(entry["file"].as_str().ok_or("Invalid Trash item")?);
    let info=Path::new(entry["info"].as_str().ok_or("Invalid Trash metadata")?);
    let expected=entry["identity"].as_str().filter(|v|!v.is_empty()).ok_or("Missing Trash identity")?;
    let expected_info=entry["info_identity"].as_str().filter(|v|!v.is_empty()).ok_or("Missing Trash metadata identity")?;
    let leaf=stored.file_name().ok_or("Invalid Trash filename")?;
    let files_path=stored.parent().ok_or("Invalid Trash directory")?;
    let root_path=files_path.parent().ok_or("Invalid Trash directory")?;
    let info_leaf=info.file_name().ok_or("Invalid Trash metadata filename")?;
    let mut expected_name=leaf.to_os_string();expected_name.push(".trashinfo");
    if !stored.is_absolute()||files_path.file_name()!=Some(std::ffi::OsStr::new("files"))||info.parent()!=Some(root_path.join("info").as_path())||info_leaf!=expected_name.as_os_str() {
        return Err("Invalid paired Trash paths".into());
    }
    let root=browse_open(libc::AT_FDCWD,root_path,true,false)?;
    let files=crate::delete::open_child(&root,std::ffi::OsStr::new("files"))?;
    let infos=crate::delete::open_child(&root,std::ffi::OsStr::new("info"))?;
    // User-owned directories may be readable but cannot allow another
    // account to replace entries in the transaction.
    let owned=|f:&fs::File|f.metadata().is_ok_and(|m|m.is_dir()&&m.uid()==unsafe{libc::geteuid()}&&m.mode()&0o022==0);
    if !owned(&root)||!owned(&files)||!owned(&infos){return Err("Trash directories are not safely owned; no deletion".into());}
    let object=crate::delete::open_child(&files,leaf)?;
    let metadata=crate::delete::open_child(&infos,info_leaf)?;
    let object_meta=object.metadata().map_err(|e|e.to_string())?;
    let info_meta=metadata.metadata().map_err(|e|e.to_string())?;
    if browse_identity(&object_meta)!=expected||!info_meta.is_file()||browse_identity(&info_meta)!=expected_info{return Err("Trash item or metadata changed since confirmation; no deletion".into());}
    let source=held_path(&files).join(leaf);let source_info=held_path(&infos).join(info_leaf);
    if object_meta.is_dir(){crate::delete::guard_mounts(&source)?;}
    verify_destination()?;
    let object_stamp=detached_stamp(&object_meta);
    let current_matches=|p:&Path,id:&str|fs::symlink_metadata(p).is_ok_and(|m|browse_identity(&m)==id);
    let pinned_matches=|f:&fs::File,id:&str|f.metadata().is_ok_and(|m|browse_identity(&m)==id);
    let absent=|p:&Path|fs::symlink_metadata(p).is_err_and(|e|e.kind()==io::ErrorKind::NotFound);
    let same_dir=|a:&fs::File,b:&fs::File|owned(a)&&owned(b)&&
        a.metadata().ok().zip(b.metadata().ok()).is_some_and(|(x,y)|(x.dev(),x.ino())==(y.dev(),y.ino()));
    let visible_trash=||browse_open(libc::AT_FDCWD,root_path,true,false).is_ok_and(|visible_root|
        same_dir(&root,&visible_root)&&
        crate::delete::open_child(&visible_root,std::ffi::OsStr::new("files")).is_ok_and(|f|same_dir(&files,&f))&&
        crate::delete::open_child(&visible_root,std::ffi::OsStr::new("info")).is_ok_and(|f|same_dir(&infos,&f)));
    let reviewed_pair=||visible_trash()&&current_matches(&source,expected)&&pinned_matches(&object,expected)&&
        current_matches(&source_info,expected_info)&&pinned_matches(&metadata,expected_info);
    // No private stage: an interrupted or incomplete delete leaves its
    // surviving payload at the normal Trash name, with its metadata.
    // Descriptor-relative checks reject changed names immediately before
    // mutation; Linux does not offer compare-inode-and-unlink/rename atomics.
    before_mutation();
    verify_destination()?;
    if !reviewed_pair(){return Err("Trash item or metadata changed since confirmation; no deletion or restoration".into());}
    let completed=if let Some((target,original))=restore {
        let visible_parent=||target.parent().and_then(|p|fs::metadata(p).ok()).zip(original.parent().and_then(|p|browse_open(libc::AT_FDCWD,p,true,false).ok()).and_then(|f|f.metadata().ok())).is_some_and(|(a,b)|(a.dev(),a.ino())==(b.dev(),b.ino()));
        if !visible_parent(){return Err("Original directory changed; Trash item retained, no restoration".into());}
        verify_destination()?;
        if !reviewed_pair(){return Err("Trash item or metadata changed before restoration; no restoration".into());}
        rename_noreplace(&source,target).map_err(|e|format!("Could not restore to {}: {e}; Trash item retained",original.display()))?;
        // Rename changes ctime. The selected inode/type/content stamp must
        // still match the exact target. Never delete or replace a new object.
        let restored_matches=||fs::symlink_metadata(target).is_ok_and(|m|detached_stamp(&m)==object_stamp)&&
            object.metadata().is_ok_and(|m|detached_stamp(&m)==object_stamp);
        if !restored_matches(){return Err("Restored path changed during rename; no data removed by recovery; inspect original and Trash".into());}
        if !visible_parent()||verify_destination().is_err(){
            // Only the exact moved payload may return to its ordinary Trash
            // name, with the exact still-reviewed metadata. Never pair old
            // data beside replacement metadata, never overwrite a new item.
            if visible_trash()&&absent(&source)&&current_matches(&source_info,expected_info)&&
                pinned_matches(&metadata,expected_info)&&restored_matches()&&
                rename_noreplace(target,&source).is_ok()&&
                fs::symlink_metadata(&source).is_ok_and(|m|detached_stamp(&m)==object_stamp) {
                return Err("Original directory changed; exact item returned to normal Trash".into());
            }
            return Err(format!("Original directory changed after restoration; data retained at its moved location; inspect {} and normal Trash metadata",original.display()));
        }
        "Trash item restored"
    }else{
        // Generic checked deletion uses opened parent descriptors, mount
        // fencing and exact root identity, retaining partial directories in
        // place. Count only real payload entries, never .trashinfo.
        if !reviewed_pair(){return Err("Trash item or metadata changed before deletion; no deletion".into());}
        let result=if let Some(progress)=progress{crate::delete::remove_checked_progress(&source,Some(expected),stored,progress)}else{crate::delete::remove_checked(&source,Some(expected))};
        if let Err(e)=result{return Err(format!("Trash deletion incomplete: {e}; remaining entries retained in normal Trash"));}
        "Trash item deleted"
    };
    after_payload();
    // The payload is gone from its normal Trash name. Remove only the exact
    // reviewed metadata and only while that source name is still absent.
    // A crash/failure here leaves normal .trashinfo, never hidden payload.
    // Do not sweep orphan metadata automatically: other Trash clients may
    // have just published metadata for a new payload.
    if !visible_trash()||!absent(&source)||!current_matches(&source_info,expected_info)||!pinned_matches(&metadata,expected_info){
        return Err(format!("{completed}; Trash name or metadata changed; metadata retained in normal Trash"));
    }
    crate::delete::remove_checked(&source_info,Some(expected_info)).map_err(|e|format!("{completed}; metadata retained in normal Trash: {e}"))
}

// One bounded, immutable confirmation snapshot sent on stdin; no ARG_MAX
// failure for a large Empty Trash listing and no temporary receipt file.
pub fn delete_snapshot_task() -> Result<(),String>{checked_snapshot_task(false)}
pub fn restore_snapshot_task() -> Result<(),String>{checked_snapshot_task(true)}
fn checked_snapshot_task(restore:bool) -> Result<(),String>{
    use std::io::{BufRead,Read,Write};
    const LIMIT:u64=32*1024*1024;
    let mut raw=Vec::new();
    std::io::stdin().lock().take(LIMIT+1).read_until(b'\n',&mut raw).map_err(|e|e.to_string())?;
    if raw.len() as u64>LIMIT||raw.last()!=Some(&b'\n'){return Err("Missing or oversized Trash confirmation snapshot; no deletion".into());}
    let receipts:Vec<Value>=serde_json::from_slice(&raw).map_err(|_|"Invalid Trash confirmation snapshot; no deletion")?;
    drop(raw);
    if receipts.is_empty(){return Err("No confirmed Trash entries".into());}
    let listed=transfer_listing();let mut seen=HashSet::with_capacity(receipts.len());let mut approved=Vec::with_capacity(receipts.len());
    for row in &receipts{
        let stored=row["stored"].as_str().ok_or("Invalid Trash path in confirmation")?;
        let expected=row["file"].as_str().filter(|v|!v.is_empty()).ok_or("Missing Trash file identity")?;
        let info=row["info"].as_str().filter(|v|!v.is_empty()).ok_or("Missing Trash metadata identity")?;
        if !seen.insert(stored){return Err("Duplicate Trash confirmation entry; no deletion".into());}
        let entry=listed.get(stored).filter(|v|v["identity"].as_str()==Some(expected)&&v["info_identity"].as_str()==Some(info)).ok_or(if restore{"Trash item or metadata changed since selection; no restoration"}else{"Trash item or metadata changed since confirmation; no deletion"})?;
        if restore{
            let original=row["original"].as_str().ok_or("Missing original Trash path")?;
            if entry["original"].as_str()!=Some(original){return Err("Original Trash path changed since selection; no restoration".into());}
            restore_original_path(original)?;
        }
        approved.push(entry);
    }
    // All identities checked together before starting any mutation. Later
    // changes are caught again by checked_delete_entry at each item boundary.
    drop(seen);drop(receipts);
    let control=crate::task_control::Control::start();let mut errors=0usize;let mut first_error=None;
    let mut deletion=(!restore).then(||crate::delete::DeleteProgress::new(&control));
    for (i,entry) in approved.iter().enumerate(){
        if control.requested()!=crate::task_control::Command::Run {if let Some(progress)=deletion.as_mut(){progress.flush();}}
        if !control.boundary(){break;}
        let before=deletion.as_ref().map_or(0,|p|p.failed);let seen_before=deletion.as_ref().map_or(0,|p|p.discovered);
        match if restore{restore_checked_entry(entry)}else{checked_trash_entry_progress(entry,None,||{},||Ok(()),deletion.as_mut())} {
            Ok(())=>{
                println!("changed {}",json!({"path":entry["file"],"recursive":true}));
                if restore{println!("changed {}",json!({"path":entry["original"],"recursive":entry["dir"].as_bool().unwrap_or(false)}));}
            },
            Err(mut e)=>{errors+=1;if let Some(progress)=deletion.as_mut(){if progress.failed==before&&progress.discovered==seen_before{e=progress.failed_request(Path::new(entry["file"].as_str().unwrap_or("Trash item")),e,true);}}if first_error.is_none(){first_error=Some(format!("{}: {e}",entry["file"].as_str().unwrap_or("Trash item")));}}
        }
        println!("{} {}",i+1,approved.len());let _=std::io::stdout().flush();
    }
    if let Some(progress)=deletion.as_mut(){progress.flush();}
    if let Some(first)=first_error{Err(format!("{errors} Trash item(s) could not be {}: {first}",if restore{"restored"}else{"removed"}))}else{Ok(())}
}

fn change_entry(op: &str, entry: &Value) -> Result<(), String> {
    if op=="trash-delete" {return checked_delete_entry(entry);}
    if op!="restore" {return Err("Invalid Trash change operation".into());}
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
    }
    if !fs::symlink_metadata(info).is_ok_and(|m|m.is_file()&&entry["info_identity"].as_str()==Some(browse_identity(&m).as_str())){
        return Err("Trash metadata changed; not removed".into());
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
    roots().into_iter().find_map(|(root,mount)|exact_trash_row(&root,mount.as_deref(),stored,expected))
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
    checked_relative(relative)?;
    let entry=browse_entry(stored,expected)?;
    let handle=open_browse_entry(&entry,expected,relative,directory)?;
    Ok((entry,handle))
}
fn open_browse_entry(entry:&Value,expected:&str,relative:&str,directory:bool)->Result<fs::File,String>{
    use std::os::fd::AsRawFd;
    let stored=entry["file"].as_str().ok_or("Invalid Trash item")?;
    let child=checked_relative(relative)?;
    let root_dir=entry["dir"].as_bool().unwrap_or(false);
    if (!relative.is_empty()||directory)&&!root_dir{return Err("Trash item is not a directory".into());}
    let root=browse_open(libc::AT_FDCWD,Path::new(stored),root_dir,false)?;
    let metadata=root.metadata().map_err(|e|e.to_string())?;
    if browse_identity(&metadata)!=expected{return Err("Trash item no longer exists or changed".into());}
    if relative.is_empty(){
        if directory&&!metadata.is_dir()||!directory&&!metadata.is_file(){return Err("No safe preview available".into());}
        return Ok(root);
    }
    let leaf=browse_open(root.as_raw_fd(),child,directory,true)?;
    let meta=leaf.metadata().map_err(|e|e.to_string())?;
    if directory&&!meta.is_dir()||!directory&&!meta.is_file(){return Err("No safe preview available".into());}
    Ok(leaf)
}
pub fn browse(stored:&str, expected:&str, relative:&str)->Result<(),String>{
    let (entry,folder)=open_browse(stored,expected,relative,true)?;
    let (entries,names,_)=browse_rows(&folder,BrowseReceipts::None)?;
    still_listed(&entry,expected)?;
    super::write_entries(entries,names).map_err(|e|e.to_string())
}
// Versioned sidecar for the Properties-capable virtual listing only. Old
// trash-browse byte format remains unchanged. Each folder row's reserved
// field is an offset+1 into a bounded receipt table. Zero means unavailable;
// no fresh path lookup is allowed later to manufacture a selected receipt.
const BROWSE_RECEIPT_BYTES:usize=8*1024*1024;
#[derive(Clone,Copy,PartialEq,Eq)]
enum BrowseReceipts {None,DirectoryText,AllPacked}
// Compact all-item receipt: size already belongs to Entry, so do not
// duplicate it. Fixed 32-byte little-endian record per eligible entry.
const PACKED_BROWSE_RECEIPT_BYTES:usize=32;
fn append_packed_browse_receipt(sidecar:&mut Vec<u8>,meta:&fs::Metadata)->Result<u32,String>{
    // The precise wire format, not a fixed 8 MiB policy, is the bound for
    // MTR2: every eligible listing row contributes exactly 32 bytes. Never
    // silently omit receipts for a large legitimate folder.
    if sidecar.len()>u32::MAX as usize-PACKED_BROWSE_RECEIPT_BYTES{return Err("Trash receipt listing exceeds wire capacity".into());}
    let nsec=u32::try_from(meta.ctime_nsec()).map_err(|_|"Invalid Trash identity timestamp")?;
    if nsec>=1_000_000_000{return Err("Invalid Trash identity timestamp".into());}
    sidecar.try_reserve(PACKED_BROWSE_RECEIPT_BYTES).map_err(|_|"Trash receipt allocation failed")?;
    let reserved=sidecar.len() as u32+1;
    sidecar.extend_from_slice(&meta.dev().to_le_bytes());
    sidecar.extend_from_slice(&meta.ino().to_le_bytes());
    sidecar.extend_from_slice(&meta.ctime().to_le_bytes());
    sidecar.extend_from_slice(&nsec.to_le_bytes());
    sidecar.extend_from_slice(&meta.mode().to_le_bytes());
    Ok(reserved)
}
fn browse_rows(folder:&fs::File,receipts:BrowseReceipts)->Result<(Vec<super::Entry>,Vec<u8>,Vec<u8>),String>{
    use std::os::fd::AsRawFd;
    // Enumerate the already opened directory, not the original user-controlled
    // string. Metadata is lstat/no-follow; symlink-to-directory is never a dir.
    let mut names=Vec::new();let mut entries=Vec::new();let mut sidecar=Vec::new();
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
        let mut reserved=0;
        if receipts==BrowseReceipts::DirectoryText&&meta.is_dir()&&sidecar.len()<BROWSE_RECEIPT_BYTES {
            let identity=browse_identity(&meta);
            let n=identity.len();
            if n<=u16::MAX as usize&&n+2<=BROWSE_RECEIPT_BYTES-sidecar.len(){
                sidecar.try_reserve(n+2).map_err(|_|"Trash receipt allocation failed")?;
                reserved=sidecar.len() as u32+1;
                sidecar.extend_from_slice(&(n as u16).to_le_bytes());
                sidecar.extend_from_slice(identity.as_bytes());
            }
        } else if receipts==BrowseReceipts::AllPacked&&(meta.is_dir()||meta.is_file()||meta.file_type().is_symlink()) {
            reserved=append_packed_browse_receipt(&mut sidecar,&meta)?;
        }
        entries.push(super::Entry{size:meta.size(),mtime:meta.mtime(),offset,len,flags:u32::from(meta.is_dir())|(u32::from(meta.file_type().is_symlink())<<1),reserved});
    }
    Ok((entries,names,sidecar))
}
pub fn browse_receipts(stored:&str,root:&str,relative:&str,info:&str)->Result<(),String>{browse_receipts_mode(stored,root,relative,info,BrowseReceipts::DirectoryText)}
pub fn browse_transfer_receipts(stored:&str,root:&str,relative:&str,info:&str)->Result<(),String>{browse_receipts_mode(stored,root,relative,info,BrowseReceipts::AllPacked)}
fn browse_receipts_mode(stored:&str,root:&str,relative:&str,info:&str,mode:BrowseReceipts)->Result<(),String>{
    use std::io::Write;
    let (entry,folder)=open_browse(stored,root,relative,true)?;
    let leaf=browse_identity(&folder.metadata().map_err(|e|e.to_string())?);
    verify_summary_receipt(&entry,root,&leaf,info,&folder)?;
    let (entries,names,sidecar)=browse_rows(&folder,mode)?;
    let current=open_browse_entry(&entry,root,relative,true)?;
    verify_summary_receipt(&entry,root,&leaf,info,&folder)?;
    verify_summary_receipt(&entry,root,&leaf,info,&current)?;
    let mut out=io::BufWriter::new(io::stdout().lock());
    out.write_all(if mode==BrowseReceipts::AllPacked{b"MTR2"}else{b"MTR1"}).map_err(|e|e.to_string())?;
    out.write_all(&(sidecar.len() as u32).to_le_bytes()).map_err(|e|e.to_string())?;
    out.write_all(&sidecar).map_err(|e|e.to_string())?;
    super::write_entries_to(&mut out,entries,names).map_err(|e|e.to_string())
}
// Read-only scalar Properties walk, separate from ordinary LDU path scans.
// No symlink or mount traversal, including same-device bind mounts. One
// temporary directory iterator per depth, bounded attempts and hardlink set.
const TRASH_SUMMARY_ENTRIES: usize = 100_000;
const TRASH_SUMMARY_DEPTH: usize = 128;
#[derive(Default)]
struct TrashSummary {
    attempted: usize,
    items: usize,
    errors: usize,
    limited: bool,
    apparent: u64,
    allocated: u64,
    links: HashSet<(u64,u64)>,
}
impl TrashSummary {
    fn attempt(&mut self) -> bool {
        if self.attempted>=TRASH_SUMMARY_ENTRIES {self.limited=true;return false;}
        self.attempted+=1;true
    }
    fn value(&self,final_verified:bool)->Value {
        json!({"version":1,"apparent":self.apparent.to_string(),"allocated":self.allocated.to_string(),
            "items":self.items,"errors":self.errors,"limited":self.limited,
            "complete":final_verified&&self.errors==0&&!self.limited})
    }
    fn add(&mut self,m:&fs::Metadata) -> Result<(),String> {
        self.items+=1;
        // Match LDU scope: directory metadata and symlink inode bytes
        // count; hardlinked non-directory inodes are counted once.
        if !m.is_dir()&&m.nlink()>1&&!self.links.insert((m.dev(),m.ino())) {return Ok(());}
        self.apparent=self.apparent.checked_add(m.size()).ok_or("Trash contents size overflow")?;
        let blocks=m.blocks().checked_mul(512).ok_or("Trash contents allocation overflow")?;
        self.allocated=self.allocated.checked_add(blocks).ok_or("Trash contents allocation overflow")?;
        Ok(())
    }
    fn walk(&mut self,folder:&fs::File,device:u64,depth:usize,progress:&mut super::summary_progress::SummaryProgress) -> Result<(),String> {
        use std::os::fd::AsRawFd;
        if depth>TRASH_SUMMARY_DEPTH{self.limited=true;return Ok(());}
        let before=folder.metadata().map_err(|e|e.to_string())?;
        if !before.is_dir()||before.dev()!=device{return Err("Trash contents crossed a filesystem boundary".into());}
        let Ok(entries)=fs::read_dir(format!("/proc/self/fd/{}",folder.as_raw_fd())) else {
            self.errors+=1;return Ok(());
        };
        for entry in entries {
            if !self.attempt(){break;}
            let Ok(entry)=entry else {self.errors+=1;continue;};
            // Re-resolve every child under the held parent with openat2.
            // DirEntry metadata alone could follow a foreign bind mount.
            let name=entry.file_name();
            let Ok(child)=browse_open(folder.as_raw_fd(),Path::new(&name),false,true) else {self.errors+=1;continue;};
            let Ok(m)=child.metadata() else {self.errors+=1;continue;};
            if m.dev()!=device {self.errors+=1;continue;}
            self.add(&m)?;
            progress.update(||self.value(false))?;
            if m.is_dir(){self.walk(&child,device,depth+1,progress)?;}
        }
        // A rename/add/remove while enumerating can mix different trees.
        // Refuse the result instead of labeling such a scan complete.
        if !folder.metadata().is_ok_and(|m|browse_identity(&m)==browse_identity(&before)){
            return Err("Trash folder changed during contents scan".into());
        }
        Ok(())
    }
}
fn verify_summary_receipt(entry:&Value,root:&str,leaf:&str,info:&str,folder:&fs::File)->Result<(),String>{
    still_listed(entry,root)?;
    let metadata=Path::new(entry["info"].as_str().ok_or("Invalid Trash metadata")?);
    let pinned=browse_open(libc::AT_FDCWD,metadata,false,false)?;
    if entry["info_identity"].as_str()!=Some(info)||
        !pinned.metadata().is_ok_and(|m|m.is_file()&&browse_identity(&m)==info)||
        !fs::symlink_metadata(metadata).is_ok_and(|m|m.is_file()&&browse_identity(&m)==info)||
        !folder.metadata().is_ok_and(|m|m.is_dir()&&browse_identity(&m)==leaf){
        return Err("Trash item or metadata changed; reopen Properties".into());
    }
    Ok(())
}
#[cfg(test)]
fn summarize_opened_folder(entry:&Value,folder:&fs::File,root:&str,relative:&str,leaf:&str,info:&str)->Result<Value,String>{
    summarize_opened_folder_progress(entry,folder,root,relative,leaf,info,&mut super::summary_progress::SummaryProgress::new(false))
}
fn summarize_opened_folder_progress(entry:&Value,folder:&fs::File,root:&str,relative:&str,leaf:&str,info:&str,progress:&mut super::summary_progress::SummaryProgress)->Result<Value,String>{
    verify_summary_receipt(entry,root,leaf,info,folder)?;
    let mut summary=TrashSummary::default();
    summary.walk(folder,folder.metadata().map_err(|e|e.to_string())?.dev(),0,progress)?;
    // The held descriptor alone could refer to a moved-away child. Reopen
    // the exact selected route under the admitted root and compare both.
    let current=open_browse_entry(entry,root,relative,true)?;
    verify_summary_receipt(entry,root,leaf,info,folder)?;
    verify_summary_receipt(entry,root,leaf,info,&current)?;
    Ok(summary.value(true))
}
pub fn summarize_folder(stored:&str,root:&str,relative:&str,leaf:&str,info:&str,stream:bool)->Result<(),String>{
    // The caller must already hold the exact read-only describe receipt
    // (root, relative, leaf and .trashinfo identity). Do not substitute a
    // fresh path receipt when a selected object has changed.
    // This process performs no writes; default SIGTERM/SIGKILL cancellation
    // is safe and does not require waiting for an unrelated shared worker.
    let (entry,folder)=open_browse(stored,root,relative,true)?;
    let mut progress=super::summary_progress::SummaryProgress::new(stream);
    let mut result=summarize_opened_folder_progress(&entry,&folder,root,relative,leaf,info,&mut progress)?;
    if !stream {
        // Preserve the established scalar wire shape and limit failure.
        // Only the opt-in progress route exposes a verified known subtotal.
        if result["limited"]==true{return Err("Incomplete Trash contents: scan limit reached".into());}
        result.as_object_mut().unwrap().remove("limited");
    }
    progress.finish(result)
}
pub fn browse_preview(stored:&str,expected:&str,relative:&str,full:bool)->Result<(),String>{browse_preview_mode(stored,expected,relative,full,None)}
pub fn browse_preview_checked(stored:&str,expected:&str,relative:&str,full:bool,leaf:&str,info:&str)->Result<(),String>{
    if leaf.is_empty()||info.is_empty(){return Err("Missing Trash preview receipt; refresh the folder".into());}
    browse_preview_mode(stored,expected,relative,full,Some((leaf,info)))
}
fn browse_preview_mode(stored:&str,expected:&str,relative:&str,full:bool,receipt:Option<(&str,&str)>)->Result<(),String>{
    use std::{io::{Read,Write},os::{fd::AsRawFd,unix::fs::OpenOptionsExt}};
    let (entry,handle)=open_browse(stored,expected,relative,false)?;
    // The no-follow O_PATH lookup checked regular-file identity before any
    // read open. Open only our held descriptor, never a FIFO/device/replaced
    // pathname; the handle remains alive for the entire bounded read.
    let metadata=handle.metadata().map_err(|e|e.to_string())?;
    if let Some((leaf,info))=receipt{
        if browse_identity(&metadata)!=leaf{return Err("Trash item changed; refresh and select it again".into());}
        transfer_info_identity(&entry,Some(info))?;
    }
    let file=fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK|libc::O_CLOEXEC)
        .open(format!("/proc/self/fd/{}",handle.as_raw_fd())).map_err(|e|e.to_string())?;
    let opened=file.metadata().map_err(|e|e.to_string())?;
    if !opened.is_file()||opened.dev()!=metadata.dev()||opened.ino()!=metadata.ino(){return Err("No safe preview available".into());}
    let size=opened.size();
    let cap=if full {32*1024*1024}else{65536};
    if full&&size>cap{return Err("Trash preview is too large".into());}
    let mut bytes=Vec::new();
    bytes.try_reserve_exact(size.min(cap) as usize).map_err(|_|"Trash preview allocation failed")?;
    (&file).take(cap).read_to_end(&mut bytes).map_err(|e|e.to_string())?;
    still_listed(&entry,expected)?;
    if let Some((leaf,info))=receipt{
        let current=open_browse_entry(&entry,expected,relative,false)?;
        if !file.metadata().is_ok_and(|m|browse_identity(&m)==leaf)||!current.metadata().is_ok_and(|m|browse_identity(&m)==leaf){return Err("Trash item changed; refresh and select it again".into());}
        transfer_info_identity(&entry,Some(info))?;
    }
    let mut out=io::stdout().lock();
    out.write_all(&size.to_le_bytes()).and_then(|_|out.write_all(&bytes)).map_err(|e|e.to_string())
}

// Trash clipboard references are capabilities for listed objects, not ordinary
// paths into the private "files" directory. Never give a generic move command
// those storage paths: that would leave top-level .trashinfo metadata behind.
struct TransferSource {
    entry: Value,
    parent: fs::File,
    leaf: String,
    relative: String,
    metadata: fs::Metadata,
    name: String,
}
fn same_object(a: &str, b: &str) -> bool {
    let mut a=a.splitn(3,':');let mut b=b.splitn(3,':');
    a.next().zip(b.next()).is_some_and(|(a,b)|!a.is_empty()&&a==b)
        && a.next().zip(b.next()).is_some_and(|(a,b)|!a.is_empty()&&a==b)
        && a.next().is_some() && b.next().is_some()
}
fn transfer_listing()->HashMap<String,Value>{
    items().into_iter().filter_map(|item|Some((item["file"].as_str()?.to_owned(),item))).collect()
}
fn transfer_source(listed: &HashMap<String,Value>, stored: &str, expected: &str, relative: &str, snapshot: bool) -> Result<TransferSource, String> {
    use std::os::fd::AsRawFd;
    let child = checked_relative(relative)?;
    let stored_path = Path::new(stored);
    // A successful move of another child may change its parent's ctime.
    // The pasted leaf still must have exactly its captured identity; for
    // nested entries only the root's stable device/inode is compared.
    let entry = listed.get(stored).filter(|e| {
        e["identity"].as_str().is_some_and(|id| {
                if snapshot || relative.is_empty() { id == expected } else { same_object(id, expected) }
            })
    }).cloned().ok_or("Trash item no longer exists or changed")?;
    let root_dir = entry["dir"].as_bool().unwrap_or(false);
    let root = browse_open(libc::AT_FDCWD, stored_path, root_dir, false)?;
    let root_metadata = root.metadata().map_err(|e| e.to_string())?;
    let root_now = browse_identity(&root_metadata);
    if if snapshot || relative.is_empty() { root_now != expected } else { !same_object(&root_now, expected) } {
        return Err("Trash item no longer exists or changed".into());
    }
    let (parent, leaf, name) = if relative.is_empty() {
        let parent_path = stored_path.parent().ok_or("Invalid Trash path")?;
        let leaf = stored_path.file_name().and_then(|n| n.to_str()).ok_or("Invalid Trash filename")?;
        let name = entry["name"].as_str().ok_or("Invalid original filename")?;
        (browse_open(libc::AT_FDCWD, parent_path, true, false)?, leaf.to_owned(), name.to_owned())
    } else {
        if !root_dir { return Err("Trash item is not a directory".into()); }
        let leaf = child.file_name().and_then(|n| n.to_str()).ok_or("Invalid Trash filename")?;
        let p = child.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
        (browse_open(root.as_raw_fd(), p, true, true)?, leaf.to_owned(), leaf.to_owned())
    };
    if name.is_empty() || name == "." || name == ".." || name.contains('/') || name.contains('\0') {
        return Err("Invalid original filename".into());
    }
    let handle = browse_open(parent.as_raw_fd(), Path::new(&leaf), false, true)?;
    let metadata = handle.metadata().map_err(|e| e.to_string())?;
    if relative.is_empty() && browse_identity(&metadata) != expected {
        return Err("Trash item no longer exists or changed".into());
    }
    if !metadata.is_dir() && !metadata.is_file() && !metadata.file_type().is_symlink() {
        return Err("Unsupported special Trash item".into());
    }
    Ok(TransferSource { entry, parent, leaf, relative: relative.to_owned(), metadata, name })
}
pub fn transfer_describe(paths:&[String])->Result<(),String>{transfer_describe_mode(paths,false)}
pub fn transfer_describe_checked(paths:&[String])->Result<(),String>{transfer_describe_mode(paths,true)}
fn transfer_info_identity(entry:&Value,expected:Option<&str>)->Result<String,String>{
    let info=fs::symlink_metadata(entry["info"].as_str().ok_or("Invalid Trash metadata")?).map_err(|e|e.to_string())?;
    let actual=browse_identity(&info);
    if !info.is_file()||entry["info_identity"].as_str()!=Some(actual.as_str())||expected.is_some_and(|v|v!=actual.as_str()){return Err("Trash item or metadata changed; refresh and select it again".into());}
    Ok(actual)
}
fn transfer_describe_mode(paths:&[String],checked:bool)->Result<(),String>{
    let width=if checked{5}else{3};
    if paths.is_empty()||paths.len()%width!=0{return Err("Invalid Trash clipboard selection".into());}
    let listed=transfer_listing();let mut rows=Vec::new();
    for fields in paths.chunks_exact(width){
        let src=transfer_source(&listed,&fields[0],&fields[1],&fields[2],true)?;
        let leaf=browse_identity(&src.metadata);
        if checked&&(fields[3].is_empty()||fields[4].is_empty()||fields[3]!=leaf){return Err("Trash item changed; refresh and select it again".into());}
        let info=transfer_info_identity(&src.entry,checked.then(||fields[4].as_str()))?;
        rows.push(json!({"stored":fields[0],"root":fields[1],"relative":fields[2],"leaf":leaf,"name":src.name,"info":info}));
    }
    println!("{}",json!(rows));Ok(())
}
fn descriptor<'a>(row: &'a Value, key: &str) -> Result<&'a str, String> {
    row[key].as_str().ok_or_else(|| "Invalid Trash clipboard selection".into())
}
fn held_path(dir: &fs::File) -> PathBuf {
    use std::os::fd::AsRawFd;
    // External cp runs in a child with CLOEXEC descriptors; the originating
    // process retains its verified directory descriptor during the command.
    PathBuf::from(format!("/proc/{}/fd/{}", std::process::id(), dir.as_raw_fd()))
}
fn rename_noreplace(source: &Path, target: &Path) -> io::Result<()> {
    let a = std::ffi::CString::new(source.as_os_str().as_bytes())?;
    let b = std::ffi::CString::new(target.as_os_str().as_bytes())?;
    if unsafe { libc::renameat2(libc::AT_FDCWD, a.as_ptr(), libc::AT_FDCWD, b.as_ptr(), libc::RENAME_NOREPLACE) } == 0 {
        Ok(())
    } else { Err(io::Error::last_os_error()) }
}
struct TransferStage { path: PathBuf, preserve: bool, identity: (u64,u64) }
impl TransferStage {
    fn new(dir: &Path) -> Result<Self, String> {
        let mut bytes = std::ffi::CString::new(dir.join(".myfm-trash-transfer-XXXXXX").as_os_str().as_bytes())
            .map_err(|e| e.to_string())?.into_bytes_with_nul();
        if unsafe { libc::mkdtemp(bytes.as_mut_ptr().cast()) }.is_null() {
            return Err(io::Error::last_os_error().to_string());
        }
        bytes.pop();
        let path=PathBuf::from(std::ffi::OsString::from_vec(bytes));
        let m=fs::symlink_metadata(&path).map_err(|e|e.to_string())?;
        Ok(Self { path, preserve: false, identity:(m.dev(),m.ino()) })
    }
    fn payload(&self) -> PathBuf { self.path.join("payload") }
    fn cleanup(&self)->Result<(),String>{
        let m=fs::symlink_metadata(&self.path).map_err(|e|e.to_string())?;
        if !m.is_dir() || (m.dev(),m.ino())!=self.identity {return Err("Transfer staging directory changed".into());}
        let expected=browse_identity(&m);
        crate::delete::remove_checked(&self.path,Some(&expected))
    }
}
impl Drop for TransferStage {
    fn drop(&mut self) { if !self.preserve { let _ = self.cleanup(); } }
}
fn verify_leaf(path: &Path, expected: &str) -> Result<(), String> {
    if fs::symlink_metadata(path).is_ok_and(|m| browse_identity(&m) == expected) {
        Ok(())
    } else { Err("Trash item no longer exists or changed".into()) }
}
// Rename advances ctime on the detached root. Everything else that
// describes its content and permissions must still match the copied source.
fn detached_stamp(m: &fs::Metadata) -> (u64,u64,u64,u64,u32,u32,u32,i64,i64) {
    (m.dev(),m.ino(),m.size(),m.nlink(),m.mode(),m.uid(),m.gid(),m.mtime(),m.mtime_nsec())
}
fn tree_receipt(path: &Path, device: u64) -> Result<u64, String> {
    use std::hash::{Hash, Hasher};
    // For cross-device cuts a directory is copied before deleting it.
    // Detect changes anywhere in that tree between the two passes, with
    // bounded traversal memory and without following symlinks or mounts.
    fn visit(handle: &fs::File, relative: &Path, device: u64, h: &mut impl Hasher, depth:usize) -> Result<(), String> {
        if depth>512{return Err("Trash folder nesting exceeds safe traversal depth".into());}
        let m=handle.metadata().map_err(|e|e.to_string())?;
        if m.dev()!=device { return Err("Trash folder crosses a filesystem boundary".into()); }
        if !m.is_dir() && !m.is_file() && !m.file_type().is_symlink() {
            return Err("Trash folder contains an unsupported special file".into());
        }
        relative.hash(h);
        if relative.as_os_str().is_empty() {detached_stamp(&m).hash(h);}
        else {browse_identity(&m).hash(h);}
        m.mtime().hash(h);m.mtime_nsec().hash(h);
        if m.is_dir() {
            let mut names=fs::read_dir(crate::delete::held_path(handle)).map_err(|e|e.to_string())?
                .map(|e|e.map(|x|x.file_name())).collect::<Result<Vec<_>,_>>().map_err(|e|e.to_string())?;
            names.sort_unstable();
            for name in names {
                let child=crate::delete::open_child(handle,&name)?;
                visit(&child,&relative.join(&name),device,h,depth+1)?;
            }
        }
        Ok(())
    }
    crate::delete::guard_mounts(path)?;
    let parent=fs::File::open(path.parent().ok_or("Invalid Trash parent")?).map_err(|e|e.to_string())?;
    let root=crate::delete::open_child(&parent,path.file_name().ok_or("Invalid Trash root")?)?;
    let mut h=std::hash::DefaultHasher::new();
    visit(&root,Path::new(""),device,&mut h,0)?;
    Ok(h.finish())
}

fn remove_info(src: &TransferSource, expected: &str) -> Result<(), String> {
    if src.relative.is_empty() {
        // Recheck the metadata object type; do not traverse a replaced link.
        let info = Path::new(src.entry["info"].as_str().ok_or("Invalid Trash metadata")?);
        let parent=browse_open(libc::AT_FDCWD,info.parent().ok_or("Invalid Trash metadata")?,true,false)?;
        let held=held_path(&parent).join(info.file_name().ok_or("Invalid Trash metadata")?);
        if !fs::symlink_metadata(&held).is_ok_and(|m| m.is_file() && browse_identity(&m)==expected) { return Err("Trash metadata changed".into()); }
        fs::remove_file(held).map_err(|e| e.to_string())?;
    }
    Ok(())
}
// The paired Trash transaction can safely move an entire top-level item
// on the same mount. Descendants and cross-mount moves need a different
// paired publication/cleanup contract and are not admitted for drag Move.
fn checked_virtual_move_entry(listed:&HashMap<String,Value>,row:&Value,dest:&crate::drop_ingress::VirtualDestination)->Result<(Value,String),String>{
    dest.check()?;
    let stored=descriptor(row,"stored")?;let root=descriptor(row,"root")?;
    let expected=descriptor(row,"leaf")?;let info=descriptor(row,"info")?;
    if !descriptor(row,"relative")?.is_empty()||root!=expected{return Err("Drag Move requires complete Trash items".into());}
    let src=transfer_source(listed,stored,root,"",true)?;
    if browse_identity(&src.metadata)!=expected||src.name!=descriptor(row,"name")?{return Err("Trash item changed before drag Move".into());}
    transfer_info_identity(&src.entry,Some(info))?;
    if mount_id(&src.parent)?!=mount_id(&dest.handle)?{return Err("Drag Move requires the same mount; Copy is available".into());}
    let target=held_path(&dest.handle).join(&src.name);
    match fs::symlink_metadata(target){Ok(_)=>return Err(format!("Destination exists: {}",src.name)),Err(e) if e.kind()==io::ErrorKind::NotFound=>{},Err(e)=>return Err(e.to_string())}
    Ok((src.entry,src.name))
}
fn transfer_item(listed: &HashMap<String,Value>, row: &Value, dest: &Path, moving: bool,checked:Option<&crate::drop_ingress::VirtualDestination>) -> Result<(PathBuf, Option<String>), String> {
    if let Some(pinned)=checked.filter(|_|moving){
        let (entry,name)=checked_virtual_move_entry(listed,row,pinned)?;
        let target=dest.join(&name);let visible=pinned.path.join(&name);
        checked_trash_entry_guarded(&entry,Some((&target,&visible)),||{},||pinned.check())?;
        return Ok((target,None));
    }
    let stored = descriptor(row,"stored")?;
    let root = descriptor(row,"root")?;
    let relative = descriptor(row,"relative")?;
    let expected = descriptor(row,"leaf")?;
    let expected_info = descriptor(row,"info")?;
    let src = transfer_source(listed, stored, root, relative, false)?;
    let info = Path::new(src.entry["info"].as_str().ok_or("Invalid Trash metadata")?);
    if src.entry["info_identity"].as_str()!=Some(expected_info) || !fs::symlink_metadata(info).is_ok_and(|m|m.is_file() && browse_identity(&m)==expected_info) || src.name!=descriptor(row,"name")? { return Err("Trash metadata changed".into()); }
    if browse_identity(&src.metadata) != expected { return Err("Trash item no longer exists or changed".into()); }
    let target = dest.join(&src.name);
    let source = held_path(&src.parent).join(&src.leaf);
    if fs::symlink_metadata(&target).is_ok() {return Err(format!("Destination exists: {}",src.name));}
    verify_leaf(&source, expected)?;
    if src.metadata.is_dir() { crate::delete::guard_mounts(&source)?; }
    if let Some(pinned)=checked{pinned.check()?;}
    if moving && src.metadata.dev() == fs::metadata(dest).map_err(|e| e.to_string())?.dev() {
        // Same-filesystem move is an atomic, non-overwriting rename. Only the
        // root move consumes its .trashinfo; moving descendants keeps it.
        match rename_noreplace(&source, &target) {
            Ok(())=>{
                if !fs::symlink_metadata(&target).is_ok_and(|m|same_object(&browse_identity(&m),expected)) {
                    let rolled_back=rename_noreplace(&target,&source).is_ok();
                    return Err(if rolled_back{"Trash item changed during move; operation rolled back".into()}else{"Trash item changed during move; destination retained for recovery".into()});
                }
                return Ok((target, remove_info(&src, expected_info).err().map(|e| format!("Item moved, but Trash metadata cleanup failed: {e}"))));
            }
            // Separate mounts can report the same st_dev even when the
            // kernel cannot rename between them. Use the safe staged path.
            Err(e) if e.raw_os_error()==Some(libc::EXDEV)=>{},
            Err(e)=>return Err(e.to_string()),
        }
    }
    // Stage in the destination filesystem. A copy failure, conflict, or
    // changed source leaves the original Trash object and metadata intact.
    let stage = TransferStage::new(dest)?;
    let receipt = if src.metadata.is_dir() { Some(tree_receipt(&source, src.metadata.dev())?) } else { None };
    let outcome = std::process::Command::new("cp")
        .args(["-a","--reflink=auto","--one-file-system","--no-target-directory","--"])
        .arg(&source).arg(stage.payload()).output().map_err(|e| e.to_string())?;
    if !outcome.status.success() {
        return Err(format!("Trash copy failed: {}", String::from_utf8_lossy(&outcome.stderr).trim()));
    }
    verify_leaf(&source, expected)?;
    if let Some(receipt) = receipt {
        if tree_receipt(&source, src.metadata.dev())? != receipt { return Err("Trash folder changed during copy".into()); }
    }
    if let Some(pinned)=checked{pinned.check()?;}
    rename_noreplace(&stage.payload(), &target).map_err(|e| e.to_string())?;
    if let Some(pinned)=checked{pinned.check().map_err(|_|"Drop directory changed during publication; published data retained, Trash source unchanged".to_owned())?;}
    if !moving { return Ok((target, None)); }
    // Cross-device cut: only after the full copy is published atomically
    // detach the source in its own filesystem. Keep data recoverable if
    // source cleanup fails; never risk removing the finished destination.
    if let Err(e) = verify_leaf(&source, expected) {
        return Err(format!("Copied to {}, original retained: {e}", src.name));
    }
    let mut removed = TransferStage::new(&held_path(&src.parent))
        .map_err(|e| format!("Copied to {}, original retained: {e}",src.name))?;
    let payload = removed.payload();
    rename_noreplace(&source, &payload)
        .map_err(|e| format!("Copied to {}, original retained: {e}",src.name))?;
    // A descendant may have changed after we validated the copy but before
    // detaching the source, without changing the source directory's inode.
    // Check the detached object before consuming metadata or deleting it.
    let retained = fs::symlink_metadata(&payload).is_ok_and(|m|detached_stamp(&m)==detached_stamp(&src.metadata))
        && receipt.is_none_or(|r|tree_receipt(&payload,src.metadata.dev()).is_ok_and(|actual|actual==r));
    let recovery = (if relative.is_empty(){PathBuf::from(stored)}else{Path::new(stored).join(relative)}).parent().unwrap_or(Path::new(stored)).join(removed.path.file_name().unwrap()).join("payload");
    if !retained {
        removed.preserve=true;
        if rename_noreplace(&payload,&source).is_ok() {
            removed.preserve=false;
            return Err("Destination copy completed; changed source restored to Trash".into());
        }
        return Err(format!("Destination copy completed; changed source retained for recovery at {}",recovery.display()));
    }
    if let Err(e) = remove_info(&src, expected_info) {
        removed.preserve = true;
        let recovery = (if relative.is_empty(){PathBuf::from(stored)}else{Path::new(stored).join(relative)}).parent().unwrap_or(Path::new(stored)).join(removed.path.file_name().unwrap()).join("payload");
        return Ok((target, Some(format!("Item moved, but Trash metadata cleanup failed: {e}. Source backup retained at {}", recovery.display()))));
    }
    if let Err(e) = removed.cleanup() {
        removed.preserve = true;
        let recovery = (if relative.is_empty(){PathBuf::from(stored)}else{Path::new(stored).join(relative)}).parent().unwrap_or(Path::new(stored)).join(removed.path.file_name().unwrap()).join("payload");
        return Ok((target, Some(format!("Item moved, but source cleanup failed: {e}. Remaining backup at {}", recovery.display()))));
    }
    Ok((target, None))
}
pub fn undo_nested_move(raw:&str)->Result<(),String>{nested_move::undo(raw)}
pub fn undo_cross_mount_move()->Result<(),String>{cross_mount_move::undo_stdin()}
pub fn undo_nested_cross_mount_move()->Result<(),String>{nested_move::undo_cross_stdin()}
pub fn transfer_paste(mode: &str, destination: &str, descriptors: &[String]) -> Result<(), String> {
    transfer_paste_controlled(mode,destination,descriptors,None)
}
pub(super) fn transfer_paste_controlled(mode:&str,destination:&str,descriptors:&[String],control:Option<&super::task_control::Control>)->Result<(),String>{
    transfer_paste_impl(mode,destination,descriptors,control,None)
}
pub(super) fn transfer_paste_checked(mode:&str,destination:&crate::drop_ingress::VirtualDestination,descriptors:&[String],control:&super::task_control::Control)->Result<(),String>{
    let name=destination.path.to_str().ok_or("Invalid drop destination")?;
    transfer_paste_impl(mode,name,descriptors,Some(control),Some(destination))
}
fn transfer_paste_impl(mode:&str,destination:&str,descriptors:&[String],control:Option<&super::task_control::Control>,checked:Option<&crate::drop_ingress::VirtualDestination>)->Result<(),String>{
    // Same boundary contract as ordinary Move: a started Trash item is
    // one transaction through staging, publication and possible source
    // cleanup. Never stop its cp/rename/deletion midway.
    if control.is_some_and(|c| !c.boundary()) {return Ok(());}
    let emit=|line:std::fmt::Arguments<'_>|{
        if let Some(c)=control { c.send_line(line) } else { super::task_control::write_line(line) }
    };
    let moving = match mode { "move"=>true,"copy"=>false,_=>return Err("Invalid Trash clipboard operation".into()) };
    let dest=if let Some(pinned)=checked{pinned.check()?;pinned.path.clone()}else{Path::new(destination).canonicalize().map_err(|e|e.to_string())?};
    if !dest.is_dir() || roots().iter().any(|(r,_)| r.canonicalize().is_ok_and(|p| dest.starts_with(p))) {
        return Err("Choose a regular destination outside Trash".into());
    }
    let dest_handle=if let Some(pinned)=checked{pinned.handle.try_clone().map_err(|e|e.to_string())?}else{browse_open(libc::AT_FDCWD,&dest,true,false)?};
    let dest_fd = held_path(&dest_handle);
    let mut seen = HashSet::new();
    let mut rows = Vec::new();
    for raw in descriptors {
        let row: Value = serde_json::from_str(raw).map_err(|_|"Invalid Trash clipboard selection")?;
        let key=(descriptor(&row,"stored")?.to_owned(),descriptor(&row,"relative")?.to_owned());
        if !seen.insert(key) { return Err("Duplicate Trash clipboard item".into()); }
        rows.push(row);
    }
    for (stored,relative) in &seen {
        if !relative.is_empty() && (seen.contains(&(stored.clone(),String::new()))
            || relative.match_indices('/').any(|(i,_)|seen.contains(&(stored.clone(),relative[..i].to_owned())))) {
            return Err("Overlapping Trash clipboard items".into());
        }
    }
    if rows.is_empty() { return Err("Empty Trash clipboard".into()); }
    if control.is_some_and(|c| !c.boundary()) {return Ok(());}
    let listed=transfer_listing();
    let mut nested_state=nested_move::State::default();
    let mut nested=HashMap::new();let mut cross=HashMap::new();
    let mut blocked_roots=HashSet::new();
    if let Some(pinned)=checked.filter(|_|moving){
        let mut targets=HashSet::new();
        for (i,row) in rows.iter().enumerate(){
            let name=if descriptor(row,"relative")?.is_empty(){
                let src=transfer_source(&listed,descriptor(row,"stored")?,descriptor(row,"root")?,"",true)?;
                if mount_id(&src.parent)?!=mount_id(&pinned.handle)?{
                    let src=cross_mount_move::Source::admit(&listed,row,pinned)?;
                    let name=src.name().to_owned();cross.insert(i,src);name
                }else{checked_virtual_move_entry(&listed,row,pinned)?.1}
            }else{
                let src=nested_move::Source::admit(&listed,row,pinned,&mut nested_state)?;
                let name=src.name().to_owned();nested.insert(i,src);name
            };
            if !targets.insert(name){return Err("Duplicate drag Move destination".into());}
        }
    }
    let mut errors = Vec::new();
    for (i,row) in rows.iter().enumerate() {
        // Cancellation retains earlier committed items and errors; a
        // clean stop never consumes an unstarted Trash capability.
        if control.is_some_and(|c| !c.boundary()) {break;}
        if let Some(pinned)=checked{pinned.check()?;}
        let mut nested_receipt=None;let mut cross_receipt=None;
        let outcome=if let Some(source)=cross.get(&i){
            match source.execute(checked.expect("checked cross-mount Move"),|_|{}){
                Ok((target,undo,warning))=>{cross_receipt=Some(undo);Ok((target,warning))}
                Err(e)=>Err(e)
            }
        }else if let Some(source)=nested.get(&i){
            let stored=descriptor(row,"stored")?;
            if blocked_roots.contains(stored){Err("Earlier nested move left this Trash root uncertain; remaining children retained".into())}
            else if source.is_cross(){match source.execute_cross(checked.expect("checked nested cross-mount Move"),&mut nested_state,|_|{}){
                Ok((target,undo,update,warning))=>{nested_receipt=Some((undo,update,true));Ok((target,warning))}
                Err(e)=>{blocked_roots.insert(stored.to_owned());Err(e)}
            }}
            else{match source.execute(checked.expect("checked nested Move"),&mut nested_state,||{}){
                Ok((target,undo,update))=>{nested_receipt=Some((undo,update,false));Ok((target,None))}
                Err(e)=>{blocked_roots.insert(stored.to_owned());Err(e)}
            }}
        }else{transfer_item(&listed,row,&dest_fd,moving,checked)};
        match outcome {
            Ok((target, warning)) => {
                if moving {
                    let _=emit(format_args!("trash-consumed {i}"));
                    let stored=row["stored"].as_str().unwrap();
                    let old=row["root"].as_str().unwrap();
                    if let Some(undo)=cross_receipt{
                        let _=emit(format_args!("undo-trash-cross-mount {undo}"));
                        let _=emit(format_args!("trash-root {}",json!({"stored":stored,"old":old,"identity":""})));
                    }else if let Some((undo,update,cross_mount))=nested_receipt{
                        // Exact transitions only; the old generic Trash
                        // dev/inode refresh may revive other stale aliases.
                        let _=emit(format_args!("nested-root-update {update}"));
                        let _=if cross_mount{emit(format_args!("undo-trash-nested-cross {undo}"))}else{emit(format_args!("undo-trash-nested {undo}"))};
                    }else{
                        let now=fs::symlink_metadata(stored).ok().map(|m|browse_identity(&m))
                            .filter(|id|same_object(id,old)).unwrap_or_default();
                        let _=emit(format_args!("trash-root {}",json!({"stored":stored,"old":old,"identity":now})));
                    }
                }
                let actual = dest.join(target.file_name().unwrap());
                let _=emit(format_args!("changed {}",json!({"path":actual,"recursive":true})));
                if !moving && fs::symlink_metadata(&target).is_ok_and(|m| m.is_file()||m.file_type().is_symlink()) {
                    if let Ok(identity) = super::undo::identity(&target) {
                        let _=emit(format_args!("undo-copy {}",json!({"from":actual,"identity":identity})));
                    }
                }
                if let Some(warning) = warning { errors.push(warning); }
            }
            Err(e) => errors.push(format!("{}: {e}",row["name"].as_str().unwrap_or("Trash item"))),
        }
        let _=emit(format_args!("{} {}",i+1,rows.len()));
    }
    if errors.is_empty() { Ok(()) } else { Err(errors.join("\n")) }
}

#[cfg(test)]
mod transfer_receipt_tests {
    use super::*;
    #[test]
    fn detach_preserves_receipt_but_changed_descendant_does_not() {
        let work=std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&work).unwrap();
        let stage=TransferStage::new(&work).unwrap();
        let source=stage.path.join("source");
        let detached=stage.path.join("detached");
        fs::create_dir(&source).unwrap();
        fs::write(source.join("child"),b"before").unwrap();
        let dev=fs::symlink_metadata(&source).unwrap().dev();
        let initial=tree_receipt(&source,dev).unwrap();
        let source_stamp=detached_stamp(&fs::symlink_metadata(&source).unwrap());
        rename_noreplace(&source,&detached).unwrap();
        assert_eq!(tree_receipt(&detached,dev).unwrap(),initial);
        assert_eq!(detached_stamp(&fs::symlink_metadata(&detached).unwrap()),source_stamp);
        fs::write(detached.join("child"),b"changed after copying").unwrap();
        assert_ne!(tree_receipt(&detached,dev).unwrap(),initial);
        // The directory's own stable metadata can remain unchanged even
        // though its nested data differs. The post-detach receipt matters.
        assert_eq!(detached_stamp(&fs::symlink_metadata(&detached).unwrap()),source_stamp);
        let file=stage.path.join("file");
        let renamed=stage.path.join("renamed");
        fs::write(&file,b"original").unwrap();
        let before=detached_stamp(&fs::symlink_metadata(&file).unwrap());
        rename_noreplace(&file,&renamed).unwrap();
        assert_eq!(detached_stamp(&fs::symlink_metadata(&renamed).unwrap()),before);
        fs::write(&renamed,b"changed length").unwrap();
        assert_ne!(detached_stamp(&fs::symlink_metadata(&renamed).unwrap()),before);
    }
}

#[cfg(test)]
mod trash_summary_tests {
    use super::*;
    #[test]
    fn exact_trash_lookup_needs_no_directory_enumeration_and_rejects_aliases(){
        let tmp=std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&tmp).unwrap();
        let fixture=TransferStage::new(&tmp).unwrap();
        let root=fixture.path.join("Trash");
        let files=root.join("files");let infos=root.join("info");
        fs::create_dir_all(&files).unwrap();fs::create_dir(&infos).unwrap();
        let stored=files.join("chosen name");
        fs::write(&stored,b"payload").unwrap();
        let info_path=infos.join("chosen name.trashinfo");
        fs::write(&info_path,b"[Trash Info]\nPath=/original%20name\nDeletionDate=2026-01-01T00:00:00\n").unwrap();
        fs::write(infos.join("unrelated.trashinfo"),b"not a valid record").unwrap();
        let expected=browse_identity(&stored.symlink_metadata().unwrap());
        let selected=stored.to_str().unwrap();
        assert_eq!(exact_trash_name(&root,selected),Some("chosen name"));
        for bad in [format!("{}/./chosen name",files.display()),
            format!("{}//chosen name",files.display()),
            format!("{}/chosen name/",files.display()),
            format!("{}/../files/chosen name",files.display()),
            format!("{}/child/item",files.display()),
            files.display().to_string(),
            format!("{}/chosen name",infos.display())]{
            assert!(exact_trash_name(&root,&bad).is_none(),"{bad}");
        }
        // Direct known-name access needs only search permission. Under the
        // ordinary UID the old read_dir implementation would fail here.
        fs::set_permissions(&infos,fs::Permissions::from_mode(0o300)).unwrap();
        let enumerated=fs::read_dir(&infos).is_ok();
        let row=exact_trash_row(&root,None,selected,&expected);
        fs::set_permissions(&infos,fs::Permissions::from_mode(0o700)).unwrap();
        if unsafe{libc::geteuid()}!=0{assert!(!enumerated);}
        let row=row.unwrap();
        assert_eq!(row["original"],"/original name");
        assert_eq!(row["file"],selected);
        assert_eq!(row["identity"],expected);
        assert!(exact_trash_row(&root,None,selected,"stale").is_none());
        fs::rename(&info_path,infos.join("retired")).unwrap();
        std::os::unix::fs::symlink(infos.join("retired"),&info_path).unwrap();
        assert!(exact_trash_row(&root,None,selected,&expected).is_none());
        fs::remove_file(&info_path).unwrap();
        fs::write(&info_path,b"[Trash Info]\nPath=../escape\n").unwrap();
        assert!(exact_trash_row(&root,Some(fixture.path.as_path()),selected,&expected).is_none());
        fs::write(&info_path,b"[Trash Info]\nPath=/valid\n").unwrap();
        fs::rename(&stored,files.join("retired")).unwrap();
        fs::write(&stored,b"replacement").unwrap();
        assert!(exact_trash_row(&root,None,selected,&expected).is_none());
    }

    #[test]
    fn browse_receipts_bind_each_visible_folder_without_changing_legacy_rows(){
        let tmp=std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&tmp).unwrap();
        let fixture=TransferStage::new(&tmp).unwrap();
        let folder=fixture.path.join("parent");
        fs::create_dir(&folder).unwrap();
        let first=folder.join("first");let second=folder.join("second");
        fs::create_dir(&first).unwrap();fs::create_dir(&second).unwrap();
        fs::write(folder.join("file"),b"bytes").unwrap();
        std::os::unix::fs::symlink(&first,folder.join("link")).unwrap();
        let opened=fs::File::open(&folder).unwrap();
        let (rows,names,side)=browse_rows(&opened,BrowseReceipts::DirectoryText).unwrap();
        let (legacy,old_names,empty)=browse_rows(&opened,BrowseReceipts::None).unwrap();
        assert_eq!(rows.len(),4);assert_eq!(legacy.len(),4);assert!(empty.is_empty());
        let mut found=std::collections::HashSet::new();
        for row in &rows{
            let name=&names[row.offset as usize..(row.offset+row.len) as usize];
            let old=legacy.iter().find(|e|&old_names[e.offset as usize..(e.offset+e.len) as usize]==name).unwrap();
            assert_eq!((row.size,row.mtime,row.flags),(old.size,old.mtime,old.flags));assert_eq!(old.reserved,0);
            if row.flags&1==0{assert_eq!(row.reserved,0);continue;}
            let offset=row.reserved.checked_sub(1).unwrap() as usize;
            let n=u16::from_le_bytes(side[offset..offset+2].try_into().unwrap()) as usize;
            let receipt=std::str::from_utf8(&side[offset+2..offset+2+n]).unwrap();
            let child=folder.join(std::ffi::OsStr::from_bytes(name));
            assert_eq!(receipt,browse_identity(&child.symlink_metadata().unwrap()));
            found.insert(receipt);
        }
        assert_eq!(found.len(),2);
        let (packed,packed_names,packed_side)=browse_rows(&opened,BrowseReceipts::AllPacked).unwrap();
        assert_eq!(packed_side.len(),4*PACKED_BROWSE_RECEIPT_BYTES);
        for row in &packed{
            let name=&packed_names[row.offset as usize..(row.offset+row.len) as usize];
            let meta=folder.join(std::ffi::OsStr::from_bytes(name)).symlink_metadata().unwrap();
            let offset=row.reserved.checked_sub(1).unwrap() as usize;assert_eq!(offset%PACKED_BROWSE_RECEIPT_BYTES,0);
            let p=&packed_side[offset..offset+PACKED_BROWSE_RECEIPT_BYTES];
            assert_eq!(u64::from_le_bytes(p[..8].try_into().unwrap()),meta.dev());
            assert_eq!(u64::from_le_bytes(p[8..16].try_into().unwrap()),meta.ino());
            assert_eq!(i64::from_le_bytes(p[16..24].try_into().unwrap()),meta.ctime());
            assert_eq!(u32::from_le_bytes(p[24..28].try_into().unwrap()) as i64,meta.ctime_nsec());
            assert_eq!(u32::from_le_bytes(p[28..32].try_into().unwrap()),meta.mode());assert_eq!(row.size,meta.size());
        }
        let mut large=Vec::new();let meta=first.symlink_metadata().unwrap();
        let count=BROWSE_RECEIPT_BYTES/PACKED_BROWSE_RECEIPT_BYTES+1;
        for index in 0..count{assert_eq!(append_packed_browse_receipt(&mut large,&meta).unwrap() as usize,index*PACKED_BROWSE_RECEIPT_BYTES+1);}
        assert_eq!(large.len(),count*PACKED_BROWSE_RECEIPT_BYTES);assert!(large.len()>BROWSE_RECEIPT_BYTES);
        assert!(checked_relative("child/../escape").is_err());
        assert!(checked_relative("/absolute").is_err());
    }

    #[test]
    fn descriptor_summary_counts_hardlinks_without_following_symlinks_and_rechecks_receipts(){
        let tmp=std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&tmp).unwrap();
        let fixture=TransferStage::new(&tmp).unwrap();
        let stored=fixture.path.join("stored");
        let selected=stored.join("selected");
        let sub=selected.join("sub");
        fs::create_dir_all(&sub).unwrap();
        let original=selected.join("data");
        fs::write(&original,b"contents").unwrap();
        fs::hard_link(&original,sub.join("hardlink")).unwrap();
        let outside=fixture.path.join("outside");
        fs::create_dir(&outside).unwrap();
        fs::write(outside.join("not-in-summary"),b"must not follow").unwrap();
        let link=sub.join("link");
        std::os::unix::fs::symlink(&outside,&link).unwrap();
        let info_path=fixture.path.join("entry.trashinfo");
        fs::write(&info_path,b"[Trash Info]\nPath=/synthetic\n").unwrap();
        let root=browse_identity(&stored.symlink_metadata().unwrap());
        let leaf=browse_identity(&selected.symlink_metadata().unwrap());
        let info=browse_identity(&info_path.symlink_metadata().unwrap());
        // Inject only a synthetic previously listed receipt, without
        // touching environment variables or discovering real Trash roots.
        let entry=json!({"file":stored,"info":info_path,"identity":root,
            "info_identity":info,"dir":true});
        let folder=open_browse_entry(&entry,&root,"selected",true).unwrap();
        let result=summarize_opened_folder(&entry,&folder,&root,"selected",&leaf,&info).unwrap();
        let observed=[sub,original,link].map(|p|p.symlink_metadata().unwrap());
        let apparent:u64=observed.iter().map(|m|m.size()).sum();
        let allocated:u64=observed.iter().map(|m|m.blocks()*512).sum();
        assert_eq!(result["items"],4);assert_eq!(result["errors"],0);
        assert_eq!(result["apparent"],apparent.to_string());
        assert_eq!(result["allocated"],allocated.to_string());
        assert_eq!(result["complete"],true);
        // Exercise the real descriptor walk with just one remaining entry,
        // avoiding a 100k-file fixture. Stop all further descent on the cap,
        // but still unwind through every opened directory's identity check.
        let mut near_cap=TrashSummary{attempted:TRASH_SUMMARY_ENTRIES-1,..Default::default()};
        let mut no_progress=super::super::summary_progress::SummaryProgress::new(false);
        near_cap.walk(&folder,folder.metadata().unwrap().dev(),0,&mut no_progress).unwrap();
        assert_eq!(near_cap.items,1);
        assert!(near_cap.limited);
        assert_eq!(near_cap.errors,0);
        assert!(near_cap.apparent<=apparent&&near_cap.allocated<=allocated);
        assert_eq!(near_cap.value(true)["complete"],false);
        assert!(open_browse_entry(&entry,&root,"selected/sub/link",true).is_err());
        assert!(open_browse_entry(&entry,&root,"selected/../outside",true).is_err());
        assert!(summarize_opened_folder(&entry,&folder,&root,"selected","bad-leaf",&info).is_err());
        assert!(summarize_opened_folder(&entry,&folder,&root,"selected",&leaf,"bad-info").is_err());
        fs::rename(&info_path,fixture.path.join("old-info")).unwrap();
        fs::write(&info_path,b"[Trash Info]\nPath=/replacement\n").unwrap();
        assert!(summarize_opened_folder(&entry,&folder,&root,"selected",&leaf,&info).is_err());
    }
    #[test]
    fn descriptor_summary_rejects_nested_leaf_replacement_without_root_change(){
        let tmp=std::env::current_dir().unwrap().join(".tmp");
        fs::create_dir_all(&tmp).unwrap();
        let fixture=TransferStage::new(&tmp).unwrap();
        let stored=fixture.path.join("stored");let parent=stored.join("parent");
        let selected=parent.join("selected");fs::create_dir_all(&selected).unwrap();
        let info_path=fixture.path.join("entry.trashinfo");fs::write(&info_path,b"metadata").unwrap();
        let root=browse_identity(&stored.symlink_metadata().unwrap());
        let leaf=browse_identity(&selected.symlink_metadata().unwrap());
        let info=browse_identity(&info_path.symlink_metadata().unwrap());
        let entry=json!({"file":stored,"info":info_path,"identity":root,"info_identity":info,"dir":true});
        let folder=open_browse_entry(&entry,&root,"parent/selected",true).unwrap();
        fs::rename(&selected,parent.join("old")).unwrap();fs::create_dir(&selected).unwrap();
        assert_eq!(browse_identity(&stored.symlink_metadata().unwrap()),root);
        assert!(summarize_opened_folder(&entry,&folder,&root,"parent/selected",&leaf,&info).is_err());
        let mut bounded=TrashSummary{attempted:TRASH_SUMMARY_ENTRIES,..Default::default()};
        assert!(!bounded.attempt());
        assert_eq!(bounded.value(true)["limited"],true);
        assert_eq!(bounded.value(true)["complete"],false);
    }
}

#[cfg(test)]
mod checked_archive_trash_tests {
    use super::*;
    #[test]
    fn trash_isolated_mounts_and_shared_roots(){
        let here=TransferStage::new(&std::env::current_dir().unwrap()).unwrap();
        let Ok(other)=TransferStage::new(Path::new("/dev/shm")) else{return;};
        let mut roots=Vec::new();
        for area in [&here,&other]{
            let top=&area.path;
            if top==&other.path{
                let shared=top.join(".Trash");
                fs::create_dir(&shared).unwrap();
                assert_ne!(volume_root(top).parent(),Some(shared.as_path()));
                fs::set_permissions(&shared,fs::Permissions::from_mode(0o1777)).unwrap();
                assert_eq!(volume_root(top).parent(),Some(shared.as_path()));
            }
            let root=volume_root(top);
            let parent=fs::File::open(root.parent().unwrap()).unwrap();
            let dir=ensure_dir(&parent,root.file_name().unwrap()).unwrap();
            for sub in ["files","info"]{
                ensure_dir(&dir,sub.as_ref()).unwrap();
                fs::set_permissions(root.join(sub),fs::Permissions::from_mode(0o755)).unwrap();
            }
            fs::set_permissions(&root,fs::Permissions::from_mode(0o755)).unwrap();
            assert!(!safe_root(&dir,false));
            fs::set_permissions(&root,fs::Permissions::from_mode(0o700)).unwrap();
            let source=top.join("same name");
            fs::write(&source,b"test").unwrap();
            let meta=fs::metadata(&source).unwrap();
            let id=browse_identity(&meta);
            assert!(move_in(&source,&id,roots.clone()).is_err());
            assert_eq!(fs::read(&source).unwrap(),b"test");
            let target=(root,Some(top.clone()));
            let (file,_,_)=move_in(&source,&id,vec![target.clone()]).unwrap();
            roots.push(target);
            let moved=fs::metadata(file).unwrap();
            assert_eq!((meta.dev(),meta.ino()),(moved.dev(),moved.ino()));
        }
        let rows=items_from(roots);
        assert_eq!(rows.len(),2);
        assert_ne!(rows[0]["volume"],rows[1]["volume"]);
        for row in rows{
            let path=Path::new(row["volume"].as_str().unwrap()).join("same name");
            assert_eq!(row["original"],json!(path));
            change_entry("restore",&row).unwrap();
            assert_eq!(fs::read(path).unwrap(),b"test");
        }
    }
    #[test]
    fn checked_archive_trash_preserves_identity_and_original_path(){
        let root=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&root).unwrap();
        let fixture=TransferStage::new(&root).unwrap();
        let trash=fixture.path.join("Trash");
        for p in [&trash, &trash.join("files"), &trash.join("info")]{
            fs::create_dir(p).unwrap();fs::set_permissions(p,fs::Permissions::from_mode(0o700)).unwrap();
        }
        let a=fixture.path.join("original % name.zip");fs::write(&a,b"archive").unwrap();
        let expected=super::super::undo::identity(&a).unwrap();
        let prior=fs::metadata(&a).unwrap();
        assert!(move_in(&a,&expected,vec![]).is_err());assert!(a.exists());
        let candidates=vec![(trash.clone(),None)];
        let (file,id,_)=move_in(&a,&expected,candidates.clone()).unwrap();
        assert!(!a.exists());assert_eq!(fs::read(&file).unwrap(),b"archive");
        let after=fs::metadata(&file).unwrap();assert_eq!((prior.dev(),prior.ino()),(after.dev(),after.ino()));
        assert_eq!(super::super::undo::identity(Path::new(&file)).unwrap(),id);
        let info=fs::read_to_string(trash.join("info/original % name.zip.trashinfo")).unwrap();
        let encoded=info.lines().find_map(|l|l.strip_prefix("Path=")).unwrap();assert_eq!(decode(encoded).unwrap(),a);
        // Collision never overwrites the first file or its original metadata.
        fs::write(&a,b"second").unwrap();let current=super::super::undo::identity(&a).unwrap();
        assert!(move_in(&a,&expected,candidates.clone()).is_err());assert_eq!(fs::read(&a).unwrap(),b"second");
        let (second,_,_)=move_in(&a,&current,candidates).unwrap();assert_ne!(second,file);
        assert_eq!(fs::read(second).unwrap(),b"second");assert_eq!(fs::read(file).unwrap(),b"archive");
    }
}

#[cfg(test)]
mod direct_trash_move_tests {
    use super::*;
    fn fixture()->(TransferStage,PathBuf,PathBuf) {
        let work=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&work).unwrap();
        let fixture=TransferStage::new(&work).unwrap();let trash=fixture.path.join("Trash");
        for p in [&trash,&trash.join("files"),&trash.join("info")]{fs::create_dir(p).unwrap();fs::set_permissions(p,fs::Permissions::from_mode(0o700)).unwrap();}
        let source=fixture.path.join("owned");fs::write(&source,b"reviewed payload").unwrap();
        (fixture,trash,source)
    }
    fn id(path:&Path)->String {browse_identity(&fs::symlink_metadata(path).unwrap())}
    fn no_private_payload(root:&Path){
        assert!(fs::read_dir(root).unwrap().all(|r|!r.unwrap().file_name().to_string_lossy().starts_with(".myfm-checked-trash-")));
        assert_eq!(fs::read_dir(root.join("Trash")).unwrap().count(),2);
    }
    #[test]
    fn interrupted_move_before_or_after_single_normal_rename(){
        if let Some(path)=std::env::var_os("MYFM_TEST_EXACT_TRASH_MOVE_CRASH_FIXTURE"){
            let root=PathBuf::from(path);
            assert!(root.is_absolute()&&root.file_name().unwrap().to_string_lossy().starts_with(".myfm-trash-transfer-"));
            let m=fs::symlink_metadata(&root).unwrap();assert!(m.is_dir()&&m.uid()==unsafe{libc::geteuid()}&&m.mode()&0o077==0);
            let mode=fs::read_to_string(root.join("crash-marker")).unwrap();assert!(matches!(mode.as_str(),"before"|"after"));
            let trash=root.join("Trash");let source=root.join("owned");
            assert_eq!(fs::read(&source).unwrap(),b"reviewed payload");let expected=id(&source);
            let _=move_in_boundaries(&source,&expected,vec![(trash,None)],
                ||if mode=="before"{std::process::exit(73)},||if mode=="after"{std::process::exit(74)});
            panic!("actual normal Trash move crash boundary did not execute");
        }
        for(mode,code)in [("before",73),("after",74)]{
            let(fixture,trash,source)=fixture();let original=fs::symlink_metadata(&source).unwrap();
            fs::write(fixture.path.join("crash-marker"),mode).unwrap();
            let status=std::process::Command::new(std::env::current_exe().unwrap())
                .args(["--exact","trash::direct_trash_move_tests::interrupted_move_before_or_after_single_normal_rename","--nocapture"])
                .env("MYFM_TEST_EXACT_TRASH_MOVE_CRASH_FIXTURE",&fixture.path).status().unwrap();
            assert_eq!(status.code(),Some(code));no_private_payload(&fixture.path);
            let target=trash.join("files/owned");let info=trash.join("info/owned.trashinfo");
            let text=fs::read_to_string(&info).unwrap();assert_eq!(decode(text.lines().find_map(|l|l.strip_prefix("Path=")).unwrap()).unwrap(),source);
            if mode=="before"{assert_eq!(fs::read(&source).unwrap(),b"reviewed payload");assert!(!target.exists());assert!(items_from(vec![(trash,None)]).is_empty());}
            else{assert!(!source.exists());assert_eq!(fs::read(&target).unwrap(),b"reviewed payload");
                let moved=fs::symlink_metadata(&target).unwrap();assert_eq!((moved.dev(),moved.ino()),(original.dev(),original.ino()));
                let rows=items_from(vec![(trash,None)]);assert_eq!(rows.len(),1);assert_eq!(rows[0]["original"],json!(source));}
        }
    }
    #[test]
    fn existing_normal_info_or_payload_reserves_a_distinct_name(){
        for part in ["info","files"]{
            let(fixture,trash,source)=fixture();
            let old=trash.join(part).join(if part=="info"{"owned.trashinfo"}else{"owned"});
            fs::write(&old,b"unrelated existing entry").unwrap();
            let (moved,_,_)=move_in(&source,&id(&source),vec![(trash.clone(),None)]).unwrap();
            assert_ne!(Path::new(&moved).file_name(),Some(std::ffi::OsStr::new("owned")));
            assert_eq!(fs::read(&old).unwrap(),b"unrelated existing entry");assert_eq!(fs::read(&moved).unwrap(),b"reviewed payload");assert!(!source.exists());no_private_payload(&fixture.path);
        }
    }
    #[test]
    fn before_move_source_replacement_cleans_only_its_exact_info(){
        let(fixture,trash,source)=fixture();let retained=fixture.path.join("retained");let expected=id(&source);
        let e=move_in_boundaries(&source,&expected,vec![(trash.clone(),None)],||{
            fs::rename(&source,&retained).unwrap();fs::write(&source,b"replacement").unwrap();
        },||panic!("must not move source replacement")).unwrap_err();
        assert!(e.contains("changed before move"),"{e}");assert_eq!(fs::read(&source).unwrap(),b"replacement");
        assert_eq!(fs::read(&retained).unwrap(),b"reviewed payload");assert!(!trash.join("info/owned.trashinfo").exists());assert!(!trash.join("files/owned").exists());no_private_payload(&fixture.path);
    }
    #[test]
    fn before_move_metadata_replacement_or_target_conflict_is_not_cleaned(){
        for replace_metadata in [true,false]{
            let(fixture,trash,source)=fixture();let expected=id(&source);
            let info=trash.join("info/owned.trashinfo");let target=trash.join("files/owned");
            let retained=trash.join("info/foreign-old");
            let e=move_in_boundaries(&source,&expected,vec![(trash.clone(),None)],||{
                if replace_metadata{fs::rename(&info,&retained).unwrap();fs::write(&info,b"foreign metadata").unwrap();}
                else{fs::write(&target,b"foreign payload").unwrap();}
            },||panic!("must not move into changed Trash")).unwrap_err();
            assert!(e.contains("metadata left untouched"),"{e}");assert_eq!(fs::read(&source).unwrap(),b"reviewed payload");
            if replace_metadata{assert_eq!(fs::read(&info).unwrap(),b"foreign metadata");assert!(retained.exists());assert!(!target.exists());}
            else{assert_eq!(fs::read(&target).unwrap(),b"foreign payload");assert!(info.is_file());}
            no_private_payload(&fixture.path);
        }
    }
    #[test]
    fn post_move_changed_metadata_restores_only_exact_selected_inode(){
        let(fixture,trash,source)=fixture();let expected=id(&source);let original=fs::symlink_metadata(&source).unwrap();
        let info=trash.join("info/owned.trashinfo");let target=trash.join("files/owned");
        let e=move_in_boundaries(&source,&expected,vec![(trash.clone(),None)],||{},||{
            assert!(!source.exists());assert_eq!(fs::read(&target).unwrap(),b"reviewed payload");
            fs::write(&info,b"changed same-inode metadata").unwrap();
        }).unwrap_err();
        assert!(e.contains("exact source restored"),"{e}");let restored=fs::symlink_metadata(&source).unwrap();
        assert_eq!((restored.dev(),restored.ino()),(original.dev(),original.ino()));assert_eq!(fs::read(&source).unwrap(),b"reviewed payload");
        assert_eq!(fs::read(&info).unwrap(),b"changed same-inode metadata");assert!(!target.exists());no_private_payload(&fixture.path);
    }
    #[test]
    fn post_move_replaced_target_never_moves_or_deletes_foreign_inode(){
        let(fixture,trash,source)=fixture();let expected=id(&source);
        let target=trash.join("files/owned");let retained=trash.join("files/retained-owned");
        let e=move_in_boundaries(&source,&expected,vec![(trash.clone(),None)],||{},||{
            fs::rename(&target,&retained).unwrap();fs::write(&target,b"foreign payload").unwrap();
        }).unwrap_err();
        assert!(e.contains("no recovery mutation performed"),"{e}");assert!(!source.exists());
        assert_eq!(fs::read(&target).unwrap(),b"foreign payload");assert_eq!(fs::read(&retained).unwrap(),b"reviewed payload");
        assert!(trash.join("info/owned.trashinfo").is_file());no_private_payload(&fixture.path);
    }
    #[test]
    fn real_permission_failure_keeps_original_and_no_hidden_payload(){
        assert_ne!(unsafe{libc::geteuid()},0);
        for metadata in [true,false]{
            let(fixture,trash,source)=fixture();let expected=id(&source);
            let denied=if metadata{trash.join("info")}else{fixture.path.clone()};
            fs::set_permissions(&denied,fs::Permissions::from_mode(0o500)).unwrap();
            let result=move_in(&source,&expected,vec![(trash.clone(),None)]);
            fs::set_permissions(&denied,fs::Permissions::from_mode(0o700)).unwrap();
            assert!(result.is_err());assert_eq!(fs::read(&source).unwrap(),b"reviewed payload");
            assert!(!trash.join("files/owned").exists());assert!(!trash.join("info/owned.trashinfo").exists());no_private_payload(&fixture.path);
        }
    }
}

#[cfg(test)]
mod checked_trash_delete_tests {
    use super::*;
    #[test]
    fn trash_undo_late_conflict_retains_exact_normal_pair(){
        let work=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&work).unwrap();
        let fixture=TransferStage::new(&work).unwrap();let trash=fixture.path.join("Trash");
        let files=trash.join("files");let infos=trash.join("info");
        fs::create_dir(&trash).unwrap();fs::create_dir(&files).unwrap();fs::create_dir(&infos).unwrap();
        let stored=files.join("owned");let info=infos.join("owned.trashinfo");
        let target=fixture.path.join("original");
        fs::write(&stored,b"reviewed payload").unwrap();fs::write(&info,b"reviewed origin").unwrap();
        let entry=json!({"file":stored,"info":info,"identity":browse_identity(&fs::symlink_metadata(&stored).unwrap()),"info_identity":browse_identity(&fs::symlink_metadata(&info).unwrap())});
        let error=checked_trash_entry_at_boundary(&entry,Some((&target,&target)),||{
            assert!(stored.exists());fs::write(&target,b"independent file").unwrap();
        }).unwrap_err();
        assert_eq!(fs::read(&target).unwrap(),b"independent file");
        assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
        assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
        assert!(error.contains("Trash item retained"),"{error}");
    }
    #[test]
    fn trash_metadata_replacement_before_mutation_preserves_payload(){
        let work=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&work).unwrap();
        let fixture=TransferStage::new(&work).unwrap();let trash=fixture.path.join("Trash");
        let files=trash.join("files");let infos=trash.join("info");fs::create_dir(&trash).unwrap();fs::create_dir(&files).unwrap();fs::create_dir(&infos).unwrap();
        let stored=files.join("owned");let info=infos.join("owned.trashinfo");let old_info=infos.join("original-held");
        fs::write(&stored,b"reviewed payload").unwrap();fs::write(&info,b"reviewed origin").unwrap();
        let entry=json!({"file":stored,"info":info,"identity":browse_identity(&fs::symlink_metadata(&stored).unwrap()),"info_identity":browse_identity(&fs::symlink_metadata(&info).unwrap())});
        let error=checked_delete_entry_at_boundary(&entry,||{
            assert!(stored.exists());
            fs::rename(&info,&old_info).unwrap();fs::write(&info,b"replacement origin").unwrap();
        }).unwrap_err();
        assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");
        assert_eq!(fs::read(&info).unwrap(),b"replacement origin");assert_eq!(fs::read(&old_info).unwrap(),b"reviewed origin");
        assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
        assert!(error.contains("no deletion"),"{error}");
    }
}

#[cfg(test)]
mod checked_trash_restore_tests {
    use super::*;
    fn fixture()->(TransferStage,PathBuf,PathBuf,PathBuf){
        let work=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&work).unwrap();let fixture=TransferStage::new(&work).unwrap();
        let trash=fixture.path.join("Trash");let files=trash.join("files");let infos=trash.join("info");
        for p in [&trash,&files,&infos]{fs::create_dir(p).unwrap();}
        let stored=files.join("owned");let info=infos.join("owned.trashinfo");fs::write(&stored,b"reviewed payload").unwrap();fs::write(&info,b"reviewed origin").unwrap();
        (fixture,trash,stored,info)
    }
    fn receipt(stored:&Path,info:&Path,original:&Path)->Value{json!({"file":stored,"info":info,"identity":browse_identity(&stored.symlink_metadata().unwrap()),"info_identity":browse_identity(&info.symlink_metadata().unwrap()),"original":original})}
    fn recovery(trash:&Path)->Vec<PathBuf>{fs::read_dir(trash).unwrap().map(|e|e.unwrap().path()).filter(|p|p.file_name().unwrap().to_string_lossy().starts_with(".myfm-delete-")).collect()}
    #[test]
    fn post_delete_name_reuse_preserves_new_payload_and_normal_metadata(){
        let(fixture,trash,stored,info)=fixture();let entry=receipt(&stored,&info,&fixture.path.join("original"));
        let error=checked_trash_entry_boundaries(&entry,None,||{},||{
            assert!(!stored.exists());fs::write(&stored,b"new independent payload").unwrap();
        },||Ok(()),None).unwrap_err();
        assert_eq!(fs::read(&stored).unwrap(),b"new independent payload");
        assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
        assert!(error.contains("metadata retained in normal Trash"));
        assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
    }
    #[test]
    fn post_restore_metadata_replacement_preserves_new_metadata_and_exact_restored_payload(){
        let(fixture,trash,stored,info)=fixture();let original=fixture.path.join("target");let entry=receipt(&stored,&info,&original);
        let saved_info=trash.join("info/old-review");
        let error=checked_trash_entry_boundaries(&entry,Some((&original,&original)),||{},||{
            assert!(!stored.exists());assert_eq!(fs::read(&original).unwrap(),b"reviewed payload");
            fs::rename(&info,&saved_info).unwrap();fs::write(&info,b"unrelated replacement metadata").unwrap();
        },||Ok(()),None).unwrap_err();
        assert_eq!(fs::read(&original).unwrap(),b"reviewed payload");
        assert_eq!(fs::read(&info).unwrap(),b"unrelated replacement metadata");
        assert_eq!(fs::read(&saved_info).unwrap(),b"reviewed origin");
        assert!(error.contains("Trash item restored"));assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
    }
    #[test]
    fn interrupted_delete_after_real_payload_removal_leaves_only_normal_info(){
        if let Some(path)=std::env::var_os("MYFM_TEST_EXACT_TRASH_CRASH_FIXTURE"){
            let root=PathBuf::from(path);
            assert!(root.is_absolute()&&root.file_name().unwrap().to_string_lossy().starts_with(".myfm-trash-transfer-"));
            assert_eq!(fs::read(root.join("crash-marker")).unwrap(),b"MyFM owned synthetic crash");
            let trash=root.join("Trash");let stored=trash.join("files/owned");let info=trash.join("info/owned.trashinfo");
            assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
            let entry=receipt(&stored,&info,&root.join("target"));
            let _=checked_trash_entry_boundaries(&entry,None,||{},||std::process::exit(73),||Ok(()),None);
            panic!("real checked payload boundary did not execute");
        }
        let(fixture,trash,stored,info)=fixture();
        fs::write(fixture.path.join("crash-marker"),b"MyFM owned synthetic crash").unwrap();
        let status=std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact","trash::checked_trash_restore_tests::interrupted_delete_after_real_payload_removal_leaves_only_normal_info","--nocapture"])
            .env("MYFM_TEST_EXACT_TRASH_CRASH_FIXTURE",&fixture.path).status().unwrap();
        assert_eq!(status.code(),Some(73));
        assert!(!stored.exists());assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
        assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
    }
    #[test]
    fn incomplete_recursive_delete_preserves_normal_payload_and_metadata(){
        // Ordinary makepkg runs unprivileged. Root has no equivalent POSIX
        // permission failure; this fixture requires that actual admission.
        assert_ne!(unsafe{libc::geteuid()},0,"ordinary unprivileged permission-failure witness required");
        let(fixture,trash,stored,info)=fixture();fs::remove_file(&stored).unwrap();
        fs::create_dir(&stored).unwrap();let locked=stored.join("locked");fs::create_dir(&locked).unwrap();
        fs::write(locked.join("retained"),b"reviewed descendant").unwrap();
        fs::set_permissions(&locked,fs::Permissions::from_mode(0o500)).unwrap();
        let entry=receipt(&stored,&info,&fixture.path.join("target"));let result=checked_delete_entry(&entry);
        fs::set_permissions(&locked,fs::Permissions::from_mode(0o700)).unwrap();
        assert!(result.unwrap_err().contains("Trash deletion incomplete"));
        assert_eq!(fs::read(locked.join("retained")).unwrap(),b"reviewed descendant");
        assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
        assert_eq!(fs::read_dir(&trash).unwrap().count(),2);
    }
    #[test]
    fn stale_source_after_parent_preparation_cleans_only_its_empty_chain(){
        let(fixture,trash,stored,info)=fixture();let original=fixture.path.join("missing/deep/target");let entry=receipt(&stored,&info,&original);
        let destination=prepare_restore_destination(&original).unwrap();assert!(original.parent().unwrap().is_dir());
        fs::rename(&stored,fixture.path.join("held-old")).unwrap();fs::write(&stored,b"fresh occupant").unwrap();
        let target=held_path(&destination.parent).join("target");assert!(checked_trash_entry_at_boundary(&entry,Some((&target,&original)),||{}).is_err());
        drop(destination);assert!(!fixture.path.join("missing").exists());assert!(recovery(&trash).is_empty());assert_eq!(fs::read(&stored).unwrap(),b"fresh occupant");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");
    }
    #[test]
    fn swapped_parent_before_restore_retains_normal_pair(){
        let(fixture,trash,stored,info)=fixture();let original=fixture.path.join("missing/deep/target");let entry=receipt(&stored,&info,&original);
        let destination=prepare_restore_destination(&original).unwrap();let target=held_path(&destination.parent).join("target");
        let moved=fixture.path.join("independent-old-parent");let replacement=fixture.path.join("missing");
        let err=checked_trash_entry_at_boundary(&entry,Some((&target,&original)),||{
            fs::rename(&replacement,&moved).unwrap();fs::create_dir(&replacement).unwrap();fs::create_dir(replacement.join("deep")).unwrap();fs::write(replacement.join("sentinel"),b"outside unchanged").unwrap();
        }).unwrap_err();
        drop(destination);assert!(!original.exists());assert!(!moved.join("deep/target").exists());assert_eq!(fs::read(replacement.join("sentinel")).unwrap(),b"outside unchanged");assert!(replacement.join("deep").is_dir());
        assert!(recovery(&trash).is_empty());assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");assert!(err.contains("Original directory changed"));
    }
    #[test]
    fn virtual_move_guard_retains_exact_pair_when_destination_renamed_before_restore(){
        let(fixture,trash,stored,info)=fixture();let dest=fixture.path.join("chosen");fs::create_dir(&dest).unwrap();
        let stamp=dest.symlink_metadata().unwrap();
        let record=json!({"kind":"trash","op":"move","destination":{"path":dest,"dev":stamp.dev().to_string(),"ino":stamp.ino().to_string(),"mode":stamp.mode().to_string(),"mount":mount_id(&fs::File::open(&dest).unwrap()).unwrap().to_string()},"sources":[{"stored":stored,"root":"r","relative":"","leaf":"l","name":"owned","info":"i"}]});
        let line=format!("{record}\n");let drop=crate::drop_ingress::VirtualDrop::read(std::io::Cursor::new(line)).unwrap();let pinned=drop.pin_destination().unwrap();
        let visible=dest.join("owned");let target=held_path(&pinned.handle).join("owned");let entry=receipt(&stored,&info,&visible);
        let retired=fixture.path.join("retired");let err=checked_trash_entry_guarded(&entry,Some((&target,&visible)),||{
            fs::rename(&dest,&retired).unwrap();fs::create_dir(&dest).unwrap();fs::write(dest.join("sentinel"),b"unrelated replacement").unwrap();
        },||pinned.check()).unwrap_err();
        assert!(!visible.exists()&&!retired.join("owned").exists());assert_eq!(fs::read(dest.join("sentinel")).unwrap(),b"unrelated replacement");
        assert!(recovery(&trash).is_empty());assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");assert!(err.contains("Drop destination changed"),"{err}");
    }
    #[test]
    fn virtual_move_late_conflict_retains_second_pair_without_reverting_first(){
        let(fixture,trash,first,first_info)=fixture();let dest=fixture.path.join("chosen");fs::create_dir(&dest).unwrap();
        let second=trash.join("files/second");let second_info=trash.join("info/second.trashinfo");fs::write(&second,b"second payload").unwrap();fs::write(&second_info,b"second origin").unwrap();
        let stamp=dest.symlink_metadata().unwrap();let record=json!({"kind":"trash","op":"move","destination":{"path":dest,"dev":stamp.dev().to_string(),"ino":stamp.ino().to_string(),"mode":stamp.mode().to_string(),"mount":mount_id(&fs::File::open(&dest).unwrap()).unwrap().to_string()},"sources":[{"stored":first,"root":"r","relative":"","leaf":"l","name":"owned","info":"i"}]});
        let line=format!("{record}\n");let drop=crate::drop_ingress::VirtualDrop::read(std::io::Cursor::new(line)).unwrap();let pinned=drop.pin_destination().unwrap();
        let first_visible=dest.join("owned");let first_target=held_path(&pinned.handle).join("owned");let first_entry=receipt(&first,&first_info,&first_visible);
        checked_trash_entry_guarded(&first_entry,Some((&first_target,&first_visible)),||{},||pinned.check()).unwrap();
        assert_eq!(fs::read(first_visible).unwrap(),b"reviewed payload");assert!(!first.exists()&&!first_info.exists());
        let second_visible=dest.join("second");let second_target=held_path(&pinned.handle).join("second");let second_entry=receipt(&second,&second_info,&second_visible);
        let err=checked_trash_entry_guarded(&second_entry,Some((&second_target,&second_visible)),||fs::write(&second_visible,b"independent conflict").unwrap(),||pinned.check()).unwrap_err();
        assert_eq!(fs::read(&second_visible).unwrap(),b"independent conflict");assert_eq!(fs::read(dest.join("owned")).unwrap(),b"reviewed payload");
        assert!(recovery(&trash).is_empty());assert_eq!(fs::read(&second).unwrap(),b"second payload");assert_eq!(fs::read(&second_info).unwrap(),b"second origin");assert!(err.contains("Trash item retained"));
    }
    #[test]
    fn late_conflict_retains_reviewed_pair_and_does_not_remove_nonempty_created_parent(){
        let(fixture,trash,stored,info)=fixture();let original=fixture.path.join("missing/deep/target");let entry=receipt(&stored,&info,&original);
        let destination=prepare_restore_destination(&original).unwrap();let target=held_path(&destination.parent).join("target");
        let err=checked_trash_entry_at_boundary(&entry,Some((&target,&original)),||fs::write(&original,b"independent file").unwrap()).unwrap_err();
        drop(destination);assert_eq!(fs::read(&original).unwrap(),b"independent file");assert!(recovery(&trash).is_empty());assert_eq!(fs::read(&stored).unwrap(),b"reviewed payload");assert_eq!(fs::read(&info).unwrap(),b"reviewed origin");assert!(err.contains("Could not restore"));
    }
}


#[cfg(test)]
mod trash_info_spec_tests {
    use super::*;
    #[test]
    fn first_header_and_keys_relative_base_and_strict_escape(){
        let home=Path::new("/owned/data");
        let volume=Path::new("/owned/mount");
        let record="[Trash Info]\r\nIgnored=1\r\nDeletionDate=2026-12-28T01:02:03\r\nPath=folder/a%20b\r\nPath=/wrong\r\nDeletionDate=wrong\r\n";
        assert_eq!(parse_trash_info(record,home),Some((home.join("folder/a b"),"2026-12-28T01:02:03")));
        assert_eq!(parse_trash_info(record,volume),Some((volume.join("folder/a b"),"2026-12-28T01:02:03")));
        let absolute="[Trash Info]\nPath=/original/a%25b\n";
        assert_eq!(parse_trash_info(absolute,home),Some((PathBuf::from("/original/a%b"),"")));
        for bad in ["Path=foo\n[Trash Info]\n","[Wrong]\nPath=foo",
            "[Trash Info]\nPath=\nPath=/later","[Trash Info]\nPath=%ZZ\nPath=/later",
            "[Trash Info]\nPath=foo%+1","[Trash Info]\nPath=%00","[Trash Info]\nPath=../escape",
            "[Trash Info]\nPath=foo/%2e%2e/bar","[Trash Info]\nPath=/foo/../bar",
            "[Trash Info]\nPath=.","[Trash Info]\nPath=/","[Trash Info]\nPath=%"] {
            assert_eq!(parse_trash_info(bad,home),None,"{bad}");
        }
        assert_eq!(parse_trash_info(record,Path::new("relative")),None);
    }
}
