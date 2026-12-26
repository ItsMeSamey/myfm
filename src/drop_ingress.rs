//! Local file-drop receipt: no action until an explicit operation has been
//! sent by the owning GUI. This is a stale-path check, not a filesystem lock.
use crate::undo;
use serde_json::Value;
use std::{collections::HashSet, fs, io::{self, BufRead, Read}, os::unix::fs::MetadataExt, path::{Path,PathBuf}};

const MAX_RECORD: u64 = 1024 * 1024;
const MAX_SOURCES: usize = 4096;

pub(super) struct Drop {
    pub op: String,
    pub dest: String,
    pub paths: Vec<String>,
    identities: Vec<String>,
    dev: u64,
    ino: u64,
    mode: u32,
}

fn object<'a>(v: &'a Value, keys: &[&str]) -> Result<&'a serde_json::Map<String, Value>, String> {
    let obj=v.as_object().ok_or("Invalid drop object")?;
    if obj.len()!=keys.len() || !keys.iter().all(|key|obj.contains_key(*key)) {
        return Err("Invalid drop fields".into());
    }
    Ok(obj)
}
fn string(v: &Value) -> Result<&str,String> {
    v.as_str().filter(|s|!s.is_empty() && !s.contains('\0')).ok_or("Invalid drop string".into())
}
fn absolute(v: &Value) -> Result<&str,String> {
    let s=string(v)?;
    if !Path::new(s).is_absolute() {return Err("Drop requires local absolute paths".into());}
    Ok(s)
}
fn number<T: std::str::FromStr+ToString>(v: &Value) -> Result<T,String> {
    let s=string(v)?;
    let n=s.parse::<T>().map_err(|_|"Invalid drop identity number")?;
    if n.to_string()!=s {return Err("Noncanonical drop identity number".into());}
    Ok(n)
}
impl Drop {
    pub(super) fn read(mut input: impl BufRead) -> Result<Self,String> {
        let mut line=Vec::new();
        // The stdin lock's underlying buffer is shared with task_control.
        // Consume exactly one LF-terminated bounded record, no subsequent
        // pause/resume/cancel command, before the command reader starts.
        input.by_ref().take(MAX_RECORD+1).read_until(b'\n',&mut line).map_err(|e|e.to_string())?;
        if line.last()!=Some(&b'\n') || line.len() as u64 > MAX_RECORD {
            return Err("Invalid or oversized drop receipt".into());
        }
        let v:Value=serde_json::from_slice(&line).map_err(|_|"Invalid drop receipt JSON")?;
        Self::parse(&v)
    }
    fn parse(v: &Value) -> Result<Self,String> {
        let root=object(v,&["op","destination","sources"])?;
        let op=string(&root["op"])?;
        if !matches!(op,"copy"|"move"|"link") {return Err("Invalid drop operation".into());}
        let dest=object(&root["destination"],&["path","dev","ino","mode"])?;
        let path=absolute(&dest["path"])?;
        let dev=number(&dest["dev"])?;
        let ino=number(&dest["ino"])?;
        let mode=number(&dest["mode"])?;
        let sources=root["sources"].as_array().ok_or("Invalid drop sources")?;
        if sources.is_empty() || sources.len()>MAX_SOURCES {return Err("Invalid drop source count".into());}
        let mut known=HashSet::with_capacity(sources.len());
        let mut paths=Vec::with_capacity(sources.len());let mut identities=Vec::with_capacity(sources.len());
        for v in sources {
            let s=object(v,&["path","identity"])?;
            let p=absolute(&s["path"])?;
            let identity=string(&s["identity"])?;
            if Path::new(p).file_name().is_none() || !known.insert(PathBuf::from(p)) ||
                identity.len()>160 {
                return Err("Invalid or duplicate drop source".into());
            }
            paths.push(p.to_owned());identities.push(identity.to_owned());
        }
        Ok(Self{op:op.to_owned(),dest:path.to_owned(),paths,identities,dev,ino,mode})
    }
    pub(super) fn destination_identity(&self)->(u64,u64,u32) {(self.dev,self.ino,self.mode)}
    pub(super) fn source_identity(&self,i:usize)->&str {&self.identities[i]}
    fn check_dest(&self) -> Result<(),String> {
        let p=Path::new(&self.dest);
        let m=fs::symlink_metadata(p).map_err(|e|e.to_string())?;
        if !m.is_dir() || m.dev()!=self.dev || m.ino()!=self.ino || m.mode()!=self.mode ||
            fs::canonicalize(p).ok().as_deref()!=Some(p) {
            return Err("Drop destination changed".into());
        }
        Ok(())
    }
    pub(super) fn check_one(&self,i:usize) -> Result<(),String> {
        self.check_dest()?;
        let p=Path::new(self.paths.get(i).ok_or("Invalid drop source index")?);
        let source=fs::symlink_metadata(p).map_err(|e|e.to_string())?;
        if p.file_name().is_none() || !(source.is_file()||source.is_dir()||source.file_type().is_symlink()) {
            return Err("Unsupported drop source".into());
        }
        if undo::identity(p)?!=self.identities[i] {return Err("Drop source changed".into());}
        if source.is_dir() {
            let canonical=fs::canonicalize(p).map_err(|e|e.to_string())?;
            if Path::new(&self.dest).starts_with(&canonical) {
                return Err("Cannot drop a directory into itself or its descendants".into());
            }
        }
        if self.op=="move" && p.parent().and_then(|p|fs::canonicalize(p).ok()).as_deref()==Some(Path::new(&self.dest)) {
            return Err("Move to the same folder is not a drop operation".into());
        }
        Ok(())
    }
    pub(super) fn check_all(&self) -> Result<(),String> {
        for i in 0..self.paths.len() {self.check_one(i)?;}
        Ok(())
    }
    pub(super) fn read_stdin() -> Result<Self,String> {Self::read(io::stdin().lock())}
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    struct Fixture(PathBuf);
    impl Fixture {
        fn new()->Self{
            let parent=std::env::current_dir().unwrap().join(".tmp");
            fs::create_dir_all(&parent).unwrap();
            let now=std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
            let p=parent.join(format!("drop-ingress-{}-{now}",std::process::id()));
            fs::create_dir(&p).unwrap();Self(fs::canonicalize(p).unwrap())
        }
    }
    impl std::ops::Drop for Fixture {fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}
    fn receipt(op:&str,p:&Path,d:&Path)->Value{
        let m=fs::symlink_metadata(d).unwrap();
        json!({"op":op,"destination":{"path":d,"dev":m.dev().to_string(),"ino":m.ino().to_string(),"mode":m.mode().to_string()},
           "sources":[{"path":p,"identity":undo::identity(p).unwrap()}]})
    }
    #[test]
    fn exact_receipt_rejects_stale_source_and_destination() {
        let f=Fixture::new();let s=f.0.join("source");let d=f.0.join("dest");
        fs::write(&s,b"one").unwrap();fs::create_dir(&d).unwrap();
        for op in ["copy","move","link"] {
            let value=receipt(op,&s,&d);let r=Drop::parse(&value).unwrap();
            assert!(r.check_all().is_ok());
        }
        let r=Drop::parse(&receipt("move",&s,&d)).unwrap();
        fs::rename(&s,f.0.join("old-source")).unwrap();fs::write(&s,b"two").unwrap();
        assert!(r.check_one(0).is_err());
        let r=Drop::parse(&receipt("link",&s,&d)).unwrap();
        fs::rename(&d,f.0.join("old-dest")).unwrap();fs::create_dir(&d).unwrap();
        assert!(r.check_all().is_err());
        assert_eq!(fs::read(&s).unwrap(),b"two");assert_eq!(fs::read_dir(&d).unwrap().count(),0);
    }
    #[test]
    fn exact_framing_invalid_shape_duplicates_and_same_folder_move() {
        let f=Fixture::new();let s=f.0.join("source");fs::write(&s,b"one").unwrap();
        let value=receipt("copy",&s,&f.0);
        let raw=format!("{}\nresume 1\n",value);
        let mut stream=io::Cursor::new(raw.as_bytes());
        assert!(Drop::read(&mut stream).unwrap().check_all().is_ok());
        let mut rest=String::new();stream.read_to_string(&mut rest).unwrap();assert_eq!(rest,"resume 1\n");
        assert!(Drop::read(io::Cursor::new(value.to_string())).is_err());
        assert!(Drop::parse(&receipt("move",&s,&f.0)).unwrap().check_all().is_err());
        let mut invalid=value.clone();invalid["destination"]["ino"]=json!(1);
        assert!(Drop::parse(&invalid).is_err());
        let mut invalid=value.clone();invalid["extra"]=json!(true);assert!(Drop::parse(&invalid).is_err());
        let mut invalid=value.clone();invalid["sources"]=json!([value["sources"][0],value["sources"][0]]);
        assert!(Drop::parse(&invalid).is_err());
        let huge=vec![b'x';MAX_RECORD as usize+1];assert!(Drop::read(io::Cursor::new(huge)).is_err());
    }
    #[test]
    fn backend_rejects_special_source_and_directory_descendant() {
        let f=Fixture::new();
        let parent=f.0.join("parent");let child=parent.join("child");
        fs::create_dir_all(&child).unwrap();
        for op in ["copy","move","link"] {
            assert!(Drop::parse(&receipt(op,&parent,&child)).unwrap().check_all().is_err());
            assert!(Drop::parse(&receipt(op,&parent,&parent)).unwrap().check_all().is_err());
        }
        let fifo=f.0.join("fifo");
        use std::os::unix::ffi::OsStrExt;
        let p=std::ffi::CString::new(fifo.as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe{libc::mkfifo(p.as_ptr(),0o600)},0);
        assert!(Drop::parse(&receipt("copy",&fifo,&child)).unwrap().check_all().is_err());
        assert!(Drop::parse(&receipt("move",&fifo,&child)).unwrap().check_all().is_err());
        assert!(Drop::parse(&receipt("link",&fifo,&child)).unwrap().check_all().is_err());
        let dangling=f.0.join("dangling");
        std::os::unix::fs::symlink("missing",&dangling).unwrap();
        assert!(Drop::parse(&receipt("link",&dangling,&child)).unwrap().check_all().is_ok());
    }
}
