// Local MIT-owned staged destination worker for reviewed retained folder copy.
// Derived from MyFM exact held Stage (5159b521), not from provider SDK code.
// No network, grant, source path or generic remote action. Caller-selected
// destination is pinned by exact inode/mount; all source identity is evidence.
use crate::{delete::{open_child, held_path},drop_ingress::{VirtualDestination,virtual_mount_id}};
use serde_json::{Value,json};
use std::{ffi::{CString,OsStr,OsString},fs::{self,File},io::{self,Read,Seek,Write},os::{fd::{AsRawFd,FromRawFd},unix::{ffi::{OsStrExt,OsStringExt},fs::MetadataExt}},path::PathBuf};
use sha2::{Digest,Sha256};
const BLOCK:usize=262144;
type Result<T>=std::result::Result<T,String>;
fn ioerr(e:io::Error)->String{e.to_string()}
fn id(s:&str)->bool{!s.is_empty()&&s.len()<=128&&s.bytes().all(|b|b.is_ascii_alphanumeric()||b==b'-'||b==b'_')}
fn hex(s:&str,n:usize)->bool{s.len()==n&&s.bytes().all(|b|b.is_ascii_digit()||(b'a'..=b'f').contains(&b))}
fn filename(name:&OsStr)->bool{let n=name.as_bytes();!n.is_empty()&&n.len()<=255&&n!=b"."&&n!=b".."&&!n.iter().any(|b|*b==b'/'||*b==b'\\'||b.is_ascii_control())}
fn same(a:&fs::Metadata,b:&fs::Metadata)->bool{
    (a.dev(),a.ino(),a.mode()&libc::S_IFMT)==(b.dev(),b.ino(),b.mode()&libc::S_IFMT)
}
fn stamp(m:&fs::Metadata)->(u64,u64,u32,u64,i64,i64,i64,i64){
    (m.dev(),m.ino(),m.mode(),m.size(),m.mtime(),m.mtime_nsec(),m.ctime(),m.ctime_nsec())
}
fn content_stamp(m:&fs::Metadata)->(u64,u64,u32,u64,i64,i64){
    (m.dev(),m.ino(),m.mode(),m.size(),m.mtime(),m.mtime_nsec())
}
fn sync_dir(fd:&File)->Result<()>{File::open(held_path(fd)).and_then(|x|x.sync_all()).map_err(ioerr)}
struct Stage<'a>{
    destination:&'a VirtualDestination,
    root_name:OsString,root:File,file:File,payload_present:bool,
    retain:bool,journal:Option<(u64,u64)>,
}
impl<'a> Stage<'a>{
    fn create(destination:&'a VirtualDestination)->Result<Self>{
        destination.check()?;
        let pattern=held_path(&destination.handle).join(".myfm-linked-XXXXXX");
        let mut bytes=CString::new(pattern.as_os_str().as_bytes()).map_err(|_|"Invalid stage name")?.into_bytes_with_nul();
        if unsafe{libc::mkdtemp(bytes.as_mut_ptr().cast())}.is_null(){return Err(ioerr(io::Error::last_os_error()))}
        bytes.pop();
        let root_name=PathBuf::from(OsString::from_vec(bytes)).file_name().ok_or("Invalid private stage")?.to_os_string();
        let root=open_child(&destination.handle,&root_name)?;
        let m=root.metadata().map_err(ioerr)?;
        if !m.is_dir()||m.uid()!=unsafe{libc::geteuid()}||m.mode()&0o077!=0{return Err("Private stage ownership uncertain; retained".into())}
        let raw=unsafe{libc::openat(root.as_raw_fd(),c"payload.part".as_ptr(),libc::O_CREAT|libc::O_EXCL|libc::O_RDWR|libc::O_NOFOLLOW|libc::O_CLOEXEC,0o600)};
        if raw<0{return Err(format!("Private stage retained: {}",io::Error::last_os_error()))}
        let stage=Self{destination,root_name,root,file:unsafe{File::from_raw_fd(raw)},payload_present:true,retain:false,journal:None};
        stage.check()?;Ok(stage)
    }
    fn original_identity(&self)->Result<Value>{
        self.check()?;
        let root=self.root.metadata().map_err(ioerr)?;let payload=self.file.metadata().map_err(ioerr)?;
        fn held(m:&fs::Metadata,mount:u64)->Value{json!({"dev":m.dev().to_string(),"ino":m.ino().to_string(),
            "mode":m.mode().to_string(),"uid":m.uid().to_string(),"mount":mount.to_string()})}
        Ok(json!({"name":self.root_name.to_str().ok_or("Invalid private stage name")?,
            "root":held(&root,virtual_mount_id(&self.root)?),"payload":held(&payload,virtual_mount_id(&self.file)?)}))
    }
    fn owned_root(&self)->Result<()>{
        let m=self.root.metadata().map_err(ioerr)?;
        let n=open_child(&self.destination.handle,&self.root_name)?.metadata().map_err(ioerr)?;
        if !m.is_dir()||m.uid()!=unsafe{libc::geteuid()}||m.mode()&0o077!=0||!same(&m,&n){return Err("Private stage changed; retained".into())}Ok(())
    }
    fn check(&self)->Result<()>{
        self.destination.check()?;self.owned_root()?;
        let n=open_child(&self.root,OsStr::new("payload.part"))?.metadata().map_err(ioerr)?;
        if !n.is_file()||!same(&n,&self.file.metadata().map_err(ioerr)?){return Err("Private payload changed; retained".into())}Ok(())
    }
    fn verify(&mut self,size:u64,expected:&str,cancelled:&mut impl FnMut()->bool)->Result<fs::Metadata>{
        self.check()?;
        // Every admitted block was synced before its ACK; zero-length
        // payload is synced at Begin. Readback proves the final exact bytes.
        let before=self.file.metadata().map_err(ioerr)?;
        if before.size()!=size{return Err("Local staged size changed".into())}
        self.file.rewind().map_err(ioerr)?;
        let mut hash=Sha256::new();let mut buf=[0u8;65536];let mut n=0u64;
        loop{if cancelled(){return Err("Copy cancelled".into())}let got=self.file.read(&mut buf).map_err(ioerr)?;if got==0{break}
            n=n.checked_add(got as u64).ok_or("Local staged size overflow")?;
            if n>size{return Err("Local staged size changed".into())}
            hash.update(&buf[..got]);
        }
        let after=self.file.metadata().map_err(ioerr)?;
        if n!=size||format!("{:x}",hash.finalize())!=expected||stamp(&before)!=stamp(&after){return Err("Local staged digest/identity changed".into())}
        self.check()?;Ok(after)
    }
    // Bound journal publication to the existing held private stage. Atomic
    // replace exchanges the exact previous journal; an unexpected inode is
    // retained rather than deleting an unowned replacement.
    fn persist(&mut self,value:&Value)->Result<()>{
        self.destination.check()?;self.owned_root()?;self.retain=true;
        let bytes=serde_json::to_vec(value).map_err(|_|"Invalid linked stage journal")?;
        if bytes.len()>65536{return Err("Linked stage journal bound".into())}
        let raw=unsafe{libc::openat(self.root.as_raw_fd(),c"journal.next".as_ptr(),libc::O_CREAT|libc::O_EXCL|libc::O_WRONLY|libc::O_NOFOLLOW|libc::O_CLOEXEC,0o600)};
        if raw<0{return Err("Linked stage journal retained".into())}
        let mut next=unsafe{File::from_raw_fd(raw)};next.write_all(&bytes).map_err(ioerr)?;next.sync_all().map_err(ioerr)?;
        let next_meta=next.metadata().map_err(ioerr)?;let next_id=(next_meta.dev(),next_meta.ino());
        if let Some(expected)=self.journal{
            let old=open_child(&self.root,OsStr::new("journal.json"))?.metadata().map_err(ioerr)?;
            if !old.is_file()||(old.dev(),old.ino())!=expected{return Err("Linked previous journal changed; retain evidence".into())}
            if unsafe{libc::renameat2(self.root.as_raw_fd(),c"journal.next".as_ptr(),self.root.as_raw_fd(),c"journal.json".as_ptr(),libc::RENAME_EXCHANGE)}!=0{return Err("Linked journal exchange uncertain".into())}
            let exchanged=open_child(&self.root,OsStr::new("journal.next"))?.metadata().map_err(ioerr)?;
            if !exchanged.is_file()||(exchanged.dev(),exchanged.ino())!=expected{return Err("Linked exchanged journal changed; retain evidence".into())}
            if unsafe{libc::unlinkat(self.root.as_raw_fd(),c"journal.next".as_ptr(),0)}!=0{return Err("Linked old journal cleanup uncertain".into())}
        }else if unsafe{libc::renameat2(self.root.as_raw_fd(),c"journal.next".as_ptr(),self.root.as_raw_fd(),c"journal.json".as_ptr(),libc::RENAME_NOREPLACE)}!=0{return Err("Linked initial journal publication uncertain".into())}
        let visible=open_child(&self.root,OsStr::new("journal.json"))?.metadata().map_err(ioerr)?;
        if !visible.is_file()||(visible.dev(),visible.ino())!=next_id{return Err("Linked journal publication changed".into())}
        sync_dir(&self.root)?;self.journal=Some(next_id);self.owned_root()?;Ok(())
    }
    fn settle_journal(&mut self)->Result<()>{
        self.destination.check()?;self.owned_root()?;
        let expected=self.journal.ok_or("Linked journal absent")?;
        let visible=open_child(&self.root,OsStr::new("journal.json"))?.metadata().map_err(ioerr)?;
        if !visible.is_file()||(visible.dev(),visible.ino())!=expected{return Err("Linked journal changed; retain evidence".into())}
        if unsafe{libc::unlinkat(self.root.as_raw_fd(),c"journal.json".as_ptr(),0)}!=0{return Err("Linked journal cleanup uncertain".into())}
        sync_dir(&self.root)?;self.journal=None;self.retain=false;Ok(())
    }
    fn publish(&mut self,name:&OsStr,expected:&fs::Metadata)->Result<()>{self.publish_with_link(name,expected,true)}
    // Production tries the actual hard-link primitive first. Owned tests
    // may exercise the same real no-replace rename branch directly; no fake
    // unsupported syscall result and no externally selectable product mode.
    fn publish_with_link(&mut self,name:&OsStr,expected:&fs::Metadata,link_first:bool)->Result<()>{
        self.check()?;
        if stamp(&self.file.metadata().map_err(ioerr)?)!=stamp(expected){self.retain=true;return Err("Staged file changed before publication".into())}
        let name_c=CString::new(name.as_bytes()).map_err(|_|"Invalid destination name")?;
        let fd=CString::new(held_path(&self.file).as_os_str().as_bytes()).map_err(|_|"Invalid descriptor")?;
        let linked=link_first&&unsafe{libc::linkat(libc::AT_FDCWD,fd.as_ptr(),self.destination.handle.as_raw_fd(),name_c.as_ptr(),libc::AT_SYMLINK_FOLLOW)}==0;
        if !linked{
            if link_first{let err=io::Error::last_os_error();
                if !matches!(err.raw_os_error(),Some(libc::EPERM|libc::EOPNOTSUPP|libc::ENOSYS|libc::EINVAL|libc::EXDEV)){return Err(ioerr(err))}}
            self.check()?;
            if stamp(&self.file.metadata().map_err(ioerr)?)!=stamp(expected){self.retain=true;return Err("Staged file changed before publication".into())}
            if unsafe{libc::renameat2(self.root.as_raw_fd(),c"payload.part".as_ptr(),self.destination.handle.as_raw_fd(),name_c.as_ptr(),libc::RENAME_NOREPLACE)}!=0{return Err(ioerr(io::Error::last_os_error()))}
            self.payload_present=false;
        }
        // Publication may be visible after an uncertain error; do not replay
        // or delete any final name. Preserve the private recovery link.
        self.retain=true;
        self.destination.check()?;
        let held=self.file.metadata().map_err(ioerr)?;
        let visible=open_child(&self.destination.handle,name)?.metadata().map_err(ioerr)?;
        if !visible.is_file()||content_stamp(&held)!=content_stamp(expected)||stamp(&visible)!=stamp(&held){
            return Err("Destination publication unconfirmed; check destination and recovery".into())
        }
        sync_dir(&self.destination.handle)?;
        self.destination.check()?;
        if !open_child(&self.destination.handle,name)?.metadata().is_ok_and(|m|stamp(&m)==stamp(&held)){
            return Err("Destination changed after publication; check destination and recovery".into())
        }
        self.retain=false;Ok(())
    }
}
impl Drop for Stage<'_>{
    fn drop(&mut self){
        if self.retain||self.journal.is_some()||self.owned_root().is_err(){return}
        if self.payload_present{
            let current=open_child(&self.root,OsStr::new("payload.part")).and_then(|f|f.metadata().map_err(ioerr));
            if !current.is_ok_and(|m|self.file.metadata().is_ok_and(|f|same(&m,&f))){return}
            if unsafe{libc::unlinkat(self.root.as_raw_fd(),c"payload.part".as_ptr(),0)}!=0{return}
        }
        if self.owned_root().is_ok(){if let Ok(n)=CString::new(self.root_name.as_bytes()){
            unsafe{libc::unlinkat(self.destination.handle.as_raw_fd(),n.as_ptr(),libc::AT_REMOVEDIR)};
        }}
    }
}
fn shape<'a>(v:&'a Value,fields:&[&str])->Result<&'a serde_json::Map<String,Value>>{
    let o=v.as_object().ok_or("Invalid linked stage object")?;
    if o.len()!=fields.len()||fields.iter().any(|x|!o.contains_key(*x)){return Err("Invalid linked stage fields".into())}Ok(o)
}
fn text(v:&Value)->Result<&str>{v.as_str().ok_or("Invalid linked stage string".into())}
fn num(v:&Value)->Result<u64>{v.as_u64().ok_or("Invalid linked stage integer".into())}
fn receipt_num(v:&Value)->Result<u64>{let s=text(v)?;let n=s.parse::<u64>().map_err(|_|"Invalid linked directory receipt")?;if n.to_string()!=s{return Err("Invalid linked directory receipt".into())}Ok(n)}
fn frame(input:&mut impl Read)->Result<Option<(Value,Vec<u8>)>>{
    let mut prefix=[0u8;4];match input.read(&mut prefix[..1]).map_err(ioerr)?{0=>return Ok(None),1=>{},_=>unreachable!()}
    input.read_exact(&mut prefix[1..]).map_err(ioerr)?;let n=u32::from_be_bytes(prefix)as usize;if !(1..=65536).contains(&n){return Err("Linked local stage header bound".into())}
    let mut header=vec![0;n];input.read_exact(&mut header).map_err(ioerr)?;input.read_exact(&mut prefix).map_err(ioerr)?;
    let raw=u32::from_be_bytes(prefix)as usize;if raw>BLOCK{return Err("Linked local stage block bound".into())}
    let mut bytes=vec![0;raw];input.read_exact(&mut bytes).map_err(ioerr)?;
    Ok(Some((serde_json::from_slice(&header).map_err(|_|"Invalid linked local stage frame")?,bytes)))
}
fn send(output:&mut impl Write,v:Value)->Result<()>{let bytes=serde_json::to_vec(&v).map_err(|_|"Invalid linked stage receipt")?;if bytes.len()>65536{return Err("Linked stage receipt bound".into())}
    output.write_all(&(bytes.len()as u32).to_be_bytes()).and_then(|_|output.write_all(&bytes)).and_then(|_|output.write_all(&0u32.to_be_bytes())).and_then(|_|output.flush()).map_err(ioerr)}
fn validate_identity(v:&Value)->Result<u64>{
    shape(v,&["selection","session","original_operation","guard","item","token","version","size"])?;
    for key in ["session","item","token","version"]{if !id(text(&v[key])?){return Err("Invalid original copy identity".into())}}
    let sel=&v["selection"];shape(sel,&["resource","public_key","descriptor"])?;let resource=&sel["resource"];shape(resource,&["app_id","resource_id"])?;
    let d=&sel["descriptor"];shape(d,&["version","export_id","export_revision","protocol","host_account","host_device","resource_public_key","root","state"])?;
    if resource["app_id"]!="centeral.shared-folders"||text(&resource["resource_id"])?.is_empty()||text(&resource["resource_id"])?.len()>1024||d["version"]!=1||!id(text(&d["export_id"])?)||num(&d["export_revision"])?==0||d["protocol"]!="centeral.live-folder.v1"||d["root"]!="root"||d["state"]!="active"||!hex(text(&d["host_account"])?,64)||!hex(text(&d["host_device"])?,64)||!hex(text(&sel["public_key"])?,64)||sel["public_key"]!=d["resource_public_key"]{return Err("Invalid selected copy export".into())}
    let op=&v["original_operation"];shape(op,&["namespace","sequence"])?;if !hex(text(&op["namespace"])?,32)||num(&op["sequence"])?==0{return Err("Invalid original copy operation".into())}
    let guard=&v["guard"];shape(guard,&["write","registration","operation"])?;let w=&guard["write"];shape(w,&["provider_generation","local_policy_revision","expected_account","expected_local_device","session_id","session_created_at","expected_peer_device","expected_protocol","expected_initiated_by_local","peer_transport_generation"])?;
    let r=&guard["registration"];shape(r,&["account_public_key","provider_instance","app","registration_revision"])?;let app=&r["app"];shape(app,&["id","display_name","protocols"])?;
    if guard["operation"]!=*op||!hex(text(&w["provider_generation"])?,32)||!w["local_policy_revision"].is_null()||w["expected_account"]!=d["host_account"]||!hex(text(&w["expected_local_device"])?,64)||w["session_id"]!=v["session"]||num(&w["session_created_at"])?==0||w["expected_peer_device"]!=d["host_device"]||w["expected_protocol"]!=d["protocol"]||w["expected_initiated_by_local"]!=true||num(&w["peer_transport_generation"])?==0||r["account_public_key"]!=d["host_account"]||!hex(text(&r["provider_instance"])?,32)||text(&r["registration_revision"])?.is_empty()||text(&r["registration_revision"])?.len()>256||app["id"]!="centeral.shared-folders"||!app["protocols"].as_array().is_some_and(|p|p.iter().any(|x|x=="centeral.live-folder.v1")){return Err("Original copy guard changed".into())}
    let size=num(&v["size"])?;if size>i64::MAX as u64{return Err("Invalid linked copy size".into())}Ok(size)
}
fn file_version(m:&fs::Metadata)->Value{json!({"dev":m.dev().to_string(),"ino":m.ino().to_string(),
    "mode":m.mode().to_string(),"size":m.size().to_string(),"mtime":m.mtime().to_string(),"mtime_nsec":m.mtime_nsec().to_string(),
    "ctime":m.ctime().to_string(),"ctime_nsec":m.ctime_nsec().to_string()})}
// Retain the original local destination and held stage/payload identity before
// any publication. A crash after link/rename but before the committed record
// stays publishing debt; a same-name replacement is not cleanup authority.
fn journal(identity:&Value,destination:&Value,local_stage:&Value,name:&str,offset:u64,phase:&str,
    sha:Option<&str>,version:Option<&fs::Metadata>,publication:Option<&str>)->Value{
    json!({"version":2,"identity":identity,"destination":destination,"local_stage":local_stage,"selected_name":name,
        "durable_offset":offset,"phase":phase,"sha256":sha,"payload_version":version.map(file_version),"publication":publication})
}
// Exact local staged copy worker. CLI caller supplies an explicit pinned local
// destination and selected filename; source names are never authority. On any
// lost acknowledgement the retained journal distinguishes partial vs committed.
pub(super) fn run(input:&mut impl Read,output:&mut impl Write)->Result<()>{
    let (initial,raw)=frame(input)?.ok_or("Linked destination selection absent")?;shape(&initial,&["kind","destination","name"])?;if initial["kind"]!="init"||!raw.is_empty(){return Err("Invalid linked destination selection".into())}
    let d=&initial["destination"];shape(d,&["path","dev","ino","mode","mount"])?;let path=PathBuf::from(text(&d["path"])?);let mode=u32::try_from(receipt_num(&d["mode"])?).map_err(|_|"Invalid linked destination mode")?;
    let dest=VirtualDestination::pin_linked(&path,(receipt_num(&d["dev"])?,receipt_num(&d["ino"])?,mode),receipt_num(&d["mount"])?)?;
    let name=text(&initial["name"])?;if !filename(OsStr::new(name)){return Err("Invalid selected linked filename".into())}
    let c=CString::new(name).map_err(|_|"Invalid linked filename")?;let mut existing:libc::stat=unsafe{std::mem::zeroed()};
    if unsafe{libc::fstatat(dest.handle.as_raw_fd(),c.as_ptr(),&mut existing,libc::AT_SYMLINK_NOFOLLOW)}==0{return Err("Destination already exists".into())}if io::Error::last_os_error().raw_os_error()!=Some(libc::ENOENT){return Err("Cannot confirm destination absence".into())}
    let mut stage=Stage::create(&dest)?;let local_stage=stage.original_identity()?;
    if local_stage["root"]["mount"]!=d["mount"]||local_stage["payload"]["mount"]!=d["mount"]{
        return Err("Private linked stage mount changed".into())
    }
    send(output,json!({"kind":"ready"}))?;
    let (begin,raw)=frame(input)?.ok_or("Linked source descriptor absent")?;shape(&begin,&["kind","identity"])?;if begin["kind"]!="begin"||!raw.is_empty(){return Err("Invalid linked source descriptor".into())}
    let identity=&begin["identity"];let size=validate_identity(identity)?;
    if size==0{stage.file.sync_all().map_err(ioerr)?;}
    stage.persist(&journal(identity,d,&local_stage,name,0,"receiving",None,None,None))?;sync_dir(&dest.handle)?;send(output,json!({"kind":"begun"}))?;
    let mut offset=0u64;let mut digest=Sha256::new();let mut committed=false;
    loop{let Some((request,raw))=frame(input)? else{return Err(if committed{"Local destination committed; source cleanup unobserved, retain journal"}else{"Linked destination partial retained"}.into())};
        match text(&request["kind"])?{
            "block"=>{shape(&request,&["kind","offset","length"])?;if committed||num(&request["offset"])?!=offset||raw.is_empty()||num(&request["length"])?!=raw.len()as u64||raw.len()as u64>size-offset{return Err("Linked destination block changed".into())}
                stage.check()?;stage.file.write_all(&raw).map_err(ioerr)?;stage.file.sync_all().map_err(ioerr)?;offset+=raw.len()as u64;digest.update(&raw);
                stage.persist(&journal(identity,d,&local_stage,name,offset,"receiving",None,None,None))?;send(output,json!({"kind":"stored","offset":offset}))?;},
            "commit"=>{shape(&request,&["kind","sha256","size","eof"])?;let sha=text(&request["sha256"])?;if committed||!raw.is_empty()||offset!=size||num(&request["size"])?!=size||request["eof"]!=true||!hex(sha,64)||format!("{:x}",digest.clone().finalize())!=sha{return Err("Linked destination completion differs".into())}
                // Durable local publication precedes the source Finish ACK.
                let expected=stage.verify(size,sha,&mut ||false)?;stage.persist(&journal(identity,d,&local_stage,name,offset,"publishing",Some(sha),Some(&expected),None))?;
                stage.publish(OsStr::new(name),&expected)?;stage.retain=true;
                let visible=stage.file.metadata().map_err(ioerr)?;let publication=if stage.payload_present{"hard_link"}else{"rename_no_replace"};
                stage.persist(&journal(identity,d,&local_stage,name,offset,"committed",Some(sha),Some(&visible),Some(publication)))?;
                committed=true;send(output,json!({"kind":"committed","size":size,"sha256":sha}))?;},
            "settle"=>{shape(&request,&["kind","source_cleanup_confirmed"])?;if !committed||!raw.is_empty()||!request["source_cleanup_confirmed"].is_boolean(){return Err("Invalid linked destination settlement".into())}
                if request["source_cleanup_confirmed"]==true{stage.settle_journal()?;send(output,json!({"kind":"settled","local_committed":true,"source_cleanup_confirmed":true}))?;}
                else{send(output,json!({"kind":"settled","local_committed":true,"source_cleanup_confirmed":false}))?;}return Ok(());},
            _=>return Err("Invalid linked local stage control".into()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{path::Path,process::Command};

    fn fixture()->PathBuf{
        let parent=std::env::current_dir().unwrap().join(".tmp");fs::create_dir_all(&parent).unwrap();
        let pattern=CString::new(parent.join("linked-stage-crash-XXXXXX").as_os_str().as_bytes()).unwrap();
        let mut bytes=pattern.into_bytes_with_nul();assert!(!unsafe{libc::mkdtemp(bytes.as_mut_ptr().cast())}.is_null());bytes.pop();
        let path=PathBuf::from(OsString::from_vec(bytes));fs::write(path.join("owned-marker"),b"myfm-linked-stage-owned-v2").unwrap();path
    }
    struct Cleanup(PathBuf);
    impl Drop for Cleanup {fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}
    fn destination(path:&Path)->(VirtualDestination,Value){
        let file=File::open(path).unwrap();let m=file.metadata().unwrap();let mount=virtual_mount_id(&file).unwrap();
        let receipt=json!({"path":path,"dev":m.dev().to_string(),"ino":m.ino().to_string(),"mode":m.mode().to_string(),"mount":mount.to_string()});
        (VirtualDestination::pin_linked(path,(m.dev(),m.ino(),m.mode()),mount).unwrap(),receipt)
    }
    fn bytes()->Vec<u8>{(0..70001).map(|i|(i%251)as u8).collect()}
    fn sha(bytes:&[u8])->String{format!("{:x}",Sha256::digest(bytes))}
    fn source()->Value{
        let account="a".repeat(64);let peer="b".repeat(64);let key="c".repeat(64);let operation=json!({"namespace":"1".repeat(32),"sequence":1});
        json!({"selection":{"resource":{"app_id":"centeral.shared-folders","resource_id":"owned-root"},"public_key":key,
            "descriptor":{"version":1,"export_id":"owned-export","export_revision":1,"protocol":"centeral.live-folder.v1","host_account":account,"host_device":peer,"resource_public_key":key,"root":"root","state":"active"}},
            "session":"owned-session","original_operation":operation,"guard":{"operation":operation,
            "write":{"provider_generation":"2".repeat(32),"local_policy_revision":null,"expected_account":account,"expected_local_device":"d".repeat(64),"session_id":"owned-session","session_created_at":1,"expected_peer_device":peer,"expected_protocol":"centeral.live-folder.v1","expected_initiated_by_local":true,"peer_transport_generation":1},
            "registration":{"account_public_key":account,"provider_instance":"3".repeat(32),"app":{"id":"centeral.shared-folders","display_name":"Shared folders","protocols":["centeral.live-folder.v1"]},"registration_revision":"owned-revision"}},
            "item":"owned-item","token":"owned-token","version":"owned-version","size":70001})
    }
    #[test]
    #[ignore="owned subprocess simulates process death after actual local publication"]
    fn owned_crash_child(){
        let base=PathBuf::from(std::env::var_os("MYFM_OWNED_LINKED_STAGE_CHILD").expect("owned fixture path"));
        let parent=std::env::current_dir().unwrap().join(".tmp");assert_eq!(base.parent(),Some(parent.as_path()));
        assert!(base.file_name().unwrap().to_string_lossy().starts_with("linked-stage-crash-"));
        assert_eq!(fs::read(base.join("owned-marker")).unwrap(),b"myfm-linked-stage-owned-v2");
        let mode=std::env::var("MYFM_OWNED_LINKED_STAGE_CRASH").unwrap();assert!(matches!(mode.as_str(),"publishing-rename"|"committed-link"));
        let path=base.join("destination");let (dest,receipt)=destination(&path);let data=bytes();let digest=sha(&data);let source=source();assert_eq!(validate_identity(&source).unwrap(),data.len()as u64);
        let mut stage=Stage::create(&dest).unwrap();let local=stage.original_identity().unwrap();let name="owned-copy.bin";
        stage.persist(&journal(&source,&receipt,&local,name,0,"receiving",None,None,None)).unwrap();sync_dir(&dest.handle).unwrap();
        stage.file.write_all(&data).unwrap();stage.file.sync_all().unwrap();stage.persist(&journal(&source,&receipt,&local,name,data.len()as u64,"receiving",None,None,None)).unwrap();
        let version=stage.verify(data.len()as u64,&digest,&mut ||false).unwrap();
        stage.persist(&journal(&source,&receipt,&local,name,data.len()as u64,"publishing",Some(&digest),Some(&version),None)).unwrap();
        // Both actual standard primitives operate on the same owned
        // destination. No fake unsupported error or staged target substitution.
        stage.publish_with_link(OsStr::new(name),&version,mode=="committed-link").unwrap();stage.retain=true;
        if mode=="committed-link"{let actual=stage.file.metadata().unwrap();let primitive=if stage.payload_present{"hard_link"}else{"rename_no_replace"};
            stage.persist(&journal(&source,&receipt,&local,name,data.len()as u64,"committed",Some(&digest),Some(&actual),Some(primitive))).unwrap();}
        // Actual process exit without destructors, not a simulated return/Drop.
        std::process::exit(73);
    }
    #[test]
    fn original_local_identity_survives_actual_publication_crash(){
        for mode in ["publishing-rename","committed-link"]{
            let base=fixture();let _cleanup=Cleanup(base.clone());let dest=base.join("destination");fs::create_dir(&dest).unwrap();
            let status=Command::new(std::env::current_exe().unwrap()).args(["--exact","linked_copy_stage::tests::owned_crash_child","--ignored","--nocapture"])
                .env("MYFM_OWNED_LINKED_STAGE_CHILD",&base).env("MYFM_OWNED_LINKED_STAGE_CRASH",mode).status().unwrap();assert_eq!(status.code(),Some(73));
            let target=dest.join("owned-copy.bin");let actual=fs::read(&target).unwrap();assert_eq!(actual,bytes());let m=target.metadata().unwrap();
            let stage=fs::read_dir(&dest).unwrap().filter_map(|x|x.ok()).find(|x|x.file_name().to_string_lossy().starts_with(".myfm-linked-")).unwrap().path();
            let saved:Value=serde_json::from_slice(&fs::read(stage.join("journal.json")).unwrap()).unwrap();assert_eq!(saved["version"],2);assert_eq!(saved["identity"],source());
            let (_,expected_destination)=destination(&dest);assert_eq!(saved["destination"],expected_destination);assert_eq!(saved["local_stage"]["name"],stage.file_name().unwrap().to_str().unwrap());
            assert_eq!(saved["local_stage"]["root"]["ino"],stage.metadata().unwrap().ino().to_string());assert_eq!(saved["local_stage"]["payload"]["dev"],m.dev().to_string());assert_eq!(saved["local_stage"]["payload"]["ino"],m.ino().to_string());
            assert_eq!(saved["sha256"],sha(&actual));assert_eq!(saved["payload_version"]["ino"],m.ino().to_string());
            if mode=="publishing-rename"{assert_eq!(saved["phase"],"publishing");assert!(saved["publication"].is_null());assert!(!stage.join("payload.part").exists());}
            else{assert_eq!(saved["phase"],"committed");assert!(matches!(saved["publication"].as_str(),Some("hard_link"|"rename_no_replace")));}
            // Deliberate same-name replacement retains separate inode and
            // original journal evidence. No automatic recovery or deletion.
            let original=dest.join("original-owned-copy");fs::rename(&target,&original).unwrap();fs::write(&target,b"foreign replacement").unwrap();
            assert_ne!(saved["local_stage"]["payload"]["ino"],target.metadata().unwrap().ino().to_string());assert_eq!(fs::read(&target).unwrap(),b"foreign replacement");assert_eq!(fs::read(&original).unwrap(),actual);assert!(stage.join("journal.json").is_file());
        }
    }
}
