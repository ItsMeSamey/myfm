//! Checked same-mount descendant Move. Top-level .trashinfo is never moved,
//! removed or rewritten. The existing paired root Move is a separate path.
use super::*;
use std::io::Write;
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;

fn id(f:&fs::File)->Result<String,String>{f.metadata().map(|m|browse_identity(&m)).map_err(|e|e.to_string())}
fn same_handle(a:&fs::File,b:&fs::File)->bool{
    a.metadata().ok().zip(b.metadata().ok()).is_some_and(|(a,b)|(a.dev(),a.ino(),a.mode())==(b.dev(),b.ino(),b.mode()))
        && mount_id(a).ok().zip(mount_id(b).ok()).is_some_and(|(a,b)|a==b)
}
fn directory_receipt(f:&fs::File)->Result<String,String>{
    let m=f.metadata().map_err(|e|e.to_string())?;
    Ok(format!("{}:{}:{}:{}",mount_id(f)?,m.dev(),m.ino(),m.mode()))
}
fn stable_dir(before:&str,after:&str)->bool{
    same_object(before,after)&&before.rsplit(':').next()==after.rsplit(':').next()
}
fn visible(f:&fs::File,path:&Path)->bool{browse_open(libc::AT_FDCWD,path,true,false).is_ok_and(|n|same_handle(f,&n))}
fn absent(p:&Path)->Result<(),String>{
    match fs::symlink_metadata(p){Err(e) if e.kind()==io::ErrorKind::NotFound=>Ok(()),Ok(_)=>Err("Destination exists; no overwrite".into()),Err(e)=>Err(e.to_string())}
}
fn sync_dir(f:&fs::File)->Result<(),String>{
    fs::File::open(held_path(f)).and_then(|f|f.sync_all()).map_err(|e|format!("Cannot synchronize move directory: {e}"))
}
fn exact_path(parent:&fs::File,name:&std::ffi::OsStr,held:&fs::File,expected:&str)->bool{
    crate::delete::open_child(parent,name).is_ok_and(|f|same_handle(&f,held)&&id(&f).ok().as_deref()==Some(expected))
}
fn detached_path(parent:&fs::File,name:&std::ffi::OsStr,held:&fs::File,stamp:(u64,u64,u64,u64,u32,u32,u32,i64,i64))->bool{
    crate::delete::open_child(parent,name).is_ok_and(|f|same_handle(&f,held)&&f.metadata().is_ok_and(|m|detached_stamp(&m)==stamp))
}
// Root and parent exact observations are transaction-local. Only a verified
// successful own rename advances them, never a fresh listing or dev/ino match.
#[derive(Default)]
pub(super) struct State{
    roots:HashMap<String,String>,
    parents:HashMap<(String,String),String>,
}
struct Ancestry{
    stored:String, relative:String, rel_parent:String, name:String,
    trash:fs::File, files:fs::File, infos:fs::File, root:fs::File,parent:fs::File,info:fs::File,
    trash_path:PathBuf, root_leaf:std::ffi::OsString,info_leaf:std::ffi::OsString,
    info_id:String, original:String,
}
impl Ancestry{
    // Admission comes only from current listing/receipt; use exact parent
    // and root paths below pinned, owner-controlled Trash, no symlinks/mounts.
    fn admit(entry:&Value,relative:&str,root_id:&str,info_id:&str)->Result<Self,String>{
        let stored=descriptor(entry,"file")?.to_owned();
        let path=Path::new(&stored);
        let child=checked_relative(relative)?;
        if relative.is_empty(){return Err("Nested move requires a child".into());}
        let name=child.file_name().and_then(|v|v.to_str()).ok_or("Invalid nested name")?.to_owned();
        let rel_parent=child.parent().and_then(|p|p.to_str()).ok_or("Invalid nested parent")?.to_owned();
        let root_leaf=path.file_name().ok_or("Invalid Trash root")?.to_owned();
        let files_path=path.parent().ok_or("Invalid Trash root")?;
        let trash_path=files_path.parent().ok_or("Invalid Trash root")?.to_owned();
        let mut info_leaf=root_leaf.clone();info_leaf.push(".trashinfo");
        if !path.is_absolute()||files_path.file_name()!=Some(std::ffi::OsStr::new("files"))||
            Path::new(descriptor(entry,"info")?)!=trash_path.join("info").join(&info_leaf){
            return Err("Invalid paired Trash paths".into());
        }
        let trash=browse_open(libc::AT_FDCWD,&trash_path,true,false)?;
        let files=crate::delete::open_child(&trash,std::ffi::OsStr::new("files"))?;
        let infos=crate::delete::open_child(&trash,std::ffi::OsStr::new("info"))?;
        let root=browse_open(files.as_raw_fd(),Path::new(&root_leaf),true,true)?;
        let parent=browse_open(root.as_raw_fd(),if rel_parent.is_empty(){Path::new(".")}else{Path::new(&rel_parent)},true,true)?;
        let info=crate::delete::open_child(&infos,&info_leaf)?;
        if !owner_controlled(&trash)||!owner_controlled(&files)||!owner_controlled(&infos)||
           !owner_controlled(&parent)||!info.metadata().is_ok_and(|m|m.is_file())||
           id(&root)?!=root_id||id(&info)?!=info_id||mount_id(&parent)?!=mount_id(&trash)?{
            return Err("Trash source or metadata changed, or parent is not safely owned".into());
        }
        let result=Self{stored,relative:relative.to_owned(),rel_parent,name,trash,files,infos,root,parent,info,
            trash_path,root_leaf,info_leaf,info_id:info_id.to_owned(),original:descriptor(entry,"original")?.to_owned()};
        result.check(root_id,&id(&result.parent)?)?;
        Ok(result)
    }
    fn key(&self)->(String,String){(self.stored.clone(),self.rel_parent.clone())}
    fn check_members(&self)->Result<(),String>{
        let parent=browse_open(self.root.as_raw_fd(),if self.rel_parent.is_empty(){Path::new(".")}else{Path::new(&self.rel_parent)},true,true)?;
        if !visible(&self.trash,&self.trash_path)||
           !crate::delete::open_child(&self.trash,std::ffi::OsStr::new("files")).is_ok_and(|v|same_handle(&v,&self.files))||
           !crate::delete::open_child(&self.trash,std::ffi::OsStr::new("info")).is_ok_and(|v|same_handle(&v,&self.infos))||
           !crate::delete::open_child(&self.files,&self.root_leaf).is_ok_and(|v|same_handle(&v,&self.root))||
           !same_handle(&parent,&self.parent)||!exact_path(&self.infos,&self.info_leaf,&self.info,&self.info_id)||
           !owner_controlled(&self.parent)||!owner_controlled(&self.trash)||!owner_controlled(&self.files)||!owner_controlled(&self.infos){
            return Err("Trash ancestry or metadata changed".into());
        } Ok(())
    }
    fn check(&self,root_id:&str,parent_id:&str)->Result<(),String>{
        self.check_members()?;
        if id(&self.root)?!=root_id||id(&self.parent)?!=parent_id{return Err("Trash root or parent changed".into());}
        Ok(())
    }
    // Direct child rename legitimately changes root receipt; deeper rename
    // must leave root exactly unchanged. Parent remains pinned and named.
    fn after_own_rename(&self,old_root:&str,old_parent:&str)->Result<(String,String),String>{
        self.check_members()?;
        let root=id(&self.root)?;let parent=id(&self.parent)?;
        if (!self.rel_parent.is_empty()&&root!=old_root)||!stable_dir(old_root,&root)||!stable_dir(old_parent,&parent){
            return Err("Trash root or parent changed during child move".into());
        }
        Ok((root,parent))
    }
    fn source(&self)->PathBuf{held_path(&self.parent).join(&self.name)}
    fn update(&self,old_root:&str,old_parent:&str,root:&str,parent:&str)->Value{
        json!({"stored":self.stored,"relativeParent":self.rel_parent,"oldRoot":old_root,"root":root,"oldParent":old_parent,"parent":parent})
    }
}

// A receipt is written and synchronized before any source detach. The
// default after detach is preserve; Drop removes only our empty pre-detach
// stage or exact empty successful stage, never a partially retained payload.
struct Recovery<'a>{owner:&'a fs::File,dir:fs::File,name:std::ffi::OsString,path:PathBuf,preserve:bool,record:Option<fs::File>}
impl<'a> Recovery<'a>{
    fn new(a:&'a Ancestry,receipt:&Value)->Result<Self,String>{
        let mut b=std::ffi::CString::new(held_path(&a.trash).join(".myfm-nested-move-XXXXXX").as_os_str().as_bytes()).map_err(|e|e.to_string())?.into_bytes_with_nul();
        if unsafe{libc::mkdtemp(b.as_mut_ptr().cast())}.is_null(){return Err(io::Error::last_os_error().to_string());}
        b.pop();let name=PathBuf::from(std::ffi::OsString::from_vec(b)).file_name().ok_or("Invalid recovery name")?.to_owned();
        let path=a.trash_path.join(&name);let dir=crate::delete::open_child(&a.trash,&name)?;
        if !private_dir(&dir){return Err(format!("Recovery directory changed: {}",path.display()));}
        let mut out=Self{owner:&a.trash,dir,name,path,preserve:false,record:None};
        let mut f=fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(held_path(&out.dir).join("receipt.json")).map_err(|e|e.to_string())?;
        out.record=Some(f.try_clone().map_err(|e|e.to_string())?);
        serde_json::to_writer(&mut f,receipt).map_err(|e|e.to_string())?;
        f.write_all(b"\n").and_then(|_|f.sync_all()).map_err(|e|e.to_string())?;
        sync_dir(&out.dir)?;sync_dir(out.owner)?;
        Ok(out)
    }
    fn payload(&self)->PathBuf{held_path(&self.dir).join("payload")}
    fn error(&self,e:impl std::fmt::Display)->String{format!("{e}; inspect retained recovery receipt/data at {}",self.path.display())}
    fn finish(&mut self)->Result<(),String>{
        absent(&self.payload())?;
        self.preserve=false;Ok(())
    }
}
impl Drop for Recovery<'_>{
    fn drop(&mut self){
        if self.preserve||!absent(&self.payload()).is_ok(){return;}
        if !crate::delete::open_child(self.owner,&self.name).is_ok_and(|f|same_handle(&f,&self.dir)){return;}
        if let Some(f)=&self.record{
            if !crate::delete::open_child(&self.dir,std::ffi::OsStr::new("receipt.json")).is_ok_and(|v|same_handle(&v,f)){return;}
            if fs::remove_file(held_path(&self.dir).join("receipt.json")).is_err(){return;}
        }
        if let Ok(name)=std::ffi::CString::new(self.name.as_bytes()){
            unsafe{libc::unlinkat(self.owner.as_raw_fd(),name.as_ptr(),libc::AT_REMOVEDIR);}
        }
    }
}

pub(super) struct Source{a:Ancestry, leaf:fs::File,leaf_id:String}
impl Source{
    pub(super) fn admit(listed:&HashMap<String,Value>,row:&Value,dest:&crate::drop_ingress::VirtualDestination,state:&mut State)->Result<Self,String>{
        dest.check()?;
        let stored=descriptor(row,"stored")?;let root=descriptor(row,"root")?;let relative=descriptor(row,"relative")?;
        let info=descriptor(row,"info")?;
        let entry=listed.get(stored).filter(|v|v["identity"].as_str()==Some(root)&&v["info_identity"].as_str()==Some(info)).ok_or("Trash source changed")?;
        let a=Ancestry::admit(entry,relative,root,info)?;
        let leaf=crate::delete::open_child(&a.parent,std::ffi::OsStr::new(&a.name))?;
        let leaf_id=descriptor(row,"leaf")?.to_owned();
        let m=leaf.metadata().map_err(|e|e.to_string())?;
        if id(&leaf)?!=leaf_id||a.name!=descriptor(row,"name")?||!(m.is_file()||m.is_dir()||m.file_type().is_symlink())||
            mount_id(&a.parent)?!=mount_id(&dest.handle)?{return Err("Nested Trash source changed or cross-mount Move unsupported".into());}
        absent(&held_path(&dest.handle).join(&a.name))?;
        if m.is_dir(){crate::delete::guard_mounts(&a.source())?;}
        let parent_id=id(&a.parent)?;
        if state.roots.get(stored).is_some_and(|v|v!=root)||state.parents.get(&a.key()).is_some_and(|v|v!=&parent_id){return Err("Trash selection changed during admission".into());}
        state.roots.insert(stored.to_owned(),root.to_owned());state.parents.insert(a.key(),parent_id);
        Ok(Self{a,leaf,leaf_id})
    }
    pub(super) fn name(&self)->&str{&self.a.name}
    pub(super) fn execute(&self,dest:&crate::drop_ingress::VirtualDestination,state:&mut State,after_detach:impl FnOnce())->Result<(PathBuf,Value,Value),String>{
        let a=&self.a;let old_root=state.roots.get(&a.stored).ok_or("Missing transaction root")?.clone();
        let old_parent=state.parents.get(&a.key()).ok_or("Missing transaction parent")?.clone();
        a.check(&old_root,&old_parent)?;dest.check()?;
        let source=a.source();let target=held_path(&dest.handle).join(&a.name);let visible_target=dest.path.join(&a.name);
        if !exact_path(&a.parent,std::ffi::OsStr::new(&a.name),&self.leaf,&self.leaf_id){return Err("Trash child changed".into());}
        let m=self.leaf.metadata().map_err(|e|e.to_string())?;
        if m.is_dir(){crate::delete::guard_mounts(&source)?;}
        absent(&target)?;
        let mut stage=Recovery::new(a,&json!({"version":1,"direction":"out","stored":a.stored,"relative":a.relative,"root":old_root,"parent":old_parent,"info":a.info_id,"leaf":self.leaf_id,"target":visible_target,"original":a.original,"targetParent":directory_receipt(&dest.handle)?}))?;
        a.check(&old_root,&old_parent)?;dest.check()?;
        if !exact_path(&a.parent,std::ffi::OsStr::new(&a.name),&self.leaf,&self.leaf_id){return Err("Trash child changed".into());}
        let stamp=detached_stamp(&m);
        rename_noreplace(&source,&stage.payload()).map_err(|e|e.to_string())?;stage.preserve=true;
        if !detached_path(&stage.dir,std::ffi::OsStr::new("payload"),&self.leaf,stamp){return Err(stage.error("Trash child changed during detach"));}
        sync_dir(&a.parent).and_then(|_|sync_dir(&stage.dir)).map_err(|e|stage.error(e))?;
        let (new_root,new_parent)=a.after_own_rename(&old_root,&old_parent).map_err(|e|stage.error(e))?;
        after_detach();
        a.check(&new_root,&new_parent).and_then(|_|dest.check()).map_err(|e|stage.error(e))?;
        if !detached_path(&stage.dir,std::ffi::OsStr::new("payload"),&self.leaf,stamp){return Err(stage.error("Detached child changed"));}
        rename_noreplace(&stage.payload(),&target).map_err(|e|stage.error(e))?;
        a.check(&new_root,&new_parent).and_then(|_|dest.check()).map_err(|e|stage.error(e))?;
        if !detached_path(&dest.handle,std::ffi::OsStr::new(&a.name),&self.leaf,stamp){return Err(stage.error("Published child changed"));}
        sync_dir(&dest.handle).and_then(|_|sync_dir(&stage.dir)).map_err(|e|stage.error(e))?;
        a.check(&new_root,&new_parent).and_then(|_|dest.check()).map_err(|e|stage.error(e))?;
        if !detached_path(&dest.handle,std::ffi::OsStr::new(&a.name),&self.leaf,stamp){return Err(stage.error("Published child changed"));}
        let published=id(&self.leaf).map_err(|e|stage.error(e))?;
        let from_parent=directory_receipt(&dest.handle).map_err(|e|stage.error(e))?;
        stage.finish().map_err(|e|stage.error(e))?;
        state.roots.insert(a.stored.clone(),new_root.clone());state.parents.insert(a.key(),new_parent.clone());
        // Direct children share the root directory; update the one exact
        // prior direct-parent state if a successful operation changed it.
        if a.rel_parent.is_empty(){state.parents.insert((a.stored.clone(),String::new()),new_root.clone());}
        let undo=json!({"version":1,"from":visible_target,"identity":published,"fromParent":from_parent,"stored":a.stored,"relative":a.relative,"root":new_root,"parent":new_parent,"info":a.info_id});
        Ok((target,undo,a.update(&old_root,&old_parent,&new_root,&new_parent)))
    }
}

// Undo is an explicit inverse of a checked nested Move, never a generic
// path move or an invented .trashinfo. Retain the recovery receipt on any
// post-detach uncertainty, and never overwrite a newly occupied child.
pub(super) fn undo(raw:&str)->Result<(),String>{
    if raw.len()>65536{return Err("Oversized nested Trash undo receipt".into());}
    let row:Value=serde_json::from_str(raw).map_err(|_|"Invalid nested Trash undo receipt")?;
    if row["version"].as_u64()!=Some(1)||row.as_object().map(|v|v.len())!=Some(9){return Err("Invalid nested Trash undo receipt".into());}
    let stored=descriptor(&row,"stored")?;let relative=descriptor(&row,"relative")?;
    let root=descriptor(&row,"root")?;let parent=descriptor(&row,"parent")?;let info=descriptor(&row,"info")?;
    let entry=browse_entry(stored,root)?;
    let a=Ancestry::admit(&entry,relative,root,info)?;
    a.check(root,parent)?;
    let expected=descriptor(&row,"identity")?;let from=Path::new(descriptor(&row,"from")?);
    let source_parent=from.parent().ok_or("Invalid undo source")?;
    let leaf_name=from.file_name().ok_or("Invalid undo source")?;
    if !from.is_absolute()||leaf_name!=std::ffi::OsStr::new(&a.name)||
       roots().iter().any(|(r,_)|r.canonicalize().is_ok_and(|r|from.starts_with(r))){return Err("Invalid nested Trash undo source".into());}
    let source_dir=browse_open(libc::AT_FDCWD,source_parent,true,false)?;
    let leaf=crate::delete::open_child(&source_dir,leaf_name)?;
    if id(&leaf)?!=expected||directory_receipt(&source_dir)?!=descriptor(&row,"fromParent")?||mount_id(&source_dir)?!=mount_id(&a.parent)?{return Err("Moved file changed; undo refused".into());}
    let m=leaf.metadata().map_err(|e|e.to_string())?;
    if !(m.is_file()||m.is_dir()||m.file_type().is_symlink()){return Err("Unsupported undo object".into());}
    let source=held_path(&source_dir).join(leaf_name);let target=a.source();
    if m.is_dir(){crate::delete::guard_mounts(&source)?;}
    absent(&target)?;
    let mut stage=Recovery::new(&a,&json!({"version":1,"direction":"undo","original":a.original,"undo":row}))?;
    a.check(root,parent)?;
    if !visible(&source_dir,source_parent)||!exact_path(&source_dir,leaf_name,&leaf,expected){return Err("Moved file changed; undo refused".into());}
    let stamp=detached_stamp(&m);
    rename_noreplace(&source,&stage.payload()).map_err(|e|e.to_string())?;stage.preserve=true;
    if !detached_path(&stage.dir,std::ffi::OsStr::new("payload"),&leaf,stamp){return Err(stage.error("Undo source changed during detach"));}
    sync_dir(&source_dir).and_then(|_|sync_dir(&stage.dir)).map_err(|e|stage.error(e))?;
    a.check(root,parent).map_err(|e|stage.error(e))?;
    if !visible(&source_dir,source_parent)||!detached_path(&stage.dir,std::ffi::OsStr::new("payload"),&leaf,stamp){return Err(stage.error("Undo source changed"));}
    rename_noreplace(&stage.payload(),&target).map_err(|e|stage.error(e))?;
    let (new_root,new_parent)=a.after_own_rename(root,parent).map_err(|e|stage.error(e))?;
    if !visible(&source_dir,source_parent)||!detached_path(&a.parent,std::ffi::OsStr::new(&a.name),&leaf,stamp){return Err(stage.error("Restored child changed"));}
    sync_dir(&a.parent).and_then(|_|sync_dir(&stage.dir)).map_err(|e|stage.error(e))?;
    a.check(&new_root,&new_parent).map_err(|e|stage.error(e))?;
    if !visible(&source_dir,source_parent)||!detached_path(&a.parent,std::ffi::OsStr::new(&a.name),&leaf,stamp){return Err(stage.error("Restored child changed"));}
    stage.finish().map_err(|e|stage.error(e))?;
    println!("nested-root-update {}",a.update(root,parent,&new_root,&new_parent));Ok(())
}

#[cfg(test)]
mod tests{
    use super::*;
    struct Fixture(PathBuf);
    impl Fixture{
        fn new()->Self{
            let base=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&base).unwrap();
            let now=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let p=base.join(format!("nested-checked-move-{}-{now}",std::process::id()));
            fs::create_dir(&p).unwrap();Self(p.canonicalize().unwrap())
        }
    }
    impl Drop for Fixture{fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}
    fn fixture()->(Fixture,HashMap<String,Value>,Value,crate::drop_ingress::VirtualDestination){
        let f=Fixture::new();let trash=f.0.join("Trash");let root=trash.join("files/folder");
        fs::create_dir_all(root.join("sub")).unwrap();fs::create_dir_all(trash.join("info")).unwrap();
        let source=root.join("sub/leaf");let info=trash.join("info/folder.trashinfo");
        fs::write(&source,b"reviewed child").unwrap();fs::write(&info,b"reviewed origin").unwrap();
        let root_id=browse_identity(&root.symlink_metadata().unwrap());let info_id=browse_identity(&info.symlink_metadata().unwrap());
        let leaf_id=browse_identity(&source.symlink_metadata().unwrap());
        let entry=json!({"file":root,"info":info,"identity":root_id,"info_identity":info_id,"dir":true,"name":"folder","original":f.0.join("original/folder")});
        let mut listed=HashMap::new();listed.insert(root.to_str().unwrap().to_owned(),entry);
        let row=json!({"stored":root,"root":root_id,"relative":"sub/leaf","leaf":leaf_id,"name":"leaf","info":info_id});
        let dest=f.0.join("dest");fs::create_dir(&dest).unwrap();let m=dest.symlink_metadata().unwrap();
        let record=json!({"kind":"trash","op":"move","destination":{"path":dest,"dev":m.dev().to_string(),"ino":m.ino().to_string(),"mode":m.mode().to_string(),"mount":mount_id(&fs::File::open(&dest).unwrap()).unwrap().to_string()},"sources":[row]});
        let drop=crate::drop_ingress::VirtualDrop::read(std::io::Cursor::new(format!("{record}\n"))).unwrap();
        let pinned=drop.pin_destination().unwrap();(f,listed,row,pinned)
    }
    fn recovery(f:&Fixture)->PathBuf{
        let dirs=fs::read_dir(f.0.join("Trash")).unwrap().filter_map(Result::ok)
            .filter(|e|e.file_name().to_string_lossy().starts_with(".myfm-nested-move-")).collect::<Vec<_>>();
        assert_eq!(dirs.len(),1);let stage=dirs[0].path();
        assert_eq!(fs::read(stage.join("payload")).unwrap(),b"reviewed child");
        let receipt:Value=serde_json::from_slice(&fs::read(stage.join("receipt.json")).unwrap()).unwrap();
        assert_eq!(receipt["relative"],"sub/leaf");stage
    }
    #[test]
    fn destination_late_conflict_keeps_exact_leaf_recovery_and_info(){
        let(f,listed,row,dest)=fixture();let mut state=State::default();let src=Source::admit(&listed,&row,&dest,&mut state).unwrap();
        let err=src.execute(&dest,&mut state,||fs::write(dest.path.join("leaf"),b"independent").unwrap()).unwrap_err();
        assert!(err.contains("retained recovery"));assert_eq!(fs::read(dest.path.join("leaf")).unwrap(),b"independent");
        recovery(&f);assert_eq!(fs::read(f.0.join("Trash/info/folder.trashinfo")).unwrap(),b"reviewed origin");
    }
    #[test]
    fn replaced_source_parent_after_detach_never_reassociates_leaf(){
        let(f,listed,row,dest)=fixture();let mut state=State::default();let src=Source::admit(&listed,&row,&dest,&mut state).unwrap();
        let parent=f.0.join("Trash/files/folder/sub");
        let err=src.execute(&dest,&mut state,||{
            fs::rename(&parent,parent.with_file_name("retired")).unwrap();fs::create_dir(&parent).unwrap();
            fs::write(parent.join("sentinel"),b"independent").unwrap();
        }).unwrap_err();
        assert!(err.contains("retained recovery"));assert!(!dest.path.join("leaf").exists());
        assert_eq!(fs::read(parent.join("sentinel")).unwrap(),b"independent");recovery(&f);
    }
    #[test]
    fn replaced_destination_after_detach_retains_source_stage_not_hidden_output(){
        let(f,listed,row,dest)=fixture();let mut state=State::default();let src=Source::admit(&listed,&row,&dest,&mut state).unwrap();
        let retired=f.0.join("retired-dest");
        let err=src.execute(&dest,&mut state,||{fs::rename(&dest.path,&retired).unwrap();fs::create_dir(&dest.path).unwrap();}).unwrap_err();
        assert!(err.contains("retained recovery"));assert!(!dest.path.join("leaf").exists());assert!(!retired.join("leaf").exists());recovery(&f);
    }
    #[test]
    fn changed_top_level_metadata_after_detach_preserves_unrelated_pair(){
        let(f,listed,row,dest)=fixture();let mut state=State::default();let src=Source::admit(&listed,&row,&dest,&mut state).unwrap();
        let info=f.0.join("Trash/info/folder.trashinfo");
        let err=src.execute(&dest,&mut state,||{fs::rename(&info,info.with_extension("old")).unwrap();fs::write(&info,b"independent metadata").unwrap();}).unwrap_err();
        assert!(err.contains("retained recovery"));assert!(!dest.path.join("leaf").exists());
        assert_eq!(fs::read(info).unwrap(),b"independent metadata");recovery(&f);
    }
}
