//! Checked top-level cross-mount Trash Move and its exact inverse.
//! Private candidate: release requires actual paired worker qualification.
//! No transactional overwrite; after any uncertain phase keep recoverable
//! source/paired metadata and any already published data.
use super::*;
use super::cross_mount_verify::{Manifest,metadata_snapshot,read_fd_attrs,apply_new_fd_attrs};
use std::{ffi::{OsStr,OsString},fs::{File,OpenOptions},io::{BufRead,Read,Write},os::{fd::AsRawFd,unix::fs::OpenOptionsExt},process::{Command,Stdio}};
const RECEIPT_LIMIT:usize=1024*1024;
const ATTR_LIMIT:usize=256*1024;
type Result<T>=std::result::Result<T,String>;
fn err(e:io::Error)->String{e.to_string()}
pub(super) fn hex(bytes:&[u8])->String{use std::fmt::Write;let mut s=String::with_capacity(bytes.len()*2);for b in bytes{let _=write!(s,"{b:02x}");}s}
pub(super) fn unhex(s:&str,limit:usize)->Result<Vec<u8>>{
    if s.len()%2!=0||s.len()/2>limit{return Err("Invalid bounded hex receipt".into());}
    fn digit(c:u8)->Option<u8>{match c{b'0'..=b'9'=>Some(c-b'0'),b'a'..=b'f'=>Some(c-b'a'+10),_=>None}}
    let mut b=Vec::new();b.try_reserve_exact(s.len()/2).map_err(|_|"Cannot allocate receipt")?;
    for p in s.as_bytes().chunks_exact(2){b.push((digit(p[0]).ok_or("Invalid hex receipt")?<<4)|digit(p[1]).ok_or("Invalid hex receipt")?);}Ok(b)
}
fn id(f:&File)->Result<String>{f.metadata().map(|m|browse_identity(&m)).map_err(err)}
fn stable_dir(f:&File)->Result<String>{
    let m=f.metadata().map_err(err)?;if !m.is_dir(){return Err("Invalid move directory".into());}
    Ok(format!("{}:{}:{}:{}",mount_id(f)?,m.dev(),m.ino(),m.mode()))
}
fn current_dir(f:&File,path:&Path)->Result<()>{
    let named=browse_open(libc::AT_FDCWD,path,true,false)?;
    if stable_dir(f)?!=stable_dir(&named)?{return Err("Move directory changed".into());}Ok(())
}
fn exact(parent:&File,name:&OsStr,hold:&File,expected:&str)->Result<()>{
    let named=crate::delete::open_child(parent,name)?;
    if id(&named)?!=expected||id(hold)?!=expected||mount_id(&named)?!=mount_id(hold)?{return Err("Move object changed".into());}Ok(())
}
fn absent(parent:&File,name:&OsStr)->Result<()>{
    match fs::symlink_metadata(held_path(parent).join(name)){Err(e) if e.kind()==io::ErrorKind::NotFound=>Ok(()),Ok(_)=>Err("Destination already exists; no overwrite".into()),Err(e)=>Err(err(e))}
}
fn sync_dir(f:&File)->Result<()>{File::open(held_path(f)).and_then(|d|d.sync_all()).map_err(err)}
fn remove_exact(parent:&File,name:&OsStr,hold:&File,expected:&str)->Result<()>{
    exact(parent,name,hold,expected)?;
    let n=std::ffi::CString::new(name.as_bytes()).map_err(|_|"Invalid metadata name")?;
    if unsafe{libc::unlinkat(parent.as_raw_fd(),n.as_ptr(),0)}!=0{return Err(err(io::Error::last_os_error()));}Ok(())
}
fn stamp_matches(hold:&File,m:&fs::Metadata)->bool{hold.metadata().is_ok_and(|v|detached_stamp(&v)==detached_stamp(m))}
pub(super) fn copy_item(source:&Path,target:&Path)->Result<()>{
    let mut child=Command::new("cp").args(["-a","--reflink=auto","--one-file-system","--no-target-directory","--"])
        .arg(source).arg(target).stdout(Stdio::null()).stderr(Stdio::piped()).spawn().map_err(err)?;
    let mut output=child.stderr.take().ok_or("Missing copy diagnostics")?;let mut text=Vec::new();let mut buffer=[0u8;4096];
    loop{match output.read(&mut buffer){
        Ok(0)=>break,Ok(n)=>{let keep=n.min(65536usize.saturating_sub(text.len()));text.extend_from_slice(&buffer[..keep]);}
        Err(e) if e.kind()==io::ErrorKind::Interrupted=>continue,
        Err(e)=>{let _=child.kill();let _=child.wait();return Err(err(e));}
    }}
    if !child.wait().map_err(err)?.success(){return Err(format!("Copy failed: {}",String::from_utf8_lossy(&text).trim()));}Ok(())
}

// Authoritative metadata is a small regular file (existing parser limit).
// Preserve exact original bytes and ordinary file metadata/ACL for Undo;
// atime is best-effort nonauthority, never written back to original.
#[derive(Clone)]
struct Info{ text:String,mode:u32,uid:u32,gid:u32,mtime:i64,mtime_ns:i64,atime:i64,atime_ns:i64,attrs:Vec<(Vec<u8>,Vec<u8>)> }
impl Info{
    fn capture(pin:&File)->Result<Self>{
        let m=pin.metadata().map_err(err)?;let identity=browse_identity(&m);
        if !m.is_file()||m.uid()!=unsafe{libc::geteuid()}||m.nlink()!=1||m.mode()&0o7000!=0||m.len()>65536{return Err("Unsupported Trash metadata object".into());}
        let f=OpenOptions::new().read(true).custom_flags(libc::O_NOATIME|libc::O_CLOEXEC|libc::O_NONBLOCK).open(held_path(pin)).map_err(err)?;
        if id(&f)?!=identity{return Err("Trash metadata changed".into());}
        let mut text=String::new();(&f).take(65537).read_to_string(&mut text).map_err(err)?;
        if text.len()>65536{return Err("Trash metadata too large".into());}
        let attrs=read_fd_attrs(&f,ATTR_LIMIT)?;
        if id(&f)?!=identity||id(pin)?!=identity{return Err("Trash metadata changed while reading".into());}
        Ok(Self{text,mode:m.mode(),uid:m.uid(),gid:m.gid(),mtime:m.mtime(),mtime_ns:m.mtime_nsec(),atime:m.atime(),atime_ns:m.atime_nsec(),attrs})
    }
    fn same(&self,o:&Self)->bool{
        self.text==o.text&&self.mode==o.mode&&self.uid==o.uid&&self.gid==o.gid&&self.mtime==o.mtime&&self.mtime_ns==o.mtime_ns&&self.attrs==o.attrs
    }
    fn value(&self)->Value{
        json!({"text":self.text,"mode":self.mode,"uid":self.uid,"gid":self.gid,"mtime":self.mtime,"mtimeNs":self.mtime_ns,"atime":self.atime,"atimeNs":self.atime_ns,
            "attrs":self.attrs.iter().map(|(n,v)|json!([hex(n),hex(v)])).collect::<Vec<_>>()})
    }
    fn parse(v:&Value)->Result<Self>{
        if v.as_object().map(|v|v.len())!=Some(9){return Err("Invalid Trash metadata receipt".into());}
        let text=descriptor(v,"text")?.to_owned();
        let unsigned=|k:&str|v[k].as_u64().and_then(|n|u32::try_from(n).ok()).ok_or("Invalid metadata number");
        let signed=|k:&str|v[k].as_i64().ok_or("Invalid metadata timestamp");
        let mode=unsigned("mode")?;let uid=unsigned("uid")?;let gid=unsigned("gid")?;
        let mtime=signed("mtime")?;let mtime_ns=signed("mtimeNs")?;let atime=signed("atime")?;let atime_ns=signed("atimeNs")?;
        if text.len()>65536||mode&libc::S_IFMT!=libc::S_IFREG||mode&!(libc::S_IFMT|0o7777)!=0||mode&0o7000!=0||uid!=unsafe{libc::geteuid()}||
            !(0..1_000_000_000).contains(&mtime_ns)||!(0..1_000_000_000).contains(&atime_ns){return Err("Unsupported metadata receipt".into());}
        let mut attrs=Vec::new();let mut total=0usize;
        for item in v["attrs"].as_array().ok_or("Invalid metadata attributes")?{
            let p=item.as_array().filter(|v|v.len()==2).ok_or("Invalid metadata attribute")?;
            let n=unhex(p[0].as_str().ok_or("Invalid attribute name")?,ATTR_LIMIT)?;
            let val=unhex(p[1].as_str().ok_or("Invalid attribute value")?,ATTR_LIMIT)?;
            total=total.checked_add(n.len()).and_then(|v|v.checked_add(val.len())).ok_or("Attribute receipt overflow")?;
            if n.is_empty()||n.contains(&0)||total>ATTR_LIMIT||attrs.last().is_some_and(|(old,_)|old>=&n){return Err("Invalid metadata attribute receipt".into());}
            attrs.try_reserve(1).map_err(|_|"Cannot allocate metadata attributes")?;attrs.push((n,val));
        }
        Ok(Self{text,mode,uid,gid,mtime,mtime_ns,atime,atime_ns,attrs})
    }
    fn write_new(&self,parent:&File,name:&OsStr)->Result<File>{
        let mut f=OpenOptions::new().read(true).write(true).create_new(true).mode(0o600).open(held_path(parent).join(name)).map_err(err)?;
        f.write_all(self.text.as_bytes()).map_err(err)?;
        let m=f.metadata().map_err(err)?;
        if m.uid()!=self.uid||m.gid()!=self.gid{
            if unsafe{libc::fchown(f.as_raw_fd(),self.uid,self.gid)}!=0{return Err(err(io::Error::last_os_error()));}
        }
        f.set_permissions(fs::Permissions::from_mode(self.mode&0o7777)).map_err(err)?;
        apply_new_fd_attrs(&f,&self.attrs,ATTR_LIMIT)?;
        let times=[libc::timespec{tv_sec:self.atime,tv_nsec:self.atime_ns},libc::timespec{tv_sec:self.mtime,tv_nsec:self.mtime_ns}];
        if unsafe{libc::futimens(f.as_raw_fd(),times.as_ptr())}!=0{return Err(err(io::Error::last_os_error()));}
        f.sync_all().map_err(err)?;
        if !self.same(&Self::capture(&f)?){return Err("Recreated Trash metadata differs".into());}Ok(f)
    }
}

struct TrashDirs{path:PathBuf,volume:Option<PathBuf>,root:File,files:File,infos:File,stored:String,name:OsString,info_name:OsString}
impl TrashDirs{
    fn open(stored:&str)->Result<Self>{
        let (path,volume)=roots().into_iter().find(|(r,_)|exact_trash_name(r,stored).is_some()).ok_or("Trash root is no longer admitted")?;
        let name=exact_trash_name(&path,stored).ok_or("Invalid stored Trash name")?.to_owned();
        let root=browse_open(libc::AT_FDCWD,&path,true,false)?;
        let files=crate::delete::open_child(&root,OsStr::new("files"))?;
        let infos=crate::delete::open_child(&root,OsStr::new("info"))?;
        let info_name=OsString::from(format!("{name}.trashinfo"));
        let d=Self{path,volume,root,files,infos,stored:stored.to_owned(),name:OsString::from(name),info_name};d.check()?;Ok(d)
    }
    fn check(&self)->Result<()>{
        current_dir(&self.root,&self.path)?;
        if !safe_root(&self.root,self.volume.is_none())||!owner_controlled(&self.files)||!owner_controlled(&self.infos)||
            stable_dir(&crate::delete::open_child(&self.root,OsStr::new("files"))?)?!=stable_dir(&self.files)?||
            stable_dir(&crate::delete::open_child(&self.root,OsStr::new("info"))?)?!=stable_dir(&self.infos)?||
            mount_id(&self.root)?!=mount_id(&self.files)?||mount_id(&self.root)?!=mount_id(&self.infos)?{return Err("Trash directories changed or unsafe".into());}Ok(())
    }
    fn receipt(&self)->Result<Value>{Ok(json!({"root":stable_dir(&self.root)?,"files":stable_dir(&self.files)?,"infos":stable_dir(&self.infos)?}))}
    fn original(&self,info:&Info)->Result<PathBuf>{
        parse_trash_info(&info.text,self.volume.as_deref().or_else(||self.path.parent()).ok_or("Invalid Trash base")?)
            .map(|v|v.0).ok_or_else(||"Invalid original Trash metadata".into())
    }
    fn absent_pair(&self)->Result<()>{self.check()?;absent(&self.files,&self.name)?;absent(&self.infos,&self.info_name)}
}

// Private stage never recursively deletes unknown contents. Failures
// preserve payload/info/receipt under exact acquired directory.
pub(super) struct Stage{owner:File,owner_path:PathBuf,pub(super) dir:File,name:OsString,path:PathBuf,record:File,record_id:String}
impl Stage{
    pub(super) fn new(owner:&File,owner_path:&Path,record:&Value)->Result<Self>{
        current_dir(owner,owner_path)?;
        let raw=serde_json::to_vec(record).map_err(|e|e.to_string())?;
        if raw.len()>RECEIPT_LIMIT{return Err("Cross-mount recovery receipt too large".into());}
        let mut b=std::ffi::CString::new(held_path(owner).join(".myfm-cross-move-XXXXXX").as_os_str().as_bytes()).map_err(|e|e.to_string())?.into_bytes_with_nul();
        if unsafe{libc::mkdtemp(b.as_mut_ptr().cast())}.is_null(){return Err(err(io::Error::last_os_error()));}
        b.pop();let name=PathBuf::from(OsString::from_vec(b)).file_name().ok_or("Invalid recovery name")?.to_owned();
        let path=owner_path.join(&name);let dir=crate::delete::open_child(owner,&name)?;
        if !private_dir(&dir)||mount_id(owner)?!=mount_id(&dir)?{return Err(format!("Cannot verify private recovery at {}",path.display()));}
        let file=held_path(&dir).join("receipt.json");
        let mut f=OpenOptions::new().read(true).write(true).create_new(true).mode(0o600).open(file).map_err(err)?;
        f.write_all(&raw).and_then(|_|f.write_all(b"\n")).and_then(|_|f.sync_all()).map_err(err)?;
        let stage=Self{owner:owner.try_clone().map_err(err)?,owner_path:owner_path.to_owned(),dir,name,path,record_id:id(&f)?,record:f};
        stage.current()?;sync_dir(&stage.dir)?;sync_dir(&stage.owner)?;Ok(stage)
    }
    pub(super) fn current(&self)->Result<()>{
        current_dir(&self.owner,&self.owner_path)?;
        let named=crate::delete::open_child(&self.owner,&self.name)?;
        if !private_dir(&self.dir)||stable_dir(&named)?!=stable_dir(&self.dir)?{return Err("Private recovery directory changed".into());}
        exact(&self.dir,OsStr::new("receipt.json"),&self.record,&self.record_id)
    }
    pub(super) fn at(&self,name:&str)->PathBuf{held_path(&self.dir).join(name)}
    pub(super) fn recovery(&self,e:impl std::fmt::Display)->String{format!("{e}; inspect retained recovery at {}",self.path.display())}
    pub(super) fn finish(&self)->Result<()>{
        self.current()?;
        let names=fs::read_dir(held_path(&self.dir)).map_err(err)?.map(|e|e.map(|v|v.file_name())).collect::<std::result::Result<Vec<_>,_>>().map_err(err)?;
        if names!=[OsString::from("receipt.json")]{return Err(self.recovery("Unknown recovery content retained"));}
        remove_exact(&self.dir,OsStr::new("receipt.json"),&self.record,&self.record_id)?;
        let named=crate::delete::open_child(&self.owner,&self.name)?;
        if stable_dir(&named)?!=stable_dir(&self.dir)?{return Err(self.recovery("Recovery changed during cleanup"));}
        let name=std::ffi::CString::new(self.name.as_bytes()).map_err(|_|"Invalid stage name")?;
        if unsafe{libc::unlinkat(self.owner.as_raw_fd(),name.as_ptr(),libc::AT_REMOVEDIR)}!=0{return Err(self.recovery(io::Error::last_os_error()));}
        sync_dir(&self.owner)
    }
}

pub(super) struct Source{dirs:TrashDirs,object:File,object_id:String,info:File,info_id:String,metadata:Info,original:PathBuf,display:String,before:[u8;32]}
#[derive(Clone,Copy,PartialEq,Eq)]
pub(super) enum Phase{AfterCopy,AfterPublish,AfterObjectDetach,AfterPairDetach,BeforeInfoConsume,UndoAfterCopy,UndoAfterInfoPublish,UndoAfterPairPublish,UndoAfterDetach}
impl Source{
    pub(super) fn admit(listed:&HashMap<String,Value>,row:&Value,dest:&crate::drop_ingress::VirtualDestination)->Result<Self>{
        let stored=descriptor(row,"stored")?;let object_id=descriptor(row,"root")?;let info_id=descriptor(row,"info")?;
        if !descriptor(row,"relative")?.is_empty()||descriptor(row,"leaf")?!=object_id{return Err("Cross-mount Move requires complete top-level Trash items".into());}
        let e=listed.get(stored).filter(|e|e["identity"].as_str()==Some(object_id)&&e["info_identity"].as_str()==Some(info_id)).ok_or("Trash item changed")?;
        let dirs=TrashDirs::open(stored)?;
        let object=crate::delete::open_child(&dirs.files,&dirs.name)?;let info=crate::delete::open_child(&dirs.infos,&dirs.info_name)?;
        exact(&dirs.files,&dirs.name,&object,object_id)?;exact(&dirs.infos,&dirs.info_name,&info,info_id)?;
        let m=object.metadata().map_err(err)?;
        if !(m.is_file()||m.is_dir()||m.file_type().is_symlink())||mount_id(&dirs.files)?==mount_id(&dest.handle)?{return Err("Unsupported cross-mount Move source".into());}
        if m.is_dir(){crate::delete::guard_mounts(&held_path(&dirs.files).join(&dirs.name))?;}
        let metadata=Info::capture(&info)?;let original=dirs.original(&metadata)?;
        let display=descriptor(row,"name")?.to_owned();
        if original.to_str()!=e["original"].as_str()||original.file_name()!=Some(OsStr::new(&display))||display.is_empty()||display=="."||display==".."||display.contains('/')||display.contains('\0'){return Err("Original Trash path changed".into());}
        let before=metadata_snapshot(&dirs.files,&dirs.name)?;
        let source=Self{dirs,object,object_id:object_id.to_owned(),info,info_id:info_id.to_owned(),metadata,original,display,before};
        source.check()?;dest.check()?;absent(&dest.handle,OsStr::new(&source.display))?;
        // Bound complete eventual undo receipt before any copy.
        let trial=source.undo_receipt(dest,"0000000000000000000000000000000000000000000000000000000000000000",&"0".repeat(192))?;
        if serde_json::to_vec(&trial).map_err(|e|e.to_string())?.len()>RECEIPT_LIMIT-8192{return Err("Cross-mount undo receipt too large".into());}
        Ok(source)
    }
    pub(super) fn name(&self)->&str{&self.display}
    fn check(&self)->Result<()>{
        self.dirs.check()?;exact(&self.dirs.files,&self.dirs.name,&self.object,&self.object_id)?;
        exact(&self.dirs.infos,&self.dirs.info_name,&self.info,&self.info_id)
    }
    fn undo_receipt(&self,dest:&crate::drop_ingress::VirtualDestination,tree:&str,identity:&str)->Result<Value>{
        Ok(json!({"version":1,"kind":"cross-trash-root","from":dest.path.join(&self.display),"fromParent":stable_dir(&dest.handle)?,
            "identity":identity,"tree":tree,"stored":self.dirs.stored,"trashDirs":self.dirs.receipt()?,"original":self.original,"metadata":self.metadata.value()}))
    }
    pub(super) fn execute(&self,dest:&crate::drop_ingress::VirtualDestination,mut hook:impl FnMut(Phase))->Result<(PathBuf,Value,Option<String>)>{
        self.check()?;dest.check()?;let name=OsStr::new(&self.display);absent(&dest.handle,name)?;
        if metadata_snapshot(&self.dirs.files,&self.dirs.name)?!=self.before{return Err("Trash source tree changed after admission".into());}
        let target=held_path(&dest.handle).join(name);
        let visible=dest.path.join(name);
        let output_stage=Stage::new(&dest.handle,&dest.path,&json!({"version":1,"direction":"out-copy","stored":self.dirs.stored,"identity":self.object_id,"info":self.info_id,"original":self.original,"target":visible}))?;
        let result:Result<(PathBuf,Value,Option<String>)>=(||{
            self.check()?;dest.check()?;output_stage.current()?;
            copy_item(&held_path(&self.dirs.files).join(&self.dirs.name),&output_stage.at("payload"))?;
            hook(Phase::AfterCopy);self.check()?;dest.check()?;output_stage.current()?;
            let mut tree=Manifest::capture(&self.dirs.files,&self.dirs.name,&output_stage.dir,OsStr::new("payload"))?;
            if tree.source_metadata_receipt()!=self.before{return Err("Trash source tree changed during copy".into());}
            tree.sync_destination_stage(&output_stage.dir,OsStr::new("payload"))?;
            self.check()?;dest.check()?;output_stage.current()?;
            tree.verify_stamps(&self.dirs.files,&self.dirs.name,&output_stage.dir,OsStr::new("payload"))?;
            let published=crate::delete::open_child(&output_stage.dir,OsStr::new("payload"))?;
            let published_before=published.metadata().map_err(err)?;
            rename_noreplace(&output_stage.at("payload"),&target).map_err(err)?;
            let published_id=id(&published)?;
            exact(&dest.handle,name,&published,&published_id)?;
            if !stamp_matches(&published,&published_before){return Err("Published copied inode changed".into());}
            tree.destination_published(&output_stage.dir,OsStr::new("payload"),&dest.handle,name,&mut||{dest.check()?;output_stage.current()})?;
            hook(Phase::AfterPublish);self.check()?;dest.check()?;
            tree.verify_stamps(&self.dirs.files,&self.dirs.name,&dest.handle,name)?;
            exact(&dest.handle,name,&published,&published_id)?;
            let undo=self.undo_receipt(dest,&hex(&tree.destination_receipt()),&published_id)?;
            let recovery=Stage::new(&self.dirs.root,&self.dirs.path,&json!({"version":1,"direction":"out-consume","source":self.object_id,"info":self.info_id,"undo":undo}))?;
            let consumed=(||{
                self.check()?;dest.check()?;recovery.current()?;
                tree.verify_stamps(&self.dirs.files,&self.dirs.name,&dest.handle,name)?;
                let original_info=self.info.metadata().map_err(err)?;
                rename_noreplace(&held_path(&self.dirs.files).join(&self.dirs.name),&recovery.at("payload")).map_err(err)?;
                tree.source_detached(&self.dirs.files,&self.dirs.name,&recovery.dir,OsStr::new("payload"))?;
                hook(Phase::AfterObjectDetach);self.dirs.check()?;dest.check()?;recovery.current()?;
                exact(&self.dirs.infos,&self.dirs.info_name,&self.info,&self.info_id)?;
                rename_noreplace(&held_path(&self.dirs.infos).join(&self.dirs.info_name),&recovery.at("info")).map_err(err)?;
                let moved_info=crate::delete::open_child(&recovery.dir,OsStr::new("info"))?;
                if !stamp_matches(&moved_info,&original_info)||!stamp_matches(&self.info,&original_info)||!self.metadata.same(&Info::capture(&moved_info)?){return Err("Detached Trash metadata changed".into());}
                let moved_info_id=id(&moved_info)?;
                sync_dir(&self.dirs.infos)?;sync_dir(&recovery.dir)?;
                hook(Phase::AfterPairDetach);
                let mut guard=||{self.dirs.absent_pair()?;dest.check()?;recovery.current()?;
                    exact(&recovery.dir,OsStr::new("info"),&moved_info,&moved_info_id)?;
                    exact(&dest.handle,name,&published,&published_id)};
                tree.cleanup_captured(&recovery.dir,OsStr::new("payload"),&dest.handle,name,&mut guard)?;
                hook(Phase::BeforeInfoConsume);
                guard()?;tree.verify_destination_stamps(&dest.handle,name)?;
                if !self.metadata.same(&Info::capture(&moved_info)?){return Err("Detached Trash metadata changed before cleanup".into());}
                remove_exact(&recovery.dir,OsStr::new("info"),&moved_info,&moved_info_id)?;sync_dir(&recovery.dir)?;
                Ok::<_,String>(recovery.finish().err())
            })().map_err(|e|recovery.recovery(e))?;
            let other=output_stage.finish().err();
            let warning=match(consumed,other){(Some(a),Some(b))=>Some(format!("{a}; {b}")),(a,b)=>a.or(b)};
            Ok((target,undo,warning))
        })();
        result.map_err(|e|output_stage.recovery(e))
    }
}

// Reclaim only our exact just-published member after partial pair
// publication. No independent conflicting payload/metadata is removed.
fn reclaim(stage:&Stage,parent:&File,name:&OsStr,hold:&File,identity:&str,stage_name:&str)->Result<()>{
    stage.current()?;exact(parent,name,hold,identity)?;absent(&stage.dir,OsStr::new(stage_name))?;
    let meta=hold.metadata().map_err(err)?;
    rename_noreplace(&held_path(parent).join(name),&stage.at(stage_name)).map_err(err)?;
    let actual=crate::delete::open_child(&stage.dir,OsStr::new(stage_name))?;
    if !stamp_matches(&actual,&meta)||!stamp_matches(hold,&meta){return Err("Reclaimed object changed; recovery retained".into());}
    sync_dir(parent)?;sync_dir(&stage.dir)
}
struct Inverse{
    dirs:TrashDirs,metadata:Info,original:PathBuf,from:PathBuf,parent_path:PathBuf,parent:File,object:File,identity:String,tree:[u8;32],
}
impl Inverse{
    fn admit(row:&Value)->Result<Self>{
        if row.as_object().map(|v|v.len())!=Some(10)||row["version"].as_u64()!=Some(1)||row["kind"].as_str()!=Some("cross-trash-root"){
            return Err("Invalid cross-mount Trash undo receipt".into());
        }
        let dirs=TrashDirs::open(descriptor(row,"stored")?)?;
        if dirs.receipt()?!=row["trashDirs"]{return Err("Original Trash directories changed; undo refused".into());}
        let metadata=Info::parse(&row["metadata"])?;
        let original=dirs.original(&metadata)?;
        if original.to_str()!=row["original"].as_str(){return Err("Original Trash metadata changed".into());}
        let from=PathBuf::from(descriptor(row,"from")?);
        if !from.is_absolute()||from.components().any(|c|matches!(c,std::path::Component::ParentDir))||
           from.file_name()!=original.file_name()||roots().iter().any(|(r,_)|r.canonicalize().is_ok_and(|p|from.starts_with(p))){
            return Err("Invalid cross-mount undo source path".into());
        }
        let parent_path=from.parent().ok_or("Invalid undo parent")?.to_owned();
        if parent_path.canonicalize().ok().as_deref()!=Some(parent_path.as_path()){return Err("Undo source parent changed".into());}
        let parent=browse_open(libc::AT_FDCWD,&parent_path,true,false)?;
        if stable_dir(&parent)?!=descriptor(row,"fromParent")?||mount_id(&parent)?==mount_id(&dirs.files)?{return Err("Undo source parent or mount changed".into());}
        let object=crate::delete::open_child(&parent,from.file_name().ok_or("Invalid undo filename")?)?;
        let identity=descriptor(row,"identity")?.to_owned();
        if id(&object)?!=identity{return Err("Moved object changed; undo refused".into());}
        let tree:[u8;32]=unhex(descriptor(row,"tree")?,32)?.try_into().map_err(|_|"Invalid tree receipt")?;
        let m=object.metadata().map_err(err)?;
        if !(m.is_file()||m.is_dir()||m.file_type().is_symlink()){return Err("Unsupported undo source".into());}
        if m.is_dir(){crate::delete::guard_mounts(&from)?;}
        let inv=Self{dirs,metadata,original,from,parent_path,parent,object,identity,tree};inv.check_outgoing()?;inv.dirs.absent_pair()?;Ok(inv)
    }
    fn name(&self)->&OsStr{self.from.file_name().expect("admitted filename")}
    fn check_outgoing(&self)->Result<()>{
        current_dir(&self.parent,&self.parent_path)?;
        exact(&self.parent,self.name(),&self.object,&self.identity)
    }
    fn execute(&self,row:&Value,mut hook:impl FnMut(Phase))->Result<Value>{
        self.check_outgoing()?;self.dirs.absent_pair()?;
        let before=metadata_snapshot(&self.parent,self.name())?;
        let incoming=Stage::new(&self.dirs.root,&self.dirs.path,&json!({"version":1,"direction":"undo-copy","undo":row}))?;
        let result:Result<Value>=(||{
            self.check_outgoing()?;self.dirs.absent_pair()?;incoming.current()?;
            copy_item(&held_path(&self.parent).join(self.name()),&incoming.at("payload"))?;
            hook(Phase::UndoAfterCopy);self.check_outgoing()?;self.dirs.absent_pair()?;incoming.current()?;
            let mut tree=Manifest::capture(&self.parent,self.name(),&incoming.dir,OsStr::new("payload"))?;
            if tree.source_metadata_receipt()!=before||tree.source_receipt()!=self.tree{return Err("Moved object tree changed since operation; undo refused".into());}
            tree.sync_destination_stage(&incoming.dir,OsStr::new("payload"))?;
            let info=self.metadata.write_new(&incoming.dir,OsStr::new("info"))?;let im=info.metadata().map_err(err)?;
            let restored=crate::delete::open_child(&incoming.dir,OsStr::new("payload"))?;let restored_before=restored.metadata().map_err(err)?;
            sync_dir(&incoming.dir)?;
            self.check_outgoing()?;self.dirs.absent_pair()?;incoming.current()?;
            tree.verify_stamps(&self.parent,self.name(),&incoming.dir,OsStr::new("payload"))?;
            // Publish metadata first (a listing ignores an unmatched info).
            // If payload publication is not possible, reclaim only that
            // exact metadata from our own incomplete pair.
            rename_noreplace(&incoming.at("info"),&held_path(&self.dirs.infos).join(&self.dirs.info_name)).map_err(err)?;
            let info_id=id(&info)?;
            let partial=(||{
                exact(&self.dirs.infos,&self.dirs.info_name,&info,&info_id)?;
                if !stamp_matches(&info,&im)||!self.metadata.same(&Info::capture(&info)?){return Err("Published undo metadata changed".into());}
                sync_dir(&self.dirs.infos)?;sync_dir(&incoming.dir)?;
                hook(Phase::UndoAfterInfoPublish);
                self.check_outgoing()?;self.dirs.check()?;incoming.current()?;
                exact(&self.dirs.infos,&self.dirs.info_name,&info,&info_id)?;
                absent(&self.dirs.files,&self.dirs.name)?;
                tree.verify_stamps(&self.parent,self.name(),&incoming.dir,OsStr::new("payload"))?;
                rename_noreplace(&incoming.at("payload"),&held_path(&self.dirs.files).join(&self.dirs.name)).map_err(err)
            })();
            if let Err(e)=partial{
                let reclaimed=self.dirs.check().and_then(|_|reclaim(&incoming,&self.dirs.infos,&self.dirs.info_name,&info,&info_id,"info"));
                return Err(match reclaimed{Ok(())=>format!("{e}; our incomplete metadata reclaimed"),Err(r)=>format!("{e}; metadata reclamation uncertain: {r}")});
            }
            let restored_id=id(&restored)?;
            // Use the held staged payload, not whatever a later lookup of
            // the live Trash name returns. If replaced, reclaim only our
            // own exact metadata before returning uncertainty.
            if !stamp_matches(&restored,&restored_before)||exact(&self.dirs.files,&self.dirs.name,&restored,&restored_id).is_err(){
                let _=self.dirs.check().and_then(|_|reclaim(&incoming,&self.dirs.infos,&self.dirs.info_name,&info,&info_id,"info"));
                return Err("Published undo payload changed; outgoing data retained".into());
            }
            let pair_guard=||{
                self.dirs.check()?;incoming.current()?;
                exact(&self.dirs.infos,&self.dirs.info_name,&info,&info_id)?;
                exact(&self.dirs.files,&self.dirs.name,&restored,&restored_id)
            };
            let publication=tree.destination_published(&incoming.dir,OsStr::new("payload"),&self.dirs.files,&self.dirs.name,&mut||{pair_guard()?;self.check_outgoing()});
            if let Err(e)=publication{
                // If exact pair remains present, keep the verified copy
                // and outgoing data. If one member changed, try only
                // exact-own reclamation; never re-associate an independent
                // counterpart or discard our payload.
                if pair_guard().is_err()&&self.dirs.check().is_ok(){
                    let _=reclaim(&incoming,&self.dirs.infos,&self.dirs.info_name,&info,&info_id,"info");
                    let _=reclaim(&incoming,&self.dirs.files,&self.dirs.name,&restored,&restored_id,"payload");
                }
                return Err(format!("Undo pair publication uncertain: {e}"));
            }
            hook(Phase::UndoAfterPairPublish);
            if let Err(e)=pair_guard(){
                if self.dirs.check().is_ok(){
                    let _=reclaim(&incoming,&self.dirs.infos,&self.dirs.info_name,&info,&info_id,"info");
                    let _=reclaim(&incoming,&self.dirs.files,&self.dirs.name,&restored,&restored_id,"payload");
                }return Err(e);
            }
            self.check_outgoing()?;tree.verify_stamps(&self.parent,self.name(),&self.dirs.files,&self.dirs.name)?;
            let outgoing=Stage::new(&self.parent,&self.parent_path,&json!({"version":1,"direction":"undo-consume","undo":row,"restored":restored_id}))?;
            let consumed=(||{
                self.check_outgoing()?;pair_guard()?;outgoing.current()?;
                tree.verify_stamps(&self.parent,self.name(),&self.dirs.files,&self.dirs.name)?;
                rename_noreplace(&held_path(&self.parent).join(self.name()),&outgoing.at("payload")).map_err(err)?;
                tree.source_detached(&self.parent,self.name(),&outgoing.dir,OsStr::new("payload"))?;
                hook(Phase::UndoAfterDetach);
                let mut guard=||{current_dir(&self.parent,&self.parent_path)?;absent(&self.parent,self.name())?;pair_guard()?;outgoing.current()};
                tree.cleanup_captured(&outgoing.dir,OsStr::new("payload"),&self.dirs.files,&self.dirs.name,&mut guard)?;
                guard()?;tree.verify_destination_stamps(&self.dirs.files,&self.dirs.name)?;
                if !self.metadata.same(&Info::capture(&info)?){return Err("Restored Trash metadata changed".into());}
                Ok::<_,String>(outgoing.finish().err())
            })().map_err(|e|outgoing.recovery(e))?;
            let other=incoming.finish().err();
            let warning=match(consumed,other){(Some(a),Some(b))=>Some(format!("{a}; {b}")),(a,b)=>a.or(b)};
            Ok(json!({"version":1,"stored":self.dirs.stored,"identity":restored_id,"info":info_id,"original":self.original,"from":self.from,"warning":warning}))
        })();
        result.map_err(|e|incoming.recovery(e))
    }
}
pub(super) fn undo_stdin()->Result<()>{
    let mut line=Vec::new();
    io::stdin().lock().take((RECEIPT_LIMIT+1) as u64).read_until(b'\n',&mut line).map_err(err)?;
    if line.len()>RECEIPT_LIMIT||line.last()!=Some(&b'\n'){return Err("Invalid bounded cross-mount undo receipt".into());}
    let row:Value=serde_json::from_slice(&line).map_err(|_|"Invalid cross-mount undo JSON")?;
    let inverse=Inverse::admit(&row)?;
    let result=inverse.execute(&row,|_|{})?;
    println!("cross-trash-undo-done {result}");Ok(())
}

#[cfg(test)]
mod tests{
    use super::*;
    struct Fixture{base:PathBuf,dest:PathBuf,stored:PathBuf,info:PathBuf}
    impl Drop for Fixture{fn drop(&mut self){let _=fs::remove_dir_all(&self.base);let _=fs::remove_dir_all(&self.dest);}}
    impl Fixture{
        fn new()->Self{
            // Actual distinct-mount private runner only. Never fall back
            // to the user's actual XDG Trash or a local system mount.
            assert_eq!(env::var_os("MYFM_CROSS_VERIFY_SOURCE").as_deref(),Some(OsStr::new("/fixture")));
            assert_eq!(env::var_os("MYFM_CROSS_VERIFY_DEST").as_deref(),Some(OsStr::new("/cross")));
            assert!(!Path::new("/dev/bus/usb").exists()&&!Path::new("/dev/dri").exists());
            let time=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let name=format!("cross-pair-{}-{time}",std::process::id());
            let base=Path::new("/fixture").join(&name);let dest=Path::new("/cross").join(&name);
            fs::create_dir(&base).unwrap();fs::create_dir(&dest).unwrap();fs::create_dir(base.join("home")).unwrap();
            assert_ne!(mount_id(&File::open(&base).unwrap()).unwrap(),mount_id(&File::open(&dest).unwrap()).unwrap());
            let data=base.join("data");let trash=data.join("Trash");let stored=trash.join("files/owned");let info=trash.join("info/owned.trashinfo");
            fs::create_dir_all(&stored).unwrap();fs::create_dir_all(info.parent().unwrap()).unwrap();
            fs::write(stored.join("a"),b"owned child").unwrap();
            fs::write(&info,format!("[Trash Info]\nPath={}\nDeletionDate=2026-12-28T00:00:00\n",base.join("folder").display())).unwrap();
            // These focused tests are run --test-threads=1 in isolated bwrap.
            unsafe{env::set_var("HOME",base.join("home"));env::set_var("XDG_DATA_HOME",data);env::set_var("MYFM_TEST_TRASH_HOME_ONLY","1");}
            Self{base,dest,stored,info}
        }
        fn source(&self)->(Source,crate::drop_ingress::VirtualDestination){
            let listed=transfer_listing();let e=listed.get(self.stored.to_str().unwrap()).unwrap();
            let row=json!({"stored":self.stored,"root":e["identity"],"relative":"","leaf":e["identity"],"name":"folder","info":e["info_identity"]});
            let m=self.dest.symlink_metadata().unwrap();
            let record=json!({"kind":"trash","op":"move","destination":{"path":self.dest,"dev":m.dev().to_string(),"ino":m.ino().to_string(),"mode":m.mode().to_string(),"mount":mount_id(&File::open(&self.dest).unwrap()).unwrap().to_string()},"sources":[row]});
            let drop=crate::drop_ingress::VirtualDrop::read(io::Cursor::new(format!("{record}\n"))).unwrap();
            let dest=drop.pin_destination().unwrap();let src=Source::admit(&listed,&row,&dest).unwrap();(src,dest)
        }
        fn stages(path:&Path)->Vec<PathBuf>{fs::read_dir(path).unwrap().filter_map(std::result::Result::ok).filter(|e|e.file_name().to_string_lossy().starts_with(".myfm-cross-move-")).map(|e|e.path()).collect()}
        fn root(&self)->&Path{self.stored.parent().unwrap().parent().unwrap()}
        fn moved(&self)->Value{
            let (src,dest)=self.source();let(_,undo,warning)=src.execute(&dest,|_|{}).unwrap();
            assert!(warning.is_none(),"{warning:?}");assert!(!self.stored.exists()&&!self.info.exists());assert_eq!(fs::read(self.dest.join("folder/a")).unwrap(),b"owned child");undo
        }
    }
    fn same_times(a:&Path,b:&Path){
        let m=a.metadata().unwrap();let ts=[libc::timespec{tv_sec:m.atime(),tv_nsec:m.atime_nsec()},libc::timespec{tv_sec:m.mtime(),tv_nsec:m.mtime_nsec()}];
        let p=std::ffi::CString::new(b.as_os_str().as_bytes()).unwrap();assert_eq!(unsafe{libc::utimensat(libc::AT_FDCWD,p.as_ptr(),ts.as_ptr(),libc::AT_SYMLINK_NOFOLLOW)},0);
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn changed_during_copy_even_matching_destination_retains_live_pair(){
        let f=Fixture::new();let (src,dest)=f.source();
        let error=src.execute(&dest,|phase|if phase==Phase::AfterCopy{
            let stage=Fixture::stages(&f.dest).pop().unwrap();
            fs::write(f.stored.join("a"),b"new source bytes").unwrap();fs::write(stage.join("payload/a"),b"new source bytes").unwrap();
            same_times(&f.stored.join("a"),&stage.join("payload/a"));
        }).unwrap_err();
        assert!(error.contains("source tree changed during copy"),"{error}");
        assert_eq!(fs::read(f.stored.join("a")).unwrap(),b"new source bytes");assert!(f.info.exists());assert!(!f.dest.join("folder").exists());
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn destination_replaced_after_publication_never_detaches_live_source(){
        let f=Fixture::new();let (src,dest)=f.source();let retired=f.dest.with_extension("retired");
        let error=src.execute(&dest,|phase|if phase==Phase::AfterPublish{
            fs::rename(&f.dest,&retired).unwrap();fs::create_dir(&f.dest).unwrap();
        }).unwrap_err();
        assert!(error.contains("changed"),"{error}");assert!(f.stored.exists()&&f.info.exists());
        assert_eq!(fs::read(retired.join("folder/a")).unwrap(),b"owned child");assert!(!f.dest.join("folder").exists());fs::remove_dir_all(retired).unwrap();
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn metadata_replacement_after_payload_detach_keeps_exact_recovery_and_independent_info(){
        let f=Fixture::new();let (src,dest)=f.source();let old_info=fs::read(&f.info).unwrap();
        let error=src.execute(&dest,|phase|if phase==Phase::AfterObjectDetach{
            fs::rename(&f.info,f.base.join("retired-info")).unwrap();fs::write(&f.info,b"independent metadata").unwrap();
        }).unwrap_err();
        assert!(error.contains("recovery"),"{error}");assert_eq!(fs::read(&f.info).unwrap(),b"independent metadata");
        assert_eq!(fs::read(f.base.join("retired-info")).unwrap(),old_info);
        let stage=Fixture::stages(f.root()).pop().unwrap();
        assert_eq!(fs::read(stage.join("payload/a")).unwrap(),b"owned child");assert_eq!(fs::read(f.dest.join("folder/a")).unwrap(),b"owned child");
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn destination_change_after_pair_detach_keeps_exact_payload_and_info(){
        let f=Fixture::new();let (src,dest)=f.source();let old_info=fs::read(&f.info).unwrap();
        let error=src.execute(&dest,|phase|if phase==Phase::AfterPairDetach{
            fs::write(f.dest.join("folder/a"),b"independent target").unwrap();
        }).unwrap_err();
        assert!(error.contains("recovery"),"{error}");let stage=Fixture::stages(f.root()).pop().unwrap();
        assert_eq!(fs::read(stage.join("payload/a")).unwrap(),b"owned child");assert_eq!(fs::read(stage.join("info")).unwrap(),old_info);
        assert_eq!(fs::read(f.dest.join("folder/a")).unwrap(),b"independent target");assert!(!f.info.exists()&&!f.stored.exists());
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn undo_late_payload_conflict_reclaims_only_our_info_outgoing_retained(){
        let f=Fixture::new();let old_info=fs::read(&f.info).unwrap();let undo=f.moved();let inv=Inverse::admit(&undo).unwrap();
        let error=inv.execute(&undo,|phase|if phase==Phase::UndoAfterInfoPublish{fs::write(&f.stored,b"independent payload").unwrap();}).unwrap_err();
        assert!(error.contains("incomplete metadata reclaimed"),"{error}");assert_eq!(fs::read(&f.stored).unwrap(),b"independent payload");
        assert!(!f.info.exists());assert_eq!(fs::read(f.dest.join("folder/a")).unwrap(),b"owned child");
        let stage=Fixture::stages(f.root()).pop().unwrap();assert_eq!(fs::read(stage.join("info")).unwrap(),old_info);assert_eq!(fs::read(stage.join("payload/a")).unwrap(),b"owned child");
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn undo_replaced_metadata_after_own_publication_never_erases_independent_info(){
        let f=Fixture::new();let undo=f.moved();let inv=Inverse::admit(&undo).unwrap();
        let error=inv.execute(&undo,|phase|if phase==Phase::UndoAfterInfoPublish{
            fs::rename(&f.info,f.base.join("retired-own-info")).unwrap();fs::write(&f.info,b"independent metadata").unwrap();
        }).unwrap_err();
        assert!(error.contains("reclamation uncertain"),"{error}");assert_eq!(fs::read(&f.info).unwrap(),b"independent metadata");
        assert!(!f.stored.exists());assert_eq!(fs::read(f.dest.join("folder/a")).unwrap(),b"owned child");
        let stage=Fixture::stages(f.root()).pop().unwrap();assert_eq!(fs::read(stage.join("payload/a")).unwrap(),b"owned child");
    }
    #[test]
    #[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
    fn undo_destination_change_after_outgoing_detach_keeps_recovery(){
        let f=Fixture::new();let undo=f.moved();let inv=Inverse::admit(&undo).unwrap();
        let error=inv.execute(&undo,|phase|if phase==Phase::UndoAfterDetach{fs::write(f.stored.join("a"),b"independent restored child").unwrap();}).unwrap_err();
        assert!(error.contains("recovery"),"{error}");assert!(f.info.exists());assert_eq!(fs::read(f.stored.join("a")).unwrap(),b"independent restored child");
        let stage=Fixture::stages(&f.dest).pop().unwrap();assert_eq!(fs::read(stage.join("payload/a")).unwrap(),b"owned child");
    }
}
