//! Android Trash checked operations. No mount-ID inference from st_dev; named topology
//! observation is separate and an observed descendant mount refuses recursive deletion.
use std::{ffi::{CString,OsStr,OsString},fs::{self,File},io::{self,Read},os::{fd::{AsRawFd,FromRawFd},unix::{ffi::OsStrExt,fs::MetadataExt}},path::{Path,PathBuf,Component}};
use jni::{JNIEnv,objects::{JClass,JString},sys::jstring};
#[path="trash_mount_observation.rs"]mod mount_observation;
type Result<T>=io::Result<T>;
fn err(s:&str)->io::Error{io::Error::other(s)}
fn raw(fd:i32)->Result<File>{if fd<0{Err(io::Error::last_os_error())}else{Ok(unsafe{File::from_raw_fd(fd)})}}
fn done(v:i32)->Result<()>{if v==0{Ok(())}else{Err(io::Error::last_os_error())}}
fn name(n:&OsStr)->Result<CString>{let b=n.as_bytes();if b.is_empty()||b==b"."||b==b".."||b.contains(&b'/'){return Err(err("Invalid Trash component"))}CString::new(b).map_err(|_|err("Invalid Trash component"))}
fn held(p:&File,n:&OsStr)->Result<File>{raw(unsafe{libc::openat(p.as_raw_fd(),name(n)?.as_ptr(),libc::O_PATH|libc::O_NOFOLLOW|libc::O_CLOEXEC)})}
fn fdpath(f:&File)->PathBuf{PathBuf::from(format!("/proc/self/fd/{}",f.as_raw_fd()))}
fn id(f:&File)->Result<String>{let m=f.metadata()?;Ok(format!("{}:{}:{}",m.dev(),m.ino(),m.mode()&libc::S_IFMT))}
fn stamp(f:&File)->Result<String>{let m=f.metadata()?;if !m.is_file()&&!m.is_dir(){return Err(err("Unsupported Trash entry"))}Ok(format!("{}|{}:{}:{}:{}:{}:{}",id(f)?,m.mode(),m.size(),m.mtime(),m.mtime_nsec(),m.ctime(),m.ctime_nsec()))}
fn leaf(p:&Path)->Result<&OsStr>{p.file_name().ok_or_else(||err("Missing Trash name"))}
fn parent(p:&Path)->Result<&Path>{p.parent().ok_or_else(||err("Missing Trash parent"))}
fn walk_dirs(mut f:File,p:&Path,create:bool)->Result<File>{
 if !components(p){return Err(err("Invalid Trash relative path"))}
 for c in p.components(){let Component::Normal(n)=c else{return Err(err("Invalid Trash path"))};
  let next=match held(&f,n){Ok(f)=>f,Err(e) if create&&e.kind()==io::ErrorKind::NotFound=>{done(unsafe{libc::mkdirat(f.as_raw_fd(),name(n)?.as_ptr(),0o777)})?;held(&f,n)?},Err(e)=>return Err(e)};
  if !next.metadata()?.is_dir(){return Err(err("Trash folder is not a real directory"))}f=next;
 }Ok(f)
}
fn named(p:&Path)->Result<File>{
 let relative=p.strip_prefix("/").map_err(|_|err("Invalid Trash path"))?;
 let root=raw(unsafe{libc::open(c"/".as_ptr(),libc::O_PATH|libc::O_DIRECTORY|libc::O_CLOEXEC)})?;
 walk_dirs(root,relative,false)
}
fn original_parent(volume:&Path,volume_fd:&File,target_parent:&Path)->Result<File>{
 let relative=target_parent.strip_prefix(volume).map_err(|_|err("Original parent outside Trash volume"))?;
 same_dir(volume,volume_fd)?;
 let dest=walk_dirs(volume_fd.try_clone()?,relative,true)?;
 same_dir(volume,volume_fd)?;same_dir(target_parent,&dest)?;Ok(dest)
}
fn named_leaf(p:&Path)->Result<File>{held(&named(parent(p)?)?,leaf(p)?)}
fn same_named(p:&Path,f:&File)->Result<()>{if id(&named_leaf(p)?)?!=id(f)?{return Err(err("Trash item replaced"))}Ok(())}
fn same_dir(p:&Path,f:&File)->Result<()>{if id(&named(p)?)?!=id(f)?{return Err(err("Trash folder replaced"))}Ok(())}
fn read_meta(f:&File)->Result<String>{let mut s=String::new();File::open(fdpath(f))?.take(16385).read_to_string(&mut s)?;if s.is_empty()||s.len()>16384{return Err(err("Invalid Trash metadata"))}Ok(s)}
fn sync_dir(f:&File)->Result<()>{File::open(fdpath(f))?.sync_all()}
fn rename(p:&File,n:&OsStr,q:&File,m:&OsStr)->Result<()>{done(unsafe{libc::syscall(libc::SYS_renameat2,p.as_raw_fd(),name(n)?.as_ptr(),q.as_raw_fd(),name(m)?.as_ptr(),libc::RENAME_NOREPLACE) as i32})}
fn unlink(p:&File,n:&OsStr,expected:&File,dir:bool)->Result<()>{if id(&held(p,n)?)?!=id(expected)?{return Err(err("Trash entry replaced; retained"))}done(unsafe{libc::unlinkat(p.as_raw_fd(),name(n)?.as_ptr(),if dir{libc::AT_REMOVEDIR}else{0})})}
fn components(p:&Path)->bool{let b=p.as_os_str().as_bytes();b.is_empty()||(!p.is_absolute()&&b.split(|&x|x==b'/').all(|x|!x.is_empty()&&x!=b"."&&x!=b".."&&!x.iter().any(|&c|c==b'\\'||c<32)))}
struct Tree {name:OsString,stamp:String,directory:bool,children:Vec<Tree>}
fn stack()->Result<()>{let mut a=std::mem::MaybeUninit::<libc::pthread_attr_t>::uninit();let r=unsafe{libc::pthread_getattr_np(libc::pthread_self(),a.as_mut_ptr())};if r!=0{return Err(io::Error::from_raw_os_error(r))}let mut a=unsafe{a.assume_init()};let mut base=std::ptr::null_mut();let mut size=0usize;let r=unsafe{libc::pthread_attr_getstack(&a,&mut base,&mut size)};unsafe{libc::pthread_attr_destroy(&mut a)};if r!=0{return Err(io::Error::from_raw_os_error(r))}if (&size as *const _ as usize)<(base as usize).saturating_add(128*1024){return Err(err("Trash tree too deep for safe traversal"))}Ok(())}
fn names(f:&File)->Result<Vec<OsString>>{let mut v=Vec::new();for entry in fs::read_dir(fdpath(f))?{v.try_reserve(1).map_err(|_|err("Insufficient Trash receipt memory"))?;v.push(entry?.file_name())}v.sort_unstable();Ok(v)}
fn tree(f:&File,n:OsString,dev:u64)->Result<Tree>{stack()?;let m=f.metadata()?;if m.dev()!=dev{return Err(err("Mounted Trash child; retained"))}let s=stamp(f)?;let mut children=Vec::new();if m.is_dir(){for n in names(f)?{children.try_reserve(1).map_err(|_|err("Insufficient Trash receipt memory"))?;children.push(tree(&held(f,&n)?,n,dev)?);}}if stamp(f)?!=s{return Err(err("Trash tree changed"))}Ok(Tree{name:n,stamp:s,directory:m.is_dir(),children})}
// Exact pre-detach stamp for every node. Only the one directory moved by our own
// RENAME_NOREPLACE may get new mtime+ctime (observed on Android emulated FUSE).
// Its identity, type/mode/size and complete descendant names/full stamps remain exact.
// A moved regular file permits only its own ctime transition, never mtime or size.
fn stamp_matches(expected:&str,actual:&str,detached_root:bool,directory:bool)->bool{
    if !detached_root{return expected==actual}
    let split=if directory{5}else{3};
    expected.rsplitn(split,':').nth(split-1).zip(actual.rsplitn(split,':').nth(split-1)).is_some_and(|(a,b)|a==b)
}
fn verify_children(f:&File,children:&[Tree])->Result<()> {let current=names(f)?;if current.len()!=children.len()||current.iter().zip(children).any(|(n,t)|n!=&t.name){return Err(err("Unexpected Trash children; retained"))}for child in children{verify(&held(f,&child.name)?,child,false)?}Ok(())}
fn verify(f:&File,t:&Tree,root_after_rename:bool)->Result<()> {stack()?;let s=stamp(f)?;let directory=f.metadata()?.is_dir();if directory!=t.directory||!stamp_matches(&t.stamp,&s,root_after_rename,directory){return Err(err("Trash receipt changed"))}if directory{verify_children(f,&t.children)?}Ok(())}
fn verify_direct(f:&File,t:&Tree)->Result<()> {
    if stamp(f)?!=t.stamp{return Err(err("Trash receipt changed"))}
    if t.directory{let current=names(f)?;if current.len()!=t.children.len()||current.iter().zip(&t.children).any(|(n,t)|n!=&t.name){return Err(err("Unexpected Trash children; retained"))}
        for child in &t.children{if stamp(&held(f,&child.name)?)?!=child.stamp{return Err(err("Trash child changed; retained"))}}}
    Ok(())
}
fn consume(p:&File,f:&File,t:&Tree,root_after_rename:bool)->Result<()> {stack()?;verify(f,t,root_after_rename)?;if f.metadata()?.is_dir(){for child in &t.children{let c=held(f,&child.name)?;consume(f,&c,child,false)?}if !names(f)?.is_empty(){return Err(err("Unexpected Trash children; retained"))}unlink(p,&t.name,f,true)}else{unlink(p,&t.name,f,false)}}
// Android's emulated FUSE may change directory descendant timestamps when an ancestor is renamed.
// Never waive a descendant stamp. Process captured directory children postorder, then detach the
// remaining shallow subtree. Each regular file is still deleted exactly once, no content reread,
// and a shallow directory (even a very wide one) needs only one recovery rename.
fn delete_captured(path:&Path,p:&File,f:&File,record_path:&Path,record:&File,mut t:Tree,
    observed_id:u64,observed_dev:u64,owner_check:&impl Fn()->Result<()>,completed:&mut usize)->Result<()> {
    stack()?;verify_direct(f,&t)?;let original_id=id(f)?;let original_mode=f.metadata()?.mode();
    if t.directory&&t.children.iter().any(|child|child.directory){
        let children=std::mem::take(&mut t.children);let regular=children.iter().filter(|child|!child.directory).count();
        let mut remaining=Vec::new();remaining.try_reserve_exact(regular).map_err(|_|err("Insufficient Trash receipt memory"))?;
        for child in children {
            if child.directory {
                owner_check()?;same_named(path,f)?;
                if id(f)?!=original_id||f.metadata()?.mode()!=original_mode{return Err(err("Trash parent changed; retained"))}
                let held_child=held(f,&child.name)?;let child_path=path.join(&child.name);
                delete_captured(&child_path,f,&held_child,record_path,record,child,observed_id,observed_dev,owner_check,completed)?;
            }else{remaining.push(child)}
        }
        // Only our own successful captured directory removals can rebase the parent's stamp.
        // Remaining names and every full child stamp must still be exactly the preflight receipt.
        owner_check()?;same_named(path,f)?;
        if id(f)?!=original_id||f.metadata()?.mode()!=original_mode{return Err(err("Trash parent changed; retained"))}
        verify_children(f,&remaining)?;t.children=remaining;t.stamp=stamp(f)?;
    }
    verify(f,&t,false)?;owner_check()?;same_dir(parent(path)?,p)?;same_named(path,f)?;same_dir(record_path,record)?;
    let before=mount_observation::observe_named(path,f,true)?;
    if before.observed_table_id()!=observed_id||before.observed_device()!=observed_dev{return Err(err("Observed Trash mount changed"))}
    // Actual kernel NOREPLACE detach, then validate the held identity and exact shallow receipt.
    let mut nonce=[0u8;16];File::open("/dev/urandom")?.read_exact(&mut nonce)?;
    let stage=OsString::from(format!(".delete-recovery-{}",nonce.iter().map(|x|format!("{x:02x}")).collect::<String>()));
    rename(p,leaf(path)?,record,&stage)?;
    if id(&held(record,&stage)?)?!=id(f)?{let _=rename(record,&stage,p,leaf(path)?);return Err(err("Trash changed during detach; retained"))}
    sync_dir(p)?;sync_dir(record)?;t.name=stage;
    let staged=record_path.join(&t.name);
    let qualified=mount_observation::observe_named(&staged,f,true).and_then(|observed|if observed.observed_table_id()!=observed_id||observed.observed_device()!=observed_dev{Err(err("Observed mount changed"))}else{verify(f,&t,true)});
    if let Err(e)=qualified {
        if id(&held(record,&t.name)?)?==id(f)?&&same_dir(parent(path)?,p).is_ok(){let _=rename(record,&t.name,p,leaf(path)?);}
        return Err(err(&format!("Trash deletion not started for this subtree; original or recovery retained: {e}")))
    }
    consume(record,f,&t,true).map_err(|e|err(&format!("Trash deletion incomplete; recovery retained: {e}")))?;
    sync_dir(record)?;*completed=completed.saturating_add(1);Ok(())
}
fn cleanup(record:&File,data:&File,meta:&File,meta_stamp:&str,meta_text:&str)->Result<()> {if !names(data)?.is_empty()||names(record)?!=vec![OsString::from("data"),OsString::from("info.json")]{return Err(err("Trash record contains recovery entries; retained"))}if stamp(meta)?!=meta_stamp||read_meta(meta)?!=meta_text{return Err(err("Trash metadata changed; retained"))}unlink(record,OsStr::new("data"),data,true)?;unlink(record,OsStr::new("info.json"),meta,false)?;sync_dir(record)?;Ok(())}
fn operate(kind:&str,src:&Path,payload:&Path,meta_path:&Path,target:&Path,root_stamp:&str,info_stamp:&str,info:&str,leaf_stamp:&str)->Result<()> {
 if !matches!(kind,"restore"|"move"|"delete")||!src.starts_with(payload)||meta_path.file_name()!=Some(OsStr::new("info.json")){return Err(err("Invalid Trash receipt"))}
 let record_path=parent(meta_path)?;let data_path=parent(payload)?;if parent(data_path)?!=record_path||leaf(data_path)?!=OsStr::new("data"){return Err(err("Invalid Trash record"))}
 let bin_path=parent(record_path)?;if leaf(bin_path)?!=OsStr::new(".MyFM-Trash"){return Err(err("Invalid Trash root"))}let volume=parent(bin_path)?;let volume_fd=named(volume)?;
 let original=serde_json::from_str::<serde_json::Value>(info).map_err(|_|err("Invalid Trash metadata"))?;let relative=Path::new(original.get("path").and_then(|x|x.as_str()).ok_or_else(||err("Invalid Trash metadata"))?);if !components(relative)||leaf(relative)?!=leaf(payload)?{return Err(err("Invalid Trash original path"))}
 let below=src.strip_prefix(payload).map_err(|_|err("Invalid Trash source"))?;if !components(below){return Err(err("Invalid nested Trash route"))}
 if kind=="restore"&&target!=volume.join(relative).join(below){return Err(err("Original restore destination changed"))}if kind=="move"&&(target.starts_with(bin_path)||leaf(target)?!=leaf(src)?){return Err(err("Invalid Trash move destination"))}
 let sp=parent(src)?;let orig_parent=named(sp)?;let source=held(&orig_parent,leaf(src)?)?;let root=named_leaf(payload)?;let meta=named_leaf(meta_path)?;let data=named(data_path)?;let record=named(record_path)?;
 let owner_check=||->Result<()> {same_dir(volume,&volume_fd)?;same_dir(sp,&orig_parent)?;same_named(src,&source)?;same_named(payload,&root)?;same_named(meta_path,&meta)?;if id(&root)?!=root_stamp||stamp(&meta)?!=info_stamp||read_meta(&meta)?!=info{return Err(err("Trash changed; refresh"))}Ok(())};
 let check=||->Result<()> {owner_check()?;if stamp(&source)?!=leaf_stamp{return Err(err("Trash changed; refresh"))}Ok(())};check()?;
 if kind=="delete" {
  let before=mount_observation::observe_named(src,&source,true)?;
  let t=tree(&source,leaf(src)?.to_owned(),source.metadata()?.dev())?;verify(&source,&t,false)?;check()?;
  if before!=mount_observation::observe_named(src,&source,true)?{return Err(err("Trash mount changed"))}
  let mut completed=0;
  delete_captured(src,&orig_parent,&source,record_path,&record,t,before.observed_table_id(),before.observed_device(),&owner_check,&mut completed)
    .map_err(|e|err(&format!("Trash deletion incomplete ({completed} captured subtrees removed); remaining original or recovery retained: {e}")))?;
 }else{
  let tp=parent(target)?;let dest=if kind=="restore"&&src!=payload{original_parent(volume,&volume_fd,tp)?}else{named(tp)?};same_dir(tp,&dest)?;check()?;rename(&orig_parent,leaf(src)?,&dest,leaf(target)?)?;
  if id(&held(&dest,leaf(target)?)?)?!=id(&source)?{let _=rename(&dest,leaf(target)?,&orig_parent,leaf(src)?);return Err(err("Trash changed during move; retained"))}
  sync_dir(&dest)?;sync_dir(&orig_parent)?;
 }
 if src==payload{same_dir(record_path,&record)?;same_dir(data_path,&data)?;same_named(meta_path,&meta)?;cleanup(&record,&data,&meta,info_stamp,info)?;let bin=named(bin_path)?;unlink(&bin,leaf(record_path)?,&record,true)?;sync_dir(&bin)?;}
 Ok(())
}
fn jresult(env:&mut JNIEnv,r:Result<String>)->jstring{match r{Ok(s)=>env.new_string(s).map(|s|s.into_raw()).unwrap_or(std::ptr::null_mut()),Err(e)=>{let _=env.throw_new("java/io/IOException",e.to_string());std::ptr::null_mut()}}}
fn arg(env:&mut JNIEnv,s:JString)->Result<String>{env.get_string(&s).map(Into::into).map_err(|_|err("Invalid Trash argument"))}
#[unsafe(no_mangle)]pub extern "system" fn Java_app_smallthingz_trash_TrashNative_stamp(mut env:JNIEnv,_:JClass,path:JString)->jstring{let r=arg(&mut env,path).and_then(|p|stamp(&named_leaf(Path::new(&p))?));jresult(&mut env,r)}
#[unsafe(no_mangle)]pub extern "system" fn Java_app_smallthingz_trash_TrashNative_operate(mut env:JNIEnv,_:JClass,kind:JString,source:JString,payload:JString,meta:JString,target:JString,root:JString,info_stamp:JString,info:JString,leaf_stamp:JString)->jstring{
 let r=(||{let k=arg(&mut env,kind)?;let s=arg(&mut env,source)?;let p=arg(&mut env,payload)?;let m=arg(&mut env,meta)?;let t=arg(&mut env,target)?;let r=arg(&mut env,root)?;let e=arg(&mut env,info_stamp)?;let i=arg(&mut env,info)?;let l=arg(&mut env,leaf_stamp)?;operate(&k,Path::new(&s),Path::new(&p),Path::new(&m),Path::new(&t),&r,&e,&i,&l)?;Ok("ok".to_owned())})();jresult(&mut env,r)
}
#[cfg(test)] mod tests {
 use super::*;
 struct Owned {p:PathBuf}
 impl Owned {fn new()->Self{let mut b=[0;16];File::open("/dev/urandom").unwrap().read_exact(&mut b).unwrap();let p=std::env::temp_dir().join(format!("myfm-trash-{}",b.iter().map(|x|format!("{x:02x}")).collect::<String>()));fs::create_dir(&p).unwrap();Self{p}}}
 impl Drop for Owned{fn drop(&mut self){fs::remove_dir_all(&self.p).unwrap()}}
 struct Case {base:Owned,payload:PathBuf,meta:PathBuf,info:String}
 impl Case {fn new()->Self{let base=Owned::new();let record=base.p.join(".MyFM-Trash/12345678-1234-1234-1234-123456789abc");let payload=record.join("data/Folder");fs::create_dir_all(payload.join("Deep")).unwrap();fs::write(payload.join("a"),b"alpha").unwrap();fs::write(payload.join("b"),b"beta").unwrap();fs::write(payload.join("Deep/c"),b"charlie").unwrap();let meta=record.join("info.json");let info=r#"{"path":"original/Folder","time":1}"#.to_owned();fs::write(&meta,&info).unwrap();fs::create_dir(base.p.join("original")).unwrap();Self{base,payload,meta,info}}
 fn receipt(&self,s:&Path)->(String,String,String){(id(&named_leaf(&self.payload).unwrap()).unwrap(),stamp(&named_leaf(&self.meta).unwrap()).unwrap(),stamp(&named_leaf(s).unwrap()).unwrap())}
 fn run(&self,kind:&str,s:&Path,d:&Path,r:&(String,String,String))->Result<()>{operate(kind,s,&self.payload,&self.meta,d,&r.0,&r.1,&self.info,&r.2)} }
 #[test]fn nested_restore_and_sibling_receipts(){let c=Case::new();let a=c.payload.join("a");let b=c.payload.join("b");let ra=c.receipt(&a);let rb=c.receipt(&b);let x=c.base.p.join("original/Folder/a");let y=c.base.p.join("original/Folder/b");c.run("restore",&a,&x,&ra).unwrap();c.run("restore",&b,&y,&rb).unwrap();assert_eq!(fs::read(x).unwrap(),b"alpha");assert_eq!(fs::read(y).unwrap(),b"beta");assert_eq!(fs::read_to_string(c.meta).unwrap(),c.info);assert!(c.payload.join("Deep/c").is_file())}
 #[test]fn stale_leaf_and_metadata_and_collision_zero_effect(){let c=Case::new();let a=c.payload.join("a");let r=c.receipt(&a);fs::rename(&a,c.payload.join("old")).unwrap();fs::write(&a,b"replacement").unwrap();let dst=c.base.p.join("original/Folder/a");assert!(c.run("restore",&a,&dst,&r).is_err());assert!(!dst.exists());let r=c.receipt(&a);fs::write(&c.meta,&format!("{} ",c.info)).unwrap();assert!(c.run("delete",&a,Path::new(""),&r).is_err());assert_eq!(fs::read(&a).unwrap(),b"replacement");fs::write(&c.meta,&c.info).unwrap();fs::create_dir_all(dst.parent().unwrap()).unwrap();fs::write(&dst,b"foreign").unwrap();let r=c.receipt(&a);assert!(c.run("restore",&a,&dst,&r).is_err());assert_eq!(fs::read(dst).unwrap(),b"foreign");assert!(a.exists())}
 #[test]fn nested_delete_retains_parent_and_whole_restore(){let c=Case::new();let d=c.payload.join("Deep");let r=c.receipt(&d);c.run("delete",&d,Path::new(""),&r).unwrap();assert!(!d.exists());assert_eq!(fs::read_to_string(&c.meta).unwrap(),c.info);assert!(c.payload.join("a").exists());let r=c.receipt(&c.payload);let dst=c.base.p.join("original/Folder");c.run("restore",&c.payload,&dst,&r).unwrap();assert_eq!(fs::read(dst.join("a")).unwrap(),b"alpha");assert!(!c.meta.exists())}
 #[test]fn whole_delete_only_original_record(){let c=Case::new();let foreign=c.base.p.join(".MyFM-Trash/unrelated");fs::write(&foreign,b"keep").unwrap();let r=c.receipt(&c.payload);c.run("delete",&c.payload,Path::new(""),&r).unwrap();assert!(!c.meta.exists());assert_eq!(fs::read(foreign).unwrap(),b"keep")}
 #[test]fn move_nested_no_replace_and_metadata_retained(){let c=Case::new();let d=c.base.p.join("destination");fs::create_dir(&d).unwrap();let a=c.payload.join("a");let r=c.receipt(&a);let target=d.join("a");c.run("move",&a,&target,&r).unwrap();assert_eq!(fs::read(target).unwrap(),b"alpha");assert!(c.meta.exists());assert!(c.payload.join("b").exists())}
 #[test]fn missing_original_parent_never_created_in_replaced_volume(){let root=Owned::new();let volume=root.p.join("volume");fs::create_dir(&volume).unwrap();let pin=named(&volume).unwrap();let target=volume.join("one/two");let moved=root.p.join("moved");fs::rename(&volume,&moved).unwrap();assert!(original_parent(&volume,&pin,&target).is_err());assert!(!volume.exists());assert!(!moved.join("one").exists());fs::create_dir(&volume).unwrap();assert!(original_parent(&volume,&pin,&target).is_err());assert!(!target.exists());assert!(!moved.join("one").exists());let current=named(&volume).unwrap();let d=original_parent(&volume,&current,&target).unwrap();assert_eq!(id(&d).unwrap(),id(&named(&target).unwrap()).unwrap());}
 #[test]fn android_directory_rename_transition_is_root_only_and_not_a_size_or_mode_mask(){
 let before="92:109788:16384|17912:3452:1798502052:865005429:1798502052:869005429";
 let after="92:109788:16384|17912:3452:1798502052:897005429:1798502052:897005429";
 assert!(stamp_matches(before,after,true,true));assert!(!stamp_matches(before,after,false,true));assert!(!stamp_matches(before,after,true,false));
 assert!(!stamp_matches(before,&after.replace("3452","3453"),true,true));assert!(!stamp_matches(before,&after.replace("17912","17913"),true,true));assert!(!stamp_matches(before,&after.replace("109788","109789"),true,true));
 }
 #[test]fn actual_detached_directory_changed_child_or_new_name_refuses_consumption(){
 let c=Case::new();let source_parent=named(parent(&c.payload).unwrap()).unwrap();let root=named_leaf(&c.payload).unwrap();let record=named(parent(&c.meta).unwrap()).unwrap();let t=tree(&root,leaf(&c.payload).unwrap().to_owned(),root.metadata().unwrap().dev()).unwrap();
 let stage=OsStr::new("owned-stage");rename(&source_parent,leaf(&c.payload).unwrap(),&record,stage).unwrap();let staged=parent(&c.meta).unwrap().join(stage);verify(&root,&t,true).unwrap();
 fs::write(staged.join("a"),b"changed").unwrap();assert!(verify(&root,&t,true).is_err());fs::write(staged.join("extra"),b"unknown").unwrap();assert!(verify(&root,&t,true).is_err());assert_eq!(fs::read(staged.join("extra")).unwrap(),b"unknown");rename(&record,stage,&source_parent,leaf(&c.payload).unwrap()).unwrap();assert_eq!(fs::read(c.payload.join("extra")).unwrap(),b"unknown");assert!(c.meta.exists());
 }
 #[test]fn exact_deep_postorder_removes_nested_directory_and_regular_siblings(){let c=Case::new();fs::create_dir_all(c.payload.join("Deep/Sub/Another")).unwrap();fs::write(c.payload.join("Deep/Sub/Another/leaf"),b"deep").unwrap();let r=c.receipt(&c.payload);c.run("delete",&c.payload,Path::new(""),&r).unwrap();assert!(!c.payload.exists());assert!(!c.meta.exists());}
 #[test]fn actual_deep_partial_count_preserves_new_sibling_and_original_metadata(){
  let c=Case::new();let p=named(parent(&c.payload).unwrap()).unwrap();let root=named_leaf(&c.payload).unwrap();let record_path=parent(&c.meta).unwrap();let record=named(record_path).unwrap();let t=tree(&root,leaf(&c.payload).unwrap().to_owned(),root.metadata().unwrap().dev()).unwrap();verify(&root,&t,false).unwrap();
  let observed=mount_observation::observe_named(&c.payload,&root,true).unwrap();let calls=std::cell::Cell::new(0);let check=||{let n=calls.get()+1;calls.set(n);if n==3{fs::write(c.payload.join("new-unknown"),b"untouched").unwrap();}Ok(())};let mut completed=0;
  assert!(delete_captured(&c.payload,&p,&root,record_path,&record,t,observed.observed_table_id(),observed.observed_device(),&check,&mut completed).is_err());assert_eq!(completed,1);assert!(!c.payload.join("Deep").exists());assert_eq!(fs::read(c.payload.join("a")).unwrap(),b"alpha");assert_eq!(fs::read(c.payload.join("b")).unwrap(),b"beta");assert_eq!(fs::read(c.payload.join("new-unknown")).unwrap(),b"untouched");assert!(c.meta.exists())
 }
}
