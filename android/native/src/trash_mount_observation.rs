//! Observed named-route topology only. This is NOT a kernel descriptor mount
//! ID or an authorization replacement for fdinfo/STATX_MNT_ID. An Android
//! process can observe a mount table but cannot infer an unobserved bind or
//! privileged remount. Callers must fail closed on ambiguity and keep the
//! actual descriptor/no-replace/EXDEV checks at every irreversible effect.
use std::{ffi::{CString,OsStr,OsString},fs::{self,File},io::{self,Read},os::{fd::{AsRawFd,FromRawFd},unix::{ffi::{OsStrExt,OsStringExt},fs::MetadataExt}},path::{Path,PathBuf,Component}};
type Result<T>=io::Result<T>;
fn invalid(s:&str)->io::Error{io::Error::other(s)}
#[derive(Debug,Clone,PartialEq,Eq)]
struct Entry{id:u64,parent:u64,major:u32,minor:u32,root:PathBuf,point:PathBuf,fs:OsString}
#[derive(Debug)]
struct MountTable{entries:Vec<Entry>}
fn decimal<T:std::str::FromStr>(s:&[u8])->Result<T>{
    if s.is_empty()||!s.iter().all(u8::is_ascii_digit){return Err(invalid("Malformed mountinfo integer"))}
    std::str::from_utf8(s).map_err(|_|invalid("Malformed mountinfo integer"))?.parse().map_err(|_|invalid("Mountinfo integer overflow"))
}
fn absolute_canonical_bytes(path:&[u8])->bool{
    path==b"/"||(path.first()==Some(&b'/')&&path.last()!=Some(&b'/')&&
        !path.contains(&0)&&path[1..].split(|&b|b==b'/').all(|c|!c.is_empty()&&c!=b"."&&c!=b".."))
}
fn escaped_path(s:&[u8])->Result<PathBuf>{
    let mut bytes=Vec::new();bytes.try_reserve_exact(s.len()).map_err(|_|invalid("Cannot allocate mountinfo path"))?;
    let mut i=0;
    while i<s.len(){if s[i]!=b'\\'{bytes.push(s[i]);i+=1;continue}
        let value=match s.get(i+1..i+4){Some(b"040")=>b' ',Some(b"011")=>b'\t',Some(b"012")=>b'\n',Some(b"134")=>b'\\',_=>return Err(invalid("Malformed mountinfo path escape"))};
        bytes.push(value);i+=4;
    }
    if !absolute_canonical_bytes(&bytes){return Err(invalid("Noncanonical mountinfo path"))}
    Ok(PathBuf::from(OsString::from_vec(bytes)))
}
fn field<'a>(it:&mut impl Iterator<Item=&'a[u8]>)->Result<&'a[u8]>{it.next().filter(|s|!s.is_empty()).ok_or_else(||invalid("Missing mountinfo field"))}
fn line(s:&[u8])->Result<Entry>{
    let mut fields=s.split(|&b|b==b' ');let id=decimal(field(&mut fields)?)?;let parent=decimal(field(&mut fields)?)?;
    if id==0||parent==0{return Err(invalid("Invalid mountinfo identity"))}
    let dev=field(&mut fields)?;let mut dev=dev.split(|&b|b==b':');let major=decimal(field(&mut dev)?)?;let minor=decimal(field(&mut dev)?)?;
    if dev.next().is_some(){return Err(invalid("Malformed mountinfo device"))}
    let root=escaped_path(field(&mut fields)?)?;let point=escaped_path(field(&mut fields)?)?;field(&mut fields)?; // mount options
    loop{if field(&mut fields)?==b"-"{break}}
    let fs=OsString::from_vec(field(&mut fields)?.to_vec());field(&mut fields)?;field(&mut fields)?;
    if fields.next().is_some(){return Err(invalid("Unexpected mountinfo fields"))}
    Ok(Entry{id,parent,major,minor,root,point,fs})
}
impl MountTable{
    fn parse(bytes:&[u8])->Result<Self>{
        let body=bytes.strip_suffix(b"\n").ok_or_else(||invalid("Incomplete mount table"))?;let mut entries=Vec::new();for s in body.split(|&b|b==b'\n'){
            if s.is_empty(){return Err(invalid("Empty mountinfo row"))}
            entries.try_reserve(1).map_err(|_|invalid("Cannot allocate mountinfo observation"))?;entries.push(line(s)?);
        }
        if entries.is_empty(){return Err(invalid("No observed mounts"))}
        entries.sort_unstable_by_key(|e|e.id);
        if entries.windows(2).any(|w|w[0].id==w[1].id){return Err(invalid("Duplicate mountinfo identity"))}
        Ok(Self{entries})
    }
    fn read()->Result<Self>{
        let mut f=File::open("/proc/self/mountinfo")?;let mut bytes=Vec::new();let mut b=[0u8;8192];
        loop{let n=f.read(&mut b)?;if n==0{break}bytes.try_reserve(n).map_err(|_|invalid("Cannot allocate mount table"))?;bytes.extend_from_slice(&b[..n]);}
        // The stream's last row must be complete; never accept a truncated
        // snapshot or preserve a guessed mount observation.
        if bytes.last()!=Some(&b'\n'){return Err(invalid("Incomplete mount table"))}Self::parse(&bytes)
    }
    fn selected(&self,path:&Path,major:u32,minor:u32)->Result<&Entry>{
        if !absolute_canonical_bytes(path.as_os_str().as_bytes()){return Err(invalid("Noncanonical observed route"))}
        let mut found:Option<&Entry>=None;let mut ambiguous=false;
        for entry in &self.entries{if path.starts_with(&entry.point){
            let len=entry.point.as_os_str().as_bytes().len();let old=found.map(|e|e.point.as_os_str().as_bytes().len());
            if old.is_none_or(|old|len>old){found=Some(entry);ambiguous=false}else if old==Some(len){ambiguous=true}
        }}
        let e=found.ok_or_else(||invalid("No visible mount observation"))?;
        if ambiguous||e.major!=major||e.minor!=minor{return Err(invalid("Ambiguous or mismatched mount observation"))}Ok(e)
    }
    fn below(&self,path:&Path)->bool{self.entries.iter().any(|e|e.point!=path&&e.point.starts_with(path))}
    fn same_relevant(&self,other:&Self,path:&Path)->bool{
        let related=|e:&&Entry|path.starts_with(&e.point)||e.point.starts_with(path);
        self.entries.iter().filter(related).eq(other.entries.iter().filter(related))
    }
}
#[derive(Debug,Clone,Copy,PartialEq,Eq)]
struct Object{dev:u64,ino:u64,kind:u32}
fn identity(fd:&File)->Result<Object>{let m=fd.metadata()?;Ok(Object{dev:m.dev(),ino:m.ino(),kind:m.mode()&libc::S_IFMT})}
fn raw_fd(fd:i32)->Result<File>{if fd<0{Err(io::Error::last_os_error())}else{Ok(unsafe{File::from_raw_fd(fd)})}}
fn pin_named(path:&Path)->Result<File>{
    if !absolute_canonical_bytes(path.as_os_str().as_bytes()){return Err(invalid("Noncanonical observed route"))}
    let mut f=raw_fd(unsafe{libc::open(c"/".as_ptr(),libc::O_PATH|libc::O_DIRECTORY|libc::O_CLOEXEC|libc::O_NOFOLLOW)})?;
    let mut parts=path.components().skip(1).peekable();
    while let Some(p)=parts.next(){let Component::Normal(n)=p else{return Err(invalid("Invalid route component"))};
        let n=CString::new(n.as_bytes()).map_err(|_|invalid("Invalid route component"))?;
        let more=parts.peek().is_some();f=raw_fd(unsafe{libc::openat(f.as_raw_fd(),n.as_ptr(),libc::O_PATH|libc::O_NOFOLLOW|libc::O_CLOEXEC|if more{libc::O_DIRECTORY}else{0})})?;
        if more&&!f.metadata()?.is_dir(){return Err(invalid("Route ancestor changed"))}
    }Ok(f)
}
fn exact_named(path:&Path,held:&File,expected:Object)->Result<()>{
    if !matches!(expected.kind,libc::S_IFREG|libc::S_IFDIR)||identity(held)?!=expected||identity(&pin_named(path)?)?!=expected{
        return Err(invalid("Named route no longer identifies original descriptor"))
    }
    // A readlink is corroboration, never the object identity or mount ID.
    if fs::read_link(format!("/proc/self/fd/{}",held.as_raw_fd()))?!=path{return Err(invalid("Held descriptor route differs"))}Ok(())
}
#[derive(Debug,PartialEq,Eq)]
pub struct ObservedNamedMount{entry:Entry,object:Object}
impl ObservedNamedMount{
    pub fn observed_table_id(&self)->u64{self.entry.id}
    pub fn observed_device(&self)->u64{self.object.dev}
}
pub fn observe_named(path:&Path,held:&File,traverse:bool)->Result<ObservedNamedMount>{
    // Caller can use this finite observation only to decide whether further
    // platform qualification is worthwhile, not to replace trusted mount IDs.
    let before=MountTable::read()?;let object=identity(held)?;exact_named(path,held,object)?;
    let major=u32::try_from(libc::major(object.dev)).map_err(|_|invalid("Invalid observed major"))?;let minor=u32::try_from(libc::minor(object.dev)).map_err(|_|invalid("Invalid observed minor"))?;
    let selected=before.selected(path,major,minor)?;
    if traverse&&before.below(path){return Err(invalid("Observed embedded mount"))}
    let after=MountTable::read()?;exact_named(path,held,object)?;
    if !before.same_relevant(&after,path)||after.selected(path,major,minor)?!=selected||traverse&&after.below(path){return Err(invalid("Observed route topology changed"))}
    Ok(ObservedNamedMount{entry:selected.clone(),object})
}
#[cfg(test)]mod tests{
    use super::*;
    #[test]fn raw_escape_component_prefix_and_same_device_bind(){let t=MountTable::parse(b"1 1 8:1 / / rw - ext4 /dev/root rw\n2 1 8:1 /dir\\040one /mnt/a\\040b rw - ext4 /dev/root rw\n3 1 8:1 /dir\\134x /mnt/ab rw - ext4 /dev/root rw\n").unwrap();assert_eq!(t.selected(Path::new("/mnt/a b/file"),8,1).unwrap().id,2);assert_eq!(t.selected(Path::new("/mnt/ab/file"),8,1).unwrap().id,3);assert_eq!(t.selected(Path::new("/mnt/a bc/file"),8,1).unwrap().id,1);assert_eq!(t.entries[1].root,Path::new("/dir one"));assert_eq!(t.entries[2].root,Path::new("/dir\\x"));assert!(t.below(Path::new("/mnt")));assert!(!t.below(Path::new("/mnt/a b")));}
    #[test]fn malformed_duplicate_stacked_and_device_mismatch_reject(){for row in [b"1 1 8:1 / /bad\\999 rw - ext4 /dev/root rw\n".as_slice(),b"1 1 8:1 / /foo/../bar rw - ext4 /dev/root rw\n",b"1 1 8:1 / / rw - ext4 /dev/root rw\n1 1 8:1 / /x rw - ext4 /dev/root rw\n",b"1 1 8:1 / / rw - ext4 /dev/root\n",b"1 1 8:1 / / rw - ext4 /dev/root rw trailing\n"]{assert!(MountTable::parse(row).is_err())}let t=MountTable::parse(b"1 1 8:1 / / rw - ext4 /dev/root rw\n2 1 8:1 /foo /x rw - ext4 /dev/root rw\n3 2 8:1 /bar /x rw - ext4 /dev/root rw\n").unwrap();assert!(t.selected(Path::new("/x/file"),8,1).is_err());assert!(t.selected(Path::new("/file"),8,2).is_err());}
    #[test]fn topology_changes_and_mounted_descendant_reject_even_same_dev(){let a=MountTable::parse(b"1 1 8:1 / / rw - ext4 /dev/root rw\n2 1 8:1 /a /dest rw - ext4 /dev/root rw\n").unwrap();let b=MountTable::parse(b"1 1 8:1 / / rw - ext4 /dev/root rw\n3 1 8:1 /a /dest rw - ext4 /dev/root rw\n4 3 8:1 /b /dest/child rw - ext4 /dev/root rw\n").unwrap();assert!(!a.same_relevant(&b,Path::new("/dest")));assert!(b.below(Path::new("/dest")));}
    fn kernel_id(fd:&File)->u64{fs::read_to_string(format!("/proc/self/fdinfo/{}",fd.as_raw_fd())).unwrap().lines().find_map(|l|l.strip_prefix("mnt_id:")).unwrap().trim().parse().unwrap()}
    #[test]fn actual_linux_same_st_dev_bind_observation_matches_kernel(){if std::env::var("MYFM_OWNED_BIND_OBSERVATION").as_deref()!=Ok("1"){return}
        let a=Path::new("/fixture/a");let b=Path::new("/fixture/b");let fa=pin_named(a).unwrap();let fb=pin_named(b).unwrap();assert_eq!(identity(&fa).unwrap(),identity(&fb).unwrap());assert_ne!(kernel_id(&fa),kernel_id(&fb));let oa=observe_named(a,&fa,false).unwrap();let ob=observe_named(b,&fb,false).unwrap();assert_eq!(oa.observed_table_id(),kernel_id(&fa));assert_eq!(ob.observed_table_id(),kernel_id(&fb));assert_ne!(oa.observed_table_id(),ob.observed_table_id());assert_eq!(oa.observed_device(),ob.observed_device());
        let nested=Path::new("/fixture/nested");let fd=pin_named(nested).unwrap();assert!(observe_named(nested,&fd,true).is_err());assert!(observe_named(nested,&fd,false).is_ok());
        let old=Path::new("/fixture/owned/old");let new=Path::new("/fixture/owned/new");let held=pin_named(old).unwrap();let original=observe_named(old,&held,false).unwrap();fs::rename(old,new).unwrap();fs::create_dir(old).unwrap();assert!(observe_named(old,&held,false).is_err());assert_eq!(observe_named(new,&held,false).unwrap().object,original.object);println!("actual unambiguous named routes: same device/inode distinct observed+kernel IDs and replacement rejected");
    }
}
