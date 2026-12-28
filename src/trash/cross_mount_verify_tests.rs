use super::cross_mount_verify::Manifest;
use super::mount_id;
use std::{ffi::{CString,OsStr},fs::{self,File,OpenOptions},io::{Seek,SeekFrom,Write},os::{fd::AsRawFd,unix::{ffi::OsStrExt,fs::{MetadataExt,OpenOptionsExt,PermissionsExt,symlink}}},path::{Path,PathBuf},process::Command};
fn dir(p:&Path)->File{OpenOptions::new().read(true).custom_flags(libc::O_PATH|libc::O_DIRECTORY|libc::O_NOFOLLOW|libc::O_CLOEXEC).open(p).unwrap()}
fn rename(a:&File,x:&str,b:&File,y:&str){
 let x=CString::new(x).unwrap();let y=CString::new(y).unwrap();
 assert_eq!(unsafe{libc::renameat2(a.as_raw_fd(),x.as_ptr(),b.as_raw_fd(),y.as_ptr(),libc::RENAME_NOREPLACE)},0,"{}",std::io::Error::last_os_error());
}
fn attr(p:&Path,v:&[u8]){
 let p=CString::new(p.as_os_str().as_bytes()).unwrap();
 assert_eq!(unsafe{libc::setxattr(p.as_ptr(),c"user.myfm".as_ptr(),v.as_ptr().cast(),v.len(),0)},0,"{}",std::io::Error::last_os_error());
}
fn times_like(a:&Path,b:&Path){
 let m=a.symlink_metadata().unwrap();let ts=[libc::timespec{tv_sec:m.atime(),tv_nsec:m.atime_nsec()},libc::timespec{tv_sec:m.mtime(),tv_nsec:m.mtime_nsec()}];
 let p=CString::new(b.as_os_str().as_bytes()).unwrap();assert_eq!(unsafe{libc::utimensat(libc::AT_FDCWD,p.as_ptr(),ts.as_ptr(),libc::AT_SYMLINK_NOFOLLOW)},0);
}
fn copy(a:&Path,b:&Path){assert!(Command::new("cp").args(["-a","--reflink=auto","--one-file-system","--no-target-directory","--"]).arg(a).arg(b).status().unwrap().success());}
struct Fixture{src:PathBuf,dst:PathBuf}
impl Drop for Fixture{fn drop(&mut self){let _=fs::remove_dir_all(&self.src);let _=fs::remove_dir_all(&self.dst);}}
impl Fixture{
 fn new()->Self{
    // Deliberately no default local environment: actual private mount
    // namespace runner must supply owned writable fixture roots.
    let a=PathBuf::from(std::env::var_os("MYFM_CROSS_VERIFY_SOURCE").unwrap());
    let b=PathBuf::from(std::env::var_os("MYFM_CROSS_VERIFY_DEST").unwrap());
    assert_eq!(a,Path::new("/fixture"));assert_eq!(b,Path::new("/cross"));
    assert_ne!(mount_id(&dir(&a)).unwrap(),mount_id(&dir(&b)).unwrap());
    assert!(!Path::new("/dev/bus/usb").exists()&&!Path::new("/dev/dri").exists());
    let now=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
    let name=format!("cross-{}-{now}",std::process::id());let src=a.join(&name);let dst=b.join(&name);
    fs::create_dir(&src).unwrap();fs::create_dir(&dst).unwrap();
    for p in [src.join("files"),src.join("recovery"),dst.join("stage"),dst.join("published")]{fs::create_dir(p).unwrap();}
    let payload=src.join("files/owned");fs::create_dir(&payload).unwrap();fs::create_dir(payload.join("dir")).unwrap();
    fs::write(payload.join("a"),b"exact a").unwrap();fs::write(payload.join("dir/日本語 name"),b"nested exact").unwrap();
    fs::hard_link(payload.join("a"),payload.join("hardlink")).unwrap();
    fs::hard_link(payload.join("a"),src.join("external-link")).unwrap();
    symlink("missing",payload.join("symlink")).unwrap();
    let mut f=fs::File::create(payload.join("sparse")).unwrap();f.write_all(b"first").unwrap();f.seek(SeekFrom::Start(1024*1024)).unwrap();f.write_all(b"tail").unwrap();
    attr(&payload,b"root xattr");attr(&payload.join("a"),b"file xattr");
    fs::set_permissions(payload.join("a"),fs::Permissions::from_mode(0o640)).unwrap();
    assert!(Command::new("setfacl").args(["-m",&format!("u:{}:r--",unsafe{libc::geteuid()})]).arg(payload.join("a")).status().unwrap().success());
    fs::write(src.join("recovery/info"),b"original exact metadata").unwrap();
    copy(&payload,&dst.join("stage/payload"));Self{src,dst}
 }
 fn files(&self)->File{dir(&self.src.join("files"))}
 fn recovery(&self)->File{dir(&self.src.join("recovery"))}
 fn stage(&self)->File{dir(&self.dst.join("stage"))}
 fn published(&self)->File{dir(&self.dst.join("published"))}
 fn capture(&self)->Manifest{
    Manifest::capture(&self.files(),OsStr::new("owned"),&self.stage(),OsStr::new("payload")).unwrap()
 }
 fn publish(&self,m:&mut Manifest){
    let stage=self.stage();let target=self.published();
    m.sync_destination_stage(&stage,OsStr::new("payload")).unwrap();
    rename(&stage,"payload",&target,"target");
    m.destination_published(&stage,OsStr::new("payload"),&target,OsStr::new("target"),&mut||Ok(())).unwrap();
 }
 fn detach(&self,m:&mut Manifest){
    let files=self.files();let recovery=self.recovery();
    rename(&files,"owned",&recovery,"payload");
    m.source_detached(&files,OsStr::new("owned"),&recovery,OsStr::new("payload")).unwrap();
 }
 fn remove(&self,m:&mut Manifest,mut guard:impl FnMut()->Result<(),String>)->Result<(),String>{
    m.cleanup_captured(&self.recovery(),OsStr::new("payload"),&self.published(),OsStr::new("target"),&mut guard)
 }
 fn source(&self)->PathBuf{self.src.join("recovery/payload")}
 fn target(&self)->PathBuf{self.dst.join("published/target")}
 fn assert_remaining(&self){assert_eq!(fs::read(self.src.join("recovery/info")).unwrap(),b"original exact metadata");assert!(self.source().exists());}
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn valid_durable_exact_cleanup_hardlinks_sparse_symlinks(){
 let f=Fixture::new();let mut m=f.capture();f.publish(&mut m);f.detach(&mut m);
 let receipt=m.destination_receipt();assert_ne!(receipt,m.source_receipt());
 m.verify(&f.recovery(),OsStr::new("payload"),&f.published(),OsStr::new("target")).unwrap();
 f.remove(&mut m,||Ok(())).unwrap();assert!(!f.source().exists());assert_eq!(receipt,m.destination_receipt());
 assert_eq!(fs::read(f.target().join("a")).unwrap(),b"exact a");
 assert_eq!(fs::metadata(f.target().join("a")).unwrap().ino(),fs::metadata(f.target().join("hardlink")).unwrap().ino());
 assert_eq!(fs::read(f.src.join("external-link")).unwrap(),b"exact a");assert_eq!(fs::metadata(f.src.join("external-link")).unwrap().nlink(),1);
 assert_eq!(fs::read_link(f.target().join("symlink")).unwrap(),Path::new("missing"));
 assert_eq!(fs::read(f.src.join("recovery/info")).unwrap(),b"original exact metadata");
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn durability_gate_never_deletes_before_publication(){
 let f=Fixture::new();let mut m=f.capture();
 assert!(m.cleanup_captured(&f.files(),OsStr::new("owned"),&f.stage(),OsStr::new("payload"),&mut||Ok(())).is_err());
 assert!(f.src.join("files/owned/a").exists()&&f.dst.join("stage/payload/a").exists());
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn changed_bytes_after_detach_are_rejected_before_cleanup(){
 let f=Fixture::new();let mut m=f.capture();f.publish(&mut m);f.detach(&mut m);
 fs::write(f.target().join("dir/日本語 name"),b"other bytes").unwrap();
 assert!(f.remove(&mut m,||Ok(())).is_err());f.assert_remaining();
 assert_eq!(fs::read(f.source().join("a")).unwrap(),b"exact a");
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn changed_attributes_after_detach_are_rejected(){
 let f=Fixture::new();let mut m=f.capture();f.publish(&mut m);f.detach(&mut m);
 attr(&f.target().join("a"),b"different xattr");
 assert!(f.remove(&mut m,||Ok(())).is_err());f.assert_remaining();assert!(f.source().join("hardlink").exists());
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn extra_unseen_child_after_preflight_remains_and_is_never_deleted(){
 let f=Fixture::new();let mut m=f.capture();f.publish(&mut m);f.detach(&mut m);
 let mut calls=0;
 assert!(f.remove(&mut m,||{calls+=1;if calls==2{fs::write(f.source().join("new-unseen"),b"independent").unwrap();}Ok(())}).is_err());
 f.assert_remaining();assert_eq!(fs::read(f.source().join("new-unseen")).unwrap(),b"independent");assert!(f.source().join("a").exists());
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn extra_child_after_first_removal_retains_remaining_recovery(){
 let f=Fixture::new();let mut m=f.capture();f.publish(&mut m);f.detach(&mut m);
 let mut created=false;
 assert!(f.remove(&mut m,||{
    if !created&&!f.source().join("a").exists(){fs::write(f.source().join("new-unseen"),b"independent").unwrap();created=true;}Ok(())
 }).is_err());assert!(created);f.assert_remaining();
 assert_eq!(fs::read(f.source().join("new-unseen")).unwrap(),b"independent");assert!(f.source().join("dir/日本語 name").exists());
 assert_eq!(fs::read(f.target().join("a")).unwrap(),b"exact a");
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn hardlink_topology_mismatch_and_unknown_special_refused_before_mutation(){
 let f=Fixture::new();
 let s=f.dst.join("stage/payload/hardlink");fs::remove_file(&s).unwrap();copy(&f.src.join("files/owned/a"),&s);
 times_like(&f.src.join("files/owned"),&f.dst.join("stage/payload"));
 let err=Manifest::capture(&f.files(),OsStr::new("owned"),&f.stage(),OsStr::new("payload")).err().unwrap();
 assert!(err.contains("hardlink topology"),"{err}");
 assert!(f.src.join("files/owned/a").exists());
 let g=Fixture::new();let source=g.src.join("files/owned/fifo");let dest=g.dst.join("stage/payload/fifo");
 for p in [&source,&dest]{let p=CString::new(p.as_os_str().as_bytes()).unwrap();assert_eq!(unsafe{libc::mkfifo(p.as_ptr(),0o600)},0);}
 times_like(&g.src.join("files/owned"),&g.dst.join("stage/payload"));
 let err=Manifest::capture(&g.files(),OsStr::new("owned"),&g.stage(),OsStr::new("payload")).err().unwrap();
 assert!(err.contains("special object"),"{err}");assert!(source.exists()&&dest.exists());
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn symlink_target_change_refused_without_following(){
 let f=Fixture::new();let p=f.dst.join("stage/payload/symlink");fs::remove_file(&p).unwrap();symlink("another",&p).unwrap();
 times_like(&f.src.join("files/owned/symlink"),&p);times_like(&f.src.join("files/owned"),&f.dst.join("stage/payload"));
 let err=Manifest::capture(&f.files(),OsStr::new("owned"),&f.stage(),OsStr::new("payload")).err().unwrap();
 assert!(err.contains("symlink target differs"),"{err}");
 assert_eq!(fs::read_link(f.src.join("files/owned/symlink")).unwrap(),Path::new("missing"));
}

#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn same_length_mtime_bytes_and_full_xattr_mismatch_rejected_by_stream_comparator(){
 let f=Fixture::new();let source=f.src.join("files/owned/a");let target=f.dst.join("stage/payload/a");
 fs::write(&target,b"other a").unwrap();times_like(&source,&target);
 let err=Manifest::capture(&f.files(),OsStr::new("owned"),&f.stage(),OsStr::new("payload")).err().unwrap();
 assert!(err.contains("file bytes differ"),"{err}");
 fs::write(&target,b"exact a").unwrap();times_like(&source,&target);attr(&target,b"different xattr");
 let err=Manifest::capture(&f.files(),OsStr::new("owned"),&f.stage(),OsStr::new("payload")).err().unwrap();
 assert!(err.contains("attribute or ACL value differs"),"{err}");assert_eq!(fs::read(&source).unwrap(),b"exact a");
}
#[test]
#[ignore = "requires real private distinct mounts; use cross-mount qualification runner"]
fn pre_copy_metadata_witness_refuses_descendant_change_even_if_copy_matches_new_bytes(){
 use super::cross_mount_verify::metadata_snapshot;
 let f=Fixture::new();let source=f.files();
 let before=metadata_snapshot(&source,OsStr::new("owned")).unwrap();
 assert_eq!(before,f.capture().source_metadata_receipt());
 let src=f.src.join("files/owned/dir/日本語 name");let dst=f.dst.join("stage/payload/dir/日本語 name");
 fs::write(&src,b"changed before cp read").unwrap();fs::write(&dst,b"changed before cp read").unwrap();times_like(&src,&dst);
 let m=f.capture();assert_ne!(before,m.source_metadata_receipt());
 assert_eq!(metadata_snapshot(&source,OsStr::new("owned")).unwrap(),m.source_metadata_receipt());
}
