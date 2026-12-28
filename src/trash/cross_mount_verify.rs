//! Private qualification candidate for checked cross-mount Move. This
//! module is NOT a transfer transaction, does not create a .trashinfo,
//! and is not yet wired into MyFM. Caller owns source pair and recovery.
//! Linux same-UID concurrent writers are not atomically locked across
//! mounts; detected changes stop cleanup and retain remaining recovery.
use sha2::{Digest,Sha256};
use std::{collections::HashMap, ffi::{CStr,CString,OsStr,OsString}, fs::{self,File,Metadata,OpenOptions},
    io::{self,Read}, os::{fd::{AsRawFd,IntoRawFd},unix::{ffi::{OsStrExt,OsStringExt},fs::{MetadataExt,OpenOptionsExt}}}};
use crate::delete::{open_child,held_path};
use super::mount_id;

type Result<T>=std::result::Result<T,String>;
const BUFFER:usize=128*1024;
const ROOT:u32=u32::MAX;
fn ioerr(e:io::Error)->String{e.to_string()}
fn frame(h:&mut Sha256,bytes:&[u8]){h.update((bytes.len() as u64).to_le_bytes());h.update(bytes);}
fn alloc(n:usize)->Result<Vec<u8>>{let mut b=Vec::new();b.try_reserve_exact(n).map_err(|_|"Cannot allocate cross-mount verification buffer")?;b.resize(n,0);Ok(b)}

#[derive(Clone,Copy,Debug,PartialEq,Eq)]
struct Stamp{
    dev:u64,ino:u64,size:u64,nlink:u64,ctime:i64,mtime:i64,
    ctime_ns:i64,mtime_ns:i64,mode:u32,uid:u32,gid:u32,
}
impl Stamp{
    fn read(f:&File)->Result<Self>{Ok(Self::from(&f.metadata().map_err(ioerr)?))}
    fn from(m:&Metadata)->Self{Self{dev:m.dev(),ino:m.ino(),size:m.size(),nlink:m.nlink(),ctime:m.ctime(),mtime:m.mtime(),ctime_ns:m.ctime_nsec(),mtime_ns:m.mtime_nsec(),mode:m.mode(),uid:m.uid(),gid:m.gid()}}
    fn kind(self)->u32{self.mode&libc::S_IFMT}
    fn directory(self)->bool{self.kind()==libc::S_IFDIR}
    fn regular(self)->bool{self.kind()==libc::S_IFREG}
    fn symlink(self)->bool{self.kind()==libc::S_IFLNK}
    fn supported(self)->bool{self.directory()||self.regular()||self.symlink()}
    fn key(self)->(u64,u64){(self.dev,self.ino)}
    fn portable(self,other:Self)->bool{
        self.mode==other.mode&&self.uid==other.uid&&self.gid==other.gid&&self.mtime==other.mtime&&self.mtime_ns==other.mtime_ns&&
        (self.directory()||self.size==other.size)
    }
    fn detached(self,other:Self)->bool{
        self.key()==other.key()&&self.size==other.size&&self.nlink==other.nlink&&self.portable(other)
    }
    fn after_unlink(self,other:Self)->bool{
        self.key()==other.key()&&self.portable(other)&&self.nlink.checked_sub(1)==Some(other.nlink)
    }
    fn after_child(self,other:Self,dir:bool)->bool{
        self.directory()&&other.directory()&&self.key()==other.key()&&self.mode==other.mode&&self.uid==other.uid&&self.gid==other.gid&&
        (if dir{self.nlink.checked_sub(1)==Some(other.nlink)||(self.nlink==1&&other.nlink==1)}else{self.nlink==other.nlink})
    }
    fn hash(self,h:&mut Sha256){
        for n in [self.dev,self.ino,self.size,self.nlink]{h.update(n.to_le_bytes());}
        for n in [self.ctime,self.ctime_ns,self.mtime,self.mtime_ns]{h.update(n.to_le_bytes());}
        for n in [self.mode,self.uid,self.gid]{h.update(n.to_le_bytes());}
    }
}

#[derive(Clone,Debug,PartialEq,Eq)]
struct Address{dev:u64,ino:u64,mode:u32,mount:u64,name:OsString}
impl Address{
    fn capture(parent:&File,name:&OsStr)->Result<Self>{
        if name.is_empty()||name.as_bytes().contains(&b'/')||name==OsStr::new(".")||name==OsStr::new(".."){return Err("Invalid cross-mount entry name".into());}
        let m=parent.metadata().map_err(ioerr)?;
        if !m.is_dir(){return Err("Invalid cross-mount parent".into());}
        Ok(Self{dev:m.dev(),ino:m.ino(),mode:m.mode(),mount:mount_id(parent)?,name:name.to_owned()})
    }
    fn matches(&self,parent:&File,name:&OsStr)->Result<()>{
        if Self::capture(parent,name)?!=*self{return Err("Cross-mount parent or entry changed".into());} Ok(())
    }
}
fn exact(parent:&File,name:&OsStr,expected:Stamp)->Result<File>{
    let f=open_child(parent,name)?;
    if Stamp::read(&f)?!=expected{return Err("Captured object changed".into());} Ok(f)
}
fn absent(parent:&File,name:&OsStr)->Result<()>{
    match fs::symlink_metadata(held_path(parent).join(name)){
        Err(e) if e.kind()==io::ErrorKind::NotFound=>Ok(()),
        Ok(_)=>Err("Old location still exists after move".into()),Err(e)=>Err(ioerr(e))
    }
}
fn open_read(pin:&File,stamp:Stamp)->Result<File>{
    if !(stamp.regular()||stamp.directory()){return Err("Unsupported readable object".into());}
    // Reopen our exact held O_PATH fd, not an external pathname. O_NOATIME
    // avoids needless access timestamp writes; failure is explicit.
    let flags=libc::O_NOATIME|libc::O_CLOEXEC|libc::O_NONBLOCK|if stamp.directory(){libc::O_DIRECTORY}else{0};
    let f=OpenOptions::new().read(true).custom_flags(flags).open(held_path(pin)).map_err(ioerr)?;
    if Stamp::read(&f)?!=stamp{return Err("Captured object changed before read".into());} Ok(f)
}
fn list_names(pin:&File,stamp:Stamp)->Result<Vec<OsString>>{
    let f=open_read(pin,stamp)?;
    let raw=f.into_raw_fd();
    let d=unsafe{libc::fdopendir(raw)};
    if d.is_null(){let e=io::Error::last_os_error();unsafe{libc::close(raw)};return Err(ioerr(e));}
    struct Dir(*mut libc::DIR);
    impl Drop for Dir{fn drop(&mut self){unsafe{libc::closedir(self.0)};}}
    let dir=Dir(d);let mut names=Vec::new();
    loop{
        unsafe{*libc::__errno_location()=0;}
        let ent=unsafe{libc::readdir(dir.0)};
        if ent.is_null(){let e=unsafe{*libc::__errno_location()};if e!=0{return Err(ioerr(io::Error::from_raw_os_error(e)));}break;}
        let name=unsafe{CStr::from_ptr((*ent).d_name.as_ptr())}.to_bytes();
        if name==b"."||name==b".."{continue;}
        if name.is_empty()||name.contains(&b'/'){return Err("Invalid filesystem directory entry".into());}
        names.try_reserve(1).map_err(|_|"Cannot allocate directory names")?;
        let mut bytes=Vec::new();bytes.try_reserve_exact(name.len()).map_err(|_|"Cannot allocate directory name")?;bytes.extend_from_slice(name);
        names.push(OsString::from_vec(bytes));
    }
    names.sort_unstable();
    if names.windows(2).any(|p|p[0]==p[1]){return Err("Duplicate filesystem directory entry".into());}
    if Stamp::read(pin)?!=stamp{return Err("Directory changed during enumeration".into());}
    Ok(names)
}
fn link_target(pin:&File,stamp:Stamp)->Result<Vec<u8>>{
    let n=usize::try_from(stamp.size).ok().and_then(|n|n.checked_add(1)).ok_or("Invalid symlink size")?;
    let mut b=alloc(n)?;
    let len=unsafe{libc::readlinkat(pin.as_raw_fd(),c"".as_ptr(),b.as_mut_ptr().cast(),b.len())};
    if len<0{return Err(ioerr(io::Error::last_os_error()));}
    if len as usize>=b.len()||len as u64!=stamp.size||Stamp::read(pin)?!=stamp{return Err("Symlink changed during verification".into());}
    b.truncate(len as usize);Ok(b)
}
enum AttrReader<'a>{Fd(&'a File),Link(CString)}
impl AttrReader<'_>{
    fn list(&self)->Result<Vec<Vec<u8>>>{
        let run=|buf:*mut libc::c_char,n:usize|unsafe{match self{Self::Fd(f)=>libc::flistxattr(f.as_raw_fd(),buf,n),Self::Link(p)=>libc::llistxattr(p.as_ptr(),buf,n)}};
        let len=run(std::ptr::null_mut(),0);
        if len<0{return Err(format!("Cannot verify extended attributes: {}",io::Error::last_os_error()));}
        let mut b=alloc(len as usize)?;
        if run(b.as_mut_ptr().cast(),b.len())!=len{return Err("Extended attribute list changed".into());}
        if b.is_empty(){return Ok(Vec::new());}
        if b.last()!=Some(&0){return Err("Invalid extended attribute list".into());}
        let mut names=Vec::new();
        for v in b[..b.len()-1].split(|x|*x==0){
            if v.is_empty(){return Err("Invalid extended attribute name".into());}
            names.try_reserve(1).map_err(|_|"Cannot allocate attribute names")?;
            let mut n=Vec::new();n.try_reserve_exact(v.len()).map_err(|_|"Cannot allocate attribute name")?;n.extend_from_slice(v);names.push(n);
        }
        names.sort_unstable();if names.windows(2).any(|p|p[0]==p[1]){return Err("Duplicate extended attribute name".into());}Ok(names)
    }
    fn value(&self,name:&[u8])->Result<Vec<u8>>{
        let name=CString::new(name).map_err(|_|"Invalid extended attribute name")?;
        let run=|buf:*mut libc::c_void,n:usize|unsafe{match self{Self::Fd(f)=>libc::fgetxattr(f.as_raw_fd(),name.as_ptr(),buf,n),Self::Link(p)=>libc::lgetxattr(p.as_ptr(),name.as_ptr(),buf,n)}};
        let len=run(std::ptr::null_mut(),0);if len<0{return Err(format!("Cannot verify extended attribute: {}",io::Error::last_os_error()));}
        let mut b=alloc(len as usize)?;
        if run(b.as_mut_ptr().cast(),b.len())!=len{return Err("Extended attribute changed".into());}Ok(b)
    }
}
fn attrs<'a>(f:Option<&'a File>,parent:&File,name:&OsStr)->Result<AttrReader<'a>>{
    // Only final symlink xattrs by name; parent is pinned and exact leaf
    // revalidated after comparison. Never follow the declared target.
    if let Some(f)=f{Ok(AttrReader::Fd(f))}
    else{Ok(AttrReader::Link(CString::new(held_path(parent).join(name).as_os_str().as_bytes()).map_err(|_|"Invalid attribute path")?))}
}
// Bounded only for the small authoritative .trashinfo receipt, never
// for the user's payload tree. Preserve original ACL/xattrs on Undo.
pub(crate) fn read_fd_attrs(f:&File,limit:usize)->Result<Vec<(Vec<u8>,Vec<u8>)>>{
    let reader=AttrReader::Fd(f);let mut result=Vec::new();let mut total=0usize;
    for name in reader.list()?{
        let value=reader.value(&name)?;
        total=total.checked_add(name.len()).and_then(|n|n.checked_add(value.len())).ok_or("Metadata attribute receipt overflow")?;
        if total>limit{return Err("Trash metadata attribute receipt too large".into());}
        result.try_reserve(1).map_err(|_|"Cannot allocate metadata attribute receipt")?;result.push((name,value));
    }Ok(result)
}
pub(crate) fn apply_new_fd_attrs(f:&File,wanted:&[(Vec<u8>,Vec<u8>)],limit:usize)->Result<()>{
    // Caller must supply its newly staged private metadata file, never an
    // existing user's inode. Remove inherited extras only on that file.
    let reader=AttrReader::Fd(f);
    for existing in reader.list()?{
        if !wanted.iter().any(|(n,_)|*n==existing){
            let name=CString::new(existing).map_err(|_|"Invalid attribute name")?;
            if unsafe{libc::fremovexattr(f.as_raw_fd(),name.as_ptr())}!=0{return Err(ioerr(io::Error::last_os_error()));}
        }
    }
    let current=reader.list()?;
    for (name,value) in wanted{
        if current.contains(name)&&reader.value(name)?==*value{continue;}
        let name=CString::new(name.as_slice()).map_err(|_|"Invalid attribute name")?;
        if unsafe{libc::fsetxattr(f.as_raw_fd(),name.as_ptr(),value.as_ptr().cast(),value.len(),0)}!=0{return Err(ioerr(io::Error::last_os_error()));}
    }
    if read_fd_attrs(f,limit)?!=wanted{return Err("Restored metadata attributes differ".into());}Ok(())
}
// Retained parent .trashinfo is not reconstructed for nested Move. Hash
// all attributes one value at a time rather than allocate an undo snapshot.
pub(crate) fn fd_attrs_digest(f:&File)->Result<[u8;32]>{
    let mut h=Sha256::new();h.update(b"myfm-cross-fd-attrs-v1");hash_attrs(&AttrReader::Fd(f),&mut h)?;Ok(h.finalize().into())
}
fn hash_attrs(a:&AttrReader<'_>,h:&mut Sha256)->Result<()>{
    let names=a.list()?;h.update((names.len() as u64).to_le_bytes());
    for name in names{let value=a.value(&name)?;frame(h,&name);frame(h,&value);}Ok(())
}
fn compare_attrs(a:&AttrReader<'_>,b:&AttrReader<'_>,h:&mut Sha256)->Result<()>{
    let an=a.list()?;let bn=b.list()?;
    if an!=bn{return Err("Extended attribute or ACL names differ".into());}
    h.update((an.len() as u64).to_le_bytes());
    for name in an{
        let av=a.value(&name)?;let bv=b.value(&name)?;
        if av!=bv{return Err("Extended attribute or ACL value differs".into());}
        frame(h,&name);frame(h,&av);
    }Ok(())
}
struct Buffers{a:Vec<u8>,b:Vec<u8>}
impl Buffers{fn new()->Result<Self>{Ok(Self{a:alloc(BUFFER)?,b:alloc(BUFFER)?})}}
struct Pair<'a>{source_parent:&'a File,source_name:&'a OsStr,dest_parent:&'a File,dest_name:&'a OsStr,source:File,dest:File,ss:Stamp,ds:Stamp}
impl<'a> Pair<'a>{
    fn open(sp:&'a File,sn:&'a OsStr,dp:&'a File,dn:&'a OsStr)->Result<Self>{
        let source=open_child(sp,sn)?;let dest=open_child(dp,dn)?;
        let ss=Stamp::read(&source)?;let ds=Stamp::read(&dest)?;
        if !ss.supported()||!ds.supported(){return Err("Unsupported cross-mount special object".into());}
        Ok(Self{source_parent:sp,source_name:sn,dest_parent:dp,dest_name:dn,source,dest,ss,ds})
    }
    fn check(&self)->Result<()>{
        exact(self.source_parent,self.source_name,self.ss)?;exact(self.dest_parent,self.dest_name,self.ds)?;
        if Stamp::read(&self.source)?!=self.ss||Stamp::read(&self.dest)?!=self.ds{return Err("Pinned object changed".into());}Ok(())
    }
    fn digest(&self,buffers:&mut Buffers,compare_portable:bool)->Result<([u8;32],[u8;32])>{
        if self.ss.kind()!=self.ds.kind()||(compare_portable&&!self.ss.portable(self.ds)){return Err("Copied metadata differs".into());}
        let mut sf=if self.ss.symlink(){None}else{Some(open_read(&self.source,self.ss)?)};
        let mut df=if self.ds.symlink(){None}else{Some(open_read(&self.dest,self.ds)?)};
        let mut h=Sha256::new();h.update(b"myfm-cross-node-v1");h.update(self.ss.kind().to_le_bytes());
        compare_attrs(&attrs(sf.as_ref(),self.source_parent,self.source_name)?,&attrs(df.as_ref(),self.dest_parent,self.dest_name)?,&mut h)?;
        let meta=if self.ss.regular(){Some(h.clone().finalize().into())}else{None};
        if self.ss.regular(){
            if self.ss.size!=self.ds.size{return Err("Copied file length differs".into());}
            h.update(self.ss.size.to_le_bytes());
            let (sf,df)=(sf.as_mut().unwrap(),df.as_mut().unwrap());
            let mut remaining=self.ss.size;
            while remaining!=0{
                let n=remaining.min(BUFFER as u64) as usize;
                sf.read_exact(&mut buffers.a[..n]).map_err(ioerr)?;df.read_exact(&mut buffers.b[..n]).map_err(ioerr)?;
                if buffers.a[..n]!=buffers.b[..n]{return Err("Copied file bytes differ".into());}
                h.update(&buffers.a[..n]);remaining-=n as u64;
            }
            if sf.read(&mut [0]).map_err(ioerr)?!=0||df.read(&mut [0]).map_err(ioerr)?!=0{return Err("Copied file grew during verification".into());}
        }else if self.ss.symlink(){
            let a=link_target(&self.source,self.ss)?;let b=link_target(&self.dest,self.ds)?;
            if a!=b{return Err("Copied symlink target differs".into());}frame(&mut h,&a);
        }
        self.check()?;let full:[u8;32]=h.finalize().into();Ok((full,meta.unwrap_or(full)))
    }
}

fn metadata_record(h:&mut Sha256,depth:u16,name:&OsStr,stamp:Stamp,node:[u8;32]){
    h.update(depth.to_le_bytes());frame(h,name.as_bytes());stamp.hash(h);h.update(node);
}
// Pre-copy exact source tree identity/metadata witness; no regular content
// reread here. Pair capture later compares all regular bytes and reproduces
// this witness, rejecting changed descendants even if cp copied new data.
pub(crate) fn metadata_snapshot(parent:&File,name:&OsStr)->Result<[u8;32]>{
    fn walk(parent:&File,name:&OsStr,relative_name:&OsStr,depth:u16,h:&mut Sha256)->Result<()>{
        if depth>512{return Err("Tree nesting exceeds safe traversal depth".into());}
        let pin=open_child(parent,name)?;let stamp=Stamp::read(&pin)?;
        if !stamp.supported(){return Err("Unsupported cross-mount special object".into());}
        let f=if stamp.symlink(){None}else{Some(open_read(&pin,stamp)?)};
        let mut node=Sha256::new();node.update(b"myfm-cross-node-v1");node.update(stamp.kind().to_le_bytes());
        hash_attrs(&attrs(f.as_ref(),parent,name)?,&mut node)?;
        if stamp.symlink(){frame(&mut node,&link_target(&pin,stamp)?);}
        metadata_record(h,depth,relative_name,stamp,node.finalize().into());
        if stamp.directory(){for n in list_names(&pin,stamp)?{walk(&pin,&n,&n,depth+1,h)?;}}
        exact(parent,name,stamp)?;if Stamp::read(&pin)?!=stamp{return Err("Source tree changed during pre-copy snapshot".into());}Ok(())
    }
    let mut h=Sha256::new();h.update(b"myfm-cross-source-metadata-v1");
    walk(parent,name,OsStr::new(""),0,&mut h)?;Ok(h.finalize().into())
}

// Compact proportional evidence: no full file or per-entry path strings.
// u32 offsets/indices checked against actual allocation and wire capacity.
#[derive(Clone,Copy)]
struct Node{source:Stamp,dest:Stamp,digest:[u8;32],parent:u32,name:u32,name_len:u32,end:u32}
#[derive(Clone,Copy)]
struct LinkClass{other:(u64,u64),count:u64,links:u64}
#[derive(Default)]
struct Links{source:HashMap<(u64,u64),LinkClass>,dest:HashMap<(u64,u64),LinkClass>}
impl Links{
    fn visit(&mut self,s:Stamp,d:Stamp)->Result<()>{
        if s.directory()||s.nlink==1&&d.nlink==1{return Ok(());}
        fn add(map:&mut HashMap<(u64,u64),LinkClass>,x:Stamp,y:Stamp)->Result<()>{
            map.try_reserve(1).map_err(|_|"Cannot allocate hardlink evidence")?;
            let c=map.entry(x.key()).or_insert(LinkClass{other:y.key(),count:0,links:x.nlink});
            if c.other!=y.key()||c.links!=x.nlink{return Err("Copied hardlink topology differs".into());}
            c.count=c.count.checked_add(1).ok_or("Hardlink count overflow")?;Ok(())
        }
        add(&mut self.source,s,d)?;add(&mut self.dest,d,s)
    }
    fn finish(&self)->Result<()>{
        if self.dest.values().any(|c|c.count!=c.links)||self.source.values().any(|c|c.count>c.links){return Err("Copied hardlink topology or destination ownership differs".into());}Ok(())
    }
}

// Retain every currently traversed source/destination ancestor. A parent
// descriptor alone does not show that it is still named beneath the
// checked recovery tree when a later unlink is attempted.
struct Ancestor{sp:File,sn:OsString,dp:File,dn:OsString,ss:Stamp,ds:Stamp}
impl Ancestor{
    fn check(&self)->Result<()>{exact(&self.sp,&self.sn,self.ss)?;exact(&self.dp,&self.dn,self.ds)?;Ok(())}
}
fn check_ancestors(a:&[Ancestor])->Result<()>{for p in a{p.check()?;}Ok(())}

pub(crate) struct Manifest{
    nodes:Vec<Node>,names:Vec<u8>,source:Address,dest:Address,
    durable:bool,published:bool,detached:bool,source_metadata:[u8;32],
}
impl Manifest{
    pub(crate) fn capture(sp:&File,sn:&OsStr,dp:&File,dn:&OsStr)->Result<Self>{
        let mut m=Self{nodes:Vec::new(),names:Vec::new(),source:Address::capture(sp,sn)?,dest:Address::capture(dp,dn)?,durable:false,published:false,detached:false,source_metadata:[0;32]};
        let mut buffers=Buffers::new()?;let mut links=Links::default();let mut metadata=Sha256::new();metadata.update(b"myfm-cross-source-metadata-v1");
        m.walk_capture(Pair::open(sp,sn,dp,dn)?,ROOT,OsStr::new(""),0,&mut links,&mut buffers,&mut metadata)?;
        links.finish()?;m.source_metadata=metadata.finalize().into();Ok(m)
    }
    fn walk_capture(&mut self,p:Pair<'_>,parent:u32,name:&OsStr,depth:u16,links:&mut Links,b:&mut Buffers,metadata:&mut Sha256)->Result<()>{
        if depth>512{return Err("Tree nesting exceeds safe traversal depth".into());}
        let i=u32::try_from(self.nodes.len()).map_err(|_|"Tree receipt index overflow")?;
        let offset=u32::try_from(self.names.len()).map_err(|_|"Tree name receipt overflow")?;
        let len=u32::try_from(name.as_bytes().len()).map_err(|_|"Tree name length overflow")?;
        offset.checked_add(len).ok_or("Tree name receipt overflow")?;
        self.nodes.try_reserve(1).map_err(|_|"Cannot allocate tree identity evidence")?;
        self.names.try_reserve(name.as_bytes().len()).map_err(|_|"Cannot allocate tree name evidence")?;
        self.names.extend_from_slice(name.as_bytes());
        let (digest,meta)=p.digest(b,true)?;metadata_record(metadata,depth,name,p.ss,meta);links.visit(p.ss,p.ds)?;
        self.nodes.push(Node{source:p.ss,dest:p.ds,digest,parent,name:offset,name_len:len,end:0});
        if p.ss.directory(){
            let a=list_names(&p.source,p.ss)?;let d=list_names(&p.dest,p.ds)?;
            if a!=d{return Err("Copied child names differ".into());}
            for name in a{
                self.walk_capture(Pair::open(&p.source,&name,&p.dest,&name)?,i,&name,depth+1,links,b,metadata)?;
            }
        }
        p.check()?;
        self.nodes[i as usize].end=u32::try_from(self.nodes.len()).map_err(|_|"Tree receipt index overflow")?;Ok(())
    }
    fn name(&self,i:usize)->&OsStr{let n=self.nodes[i];OsStr::from_bytes(&self.names[n.name as usize..n.name as usize+n.name_len as usize])}
    fn children(&self,i:usize)->impl Iterator<Item=usize>+'_{
        let end=self.nodes[i].end as usize;let mut at=i+1;
        std::iter::from_fn(move||{if at>=end{return None;}let current=at;at=self.nodes[at].end as usize;Some(current)})
    }
    fn check_names(&self,i:usize,f:&File,stamp:Stamp)->Result<()>{
        let a=list_names(f,stamp)?;let mut expected=self.children(i);
        for name in a{if expected.next().is_none_or(|j|self.name(j)!=name){return Err("Uncaptured or missing child".into());}}
        if expected.next().is_some(){return Err("Missing captured child".into());}Ok(())
    }
    fn verify_node(&self,i:usize,p:Pair<'_>,b:&mut Buffers)->Result<()>{
        let n=self.nodes[i];
        if p.ss!=n.source||p.ds!=n.dest||p.digest(b,true)?.0!=n.digest{return Err("Captured tree changed".into());}
        if n.source.directory(){
            self.check_names(i,&p.source,p.ss)?;self.check_names(i,&p.dest,p.ds)?;
            for j in self.children(i){let name=self.name(j);self.verify_node(j,Pair::open(&p.source,name,&p.dest,name)?,b)?;}
        }
        p.check()
    }
    fn verify_stamp_node(&self,i:usize,p:Pair<'_>)->Result<()>{
        let n=self.nodes[i];if p.ss!=n.source||p.ds!=n.dest{return Err("Captured tree stamps changed".into());}
        if n.source.directory(){
            self.check_names(i,&p.source,p.ss)?;self.check_names(i,&p.dest,p.ds)?;
            for j in self.children(i){let name=self.name(j);self.verify_stamp_node(j,Pair::open(&p.source,name,&p.dest,name)?)?;}
        }p.check()
    }
    pub(crate) fn verify_stamps(&self,sp:&File,sn:&OsStr,dp:&File,dn:&OsStr)->Result<()>{
        self.source.matches(sp,sn)?;self.dest.matches(dp,dn)?;self.verify_stamp_node(0,Pair::open(sp,sn,dp,dn)?)
    }
    fn verify_dest_stamp_node(&self,i:usize,parent:&File,name:&OsStr)->Result<()>{
        let n=self.nodes[i];let f=exact(parent,name,n.dest)?;
        if n.dest.directory(){
            self.check_names(i,&f,n.dest)?;
            for j in self.children(i){self.verify_dest_stamp_node(j,&f,self.name(j))?;}
        }exact(parent,name,n.dest)?;Ok(())
    }
    pub(crate) fn verify_destination_stamps(&self,dp:&File,dn:&OsStr)->Result<()>{
        self.dest.matches(dp,dn)?;self.verify_dest_stamp_node(0,dp,dn)
    }
    pub(crate) fn verify(&self,sp:&File,sn:&OsStr,dp:&File,dn:&OsStr)->Result<()>{
        self.source.matches(sp,sn)?;self.dest.matches(dp,dn)?;
        self.verify_node(0,Pair::open(sp,sn,dp,dn)?,&mut Buffers::new()?)
    }
    fn sync_node(&self,i:usize,parent:&File,name:&OsStr,seen:&mut HashMap<(u64,u64),()>)->Result<()>{
        let n=self.nodes[i];let f=exact(parent,name,n.dest)?;
        if n.dest.directory(){
            self.check_names(i,&f,n.dest)?;
            for j in self.children(i){self.sync_node(j,&f,self.name(j),seen)?;}
            open_read(&f,n.dest)?.sync_all().map_err(ioerr)?;
        }else if n.dest.regular(){
            let first=if n.dest.nlink>1{seen.try_reserve(1).map_err(|_|"Cannot allocate sync hardlink evidence")?;seen.insert(n.dest.key(),()).is_none()}else{true};
            if first{open_read(&f,n.dest)?.sync_all().map_err(ioerr)?;}
        }
        exact(parent,name,n.dest)?;Ok(())
    }
    pub(crate) fn sync_destination_stage(&mut self,dp:&File,dn:&OsStr)->Result<()>{
        self.dest.matches(dp,dn)?;
        self.sync_node(0,dp,dn,&mut HashMap::new())?;
        sync_dir(dp)?;self.durable=true;Ok(())
    }
    pub(crate) fn destination_published(&mut self,old:&File,on:&OsStr,new:&File,nn:&OsStr,guard:&mut impl FnMut()->Result<()>)->Result<()>{
        if !self.durable||self.published{return Err("Destination not durably staged".into());}
        self.dest.matches(old,on)?;absent(old,on)?;guard()?;
        let f=open_child(new,nn)?;let now=Stamp::read(&f)?;
        if !self.nodes[0].dest.detached(now)||mount_id(old)?!=mount_id(new)?{return Err("Published destination changed".into());}
        sync_dir(new)?;sync_dir(old)?;guard()?;exact(new,nn,now)?;absent(old,on)?;
        self.nodes[0].dest=now;self.dest=Address::capture(new,nn)?;self.published=true;Ok(())
    }
    pub(crate) fn source_detached(&mut self,old:&File,on:&OsStr,new:&File,nn:&OsStr)->Result<()>{
        if !self.published||self.detached{return Err("Destination publication not established".into());}
        self.source.matches(old,on)?;absent(old,on)?;
        let f=open_child(new,nn)?;let now=Stamp::read(&f)?;
        if !self.nodes[0].source.detached(now)||mount_id(old)?!=mount_id(new)?{return Err("Detached source changed".into());}
        sync_dir(old)?;sync_dir(new)?;exact(new,nn,now)?;absent(old,on)?;
        self.nodes[0].source=now;self.source=Address::capture(new,nn)?;self.detached=true;Ok(())
    }
    fn receipt(&self,destination:bool)->[u8;32]{
        let mut h=Sha256::new();h.update(b"myfm-cross-tree-v1");h.update((self.nodes.len() as u64).to_le_bytes());
        for(i,n)in self.nodes.iter().enumerate(){
            h.update(n.parent.to_le_bytes());h.update(n.end.to_le_bytes());frame(&mut h,self.name(i).as_bytes());
            if destination{n.dest.hash(&mut h)}else{n.source.hash(&mut h)}h.update(n.digest);
        }h.finalize().into()
    }
    pub(crate) fn source_metadata_receipt(&self)->[u8;32]{self.source_metadata}
    pub(crate) fn destination_receipt(&self)->[u8;32]{self.receipt(true)}
    pub(crate) fn source_receipt(&self)->[u8;32]{self.receipt(false)}

    // Preflight full exact immutable evidence before the first removal.
    // Each later unlink also rechecks its captured counterpart and bytes.
    // No unknown discovered child is ever given authority by this walk.
    pub(crate) fn cleanup_captured(&mut self,sp:&File,sn:&OsStr,dp:&File,dn:&OsStr,guard:&mut impl FnMut()->Result<()>)->Result<()>{
        if !self.durable||!self.published||!self.detached{return Err("Cross-mount cleanup requires durable publication and source detach".into());}
        guard()?;self.verify(sp,sn,dp,dn)?;guard()?;
        let mut links=HashMap::new();let mut buffers=Buffers::new()?;let mut ancestors=Vec::new();
        self.remove_node(0,sp,sn,dp,dn,&mut links,&mut buffers,&mut ancestors,guard)?;
        sync_dir(sp)?;guard()?;Ok(())
    }
    fn remove_node(&mut self,i:usize,sp:&File,sn:&OsStr,dp:&File,dn:&OsStr,links:&mut HashMap<(u64,u64),Stamp>,b:&mut Buffers,ancestors:&mut Vec<Ancestor>,guard:&mut impl FnMut()->Result<()>)->Result<()>{
        guard()?;check_ancestors(ancestors)?;
        let n=self.nodes[i];let expected=links.get(&n.source.key()).copied().unwrap_or(n.source);
        let mut pair=Pair::open(sp,sn,dp,dn)?;
        if pair.ss!=expected||pair.ds!=n.dest{return Err("Captured object changed before cleanup".into());}
        if n.source.directory(){
            if pair.digest(b,true)?.0!=n.digest{return Err("Captured directory attributes changed".into());}
            self.check_names(i,&pair.source,pair.ss)?;self.check_names(i,&pair.dest,pair.ds)?;
            ancestors.try_reserve(1).map_err(|_|"Cannot allocate ancestor evidence")?;
            ancestors.push(Ancestor{sp:sp.try_clone().map_err(ioerr)?,sn:sn.to_owned(),dp:dp.try_clone().map_err(ioerr)?,dn:dn.to_owned(),ss:pair.ss,ds:pair.ds});
            let mut child=i+1;let end=n.end as usize;
            while child<end{
                let next=self.nodes[child].end as usize;let child_dir=self.nodes[child].source.directory();
                let name=self.name(child).to_owned();
                self.remove_node(child,&pair.source,&name,&pair.dest,&name,links,b,ancestors,guard)?;
                let now=Stamp::read(&pair.source)?;
                if !pair.ss.after_child(now,child_dir){return Err("Source directory changed during captured cleanup".into());}
                pair.ss=now;self.nodes[i].source=now;
                ancestors.last_mut().ok_or("Missing captured ancestor")?.ss=now;
                // Parent timestamps/size may change from our own unlink;
                // immutable mode/owner and full ACL/xattr digest may not.
                if pair.digest(b,false)?.0!=n.digest{return Err("Source directory attributes changed".into());}
                child=next;
            }
            if !list_names(&pair.source,pair.ss)?.is_empty(){return Err("Uncaptured child remains in recovery".into());}
            self.check_names(i,&pair.dest,pair.ds)?;
            ancestors.pop();
        }
        // Guard runs before the final name+stamp check and unlink. No
        // conditional unlink syscall prevents hostile same-UID races.
        guard()?;check_ancestors(ancestors)?;pair.check()?;
        if !n.source.directory()&&pair.digest(b,true)?.0!=n.digest{return Err("Captured leaf bytes changed".into());}
        if !n.source.directory()&&(expected.nlink>1||links.contains_key(&expected.key())){
            links.try_reserve(1).map_err(|_|"Cannot allocate hardlink transition evidence")?;
        }
        guard()?;check_ancestors(ancestors)?;pair.check()?;
        let name=CString::new(sn.as_bytes()).map_err(|_|"Invalid cleanup name")?;
        if unsafe{libc::unlinkat(sp.as_raw_fd(),name.as_ptr(),if n.source.directory(){libc::AT_REMOVEDIR}else{0})}!=0{return Err(ioerr(io::Error::last_os_error()));}
        if !n.source.directory(){
            let now=Stamp::read(&pair.source)?;
            if !pair.ss.after_unlink(now){return Err("Captured hardlink changed during cleanup; retain remaining recovery".into());}
            if expected.nlink>1||links.contains_key(&expected.key()){
                links.insert(expected.key(),now);
            }
        }
        Ok(())
    }
}
fn sync_dir(f:&File)->Result<()>{let stamp=Stamp::read(f)?;if !stamp.directory(){return Err("Invalid sync directory".into());}open_read(f,stamp)?.sync_all().map_err(ioerr)}
