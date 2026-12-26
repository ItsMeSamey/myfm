//! Cleanup-only handoff for accepted bounded archive exports when their GUI
//! owner exits before the original recipient lease expires. No new export,
//! daemon, cache, filesystem polling, or privileged operation is admitted.
use serde_json::Value;
use std::{
    fs::{self, File, Metadata, OpenOptions},
    io::{self, Write},
    os::{fd::AsRawFd, unix::fs::{MetadataExt, OpenOptionsExt}},
    path::{Path, PathBuf},
    time::{Duration,Instant},
};

const MAX_LEASES: usize = 8;
const MAX_RECORD_BYTES: usize = 64 * 1024;
const MAX_REMAINING_MS: u64 = 30 * 60 * 1000;
const TMPFS_MAGIC: i64 = 0x0102_1994; // linux/magic.h

fn now_ms() -> Result<u64, String> {
    let mut clock = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut clock) } != 0 {
        return Err(format!("Cannot read monotonic lease clock: {}", io::Error::last_os_error()));
    }
    if clock.tv_sec < 0 || !(0..1_000_000_000).contains(&clock.tv_nsec) {
        return Err("Invalid monotonic lease clock".into());
    }
    (clock.tv_sec as u64).checked_mul(1000)
        .and_then(|n| n.checked_add(clock.tv_nsec as u64 / 1_000_000))
        .ok_or_else(|| "Monotonic lease clock overflow".into())
}

fn identity(meta: &Metadata) -> String {
    format!("{}:{}:{}:{}:{}:{}", meta.dev(), meta.ino(), meta.ctime(),
            meta.ctime_nsec(), meta.size(), meta.mode())
}
fn parent_identity(meta: &Metadata) -> String {
    format!("{}:{}", meta.dev(), meta.ino())
}
fn private_directory(meta: &Metadata) -> bool {
    meta.is_dir() && meta.uid() == unsafe { libc::geteuid() } && meta.mode() & 0o7777 == 0o700
}
fn open_parent(path: &Path) -> Result<File, String> {
    OpenOptions::new().read(true)
        .custom_flags(libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(path).map_err(|e| e.to_string())
}
fn metadata(file: &File) -> Result<Metadata, String> {file.metadata().map_err(|e| e.to_string())}
// Only the application's exact runtime directory or normal temporary
// directory is admitted, not an arbitrary parent containing a matching
// name. The latter can be an owned private TMPDIR or a trusted root-owned
// sticky temp directory; no same-user isolation claim is made.
fn known_parent(path:&Path, file:&File, meta:&Metadata) -> bool {
    if !meta.is_dir(){return false;}
    let runtime=std::env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from);
    if runtime.as_deref()==Some(path)&&private_directory(meta) {
        let mut fs=std::mem::MaybeUninit::<libc::statfs>::uninit();
        if unsafe {libc::fstatfs(file.as_raw_fd(),fs.as_mut_ptr())}==0 &&
            (unsafe {fs.assume_init().f_type} as i64)==TMPFS_MAGIC {return true;}
    }
    path==std::env::temp_dir() &&
        (private_directory(meta)||(meta.uid()==0&&meta.mode()&0o7777==0o1777))
}
fn canonical(path: &Path) -> Result<(), String> {
    if path.canonicalize().map_err(|e| e.to_string())? != path {
        return Err("Archive export path moved or is not canonical".into());
    }
    Ok(())
}

struct Record {
    path: PathBuf,
    identity: String,
    parent: String,
    deadline: u64,
}
fn parse(raw: &str, now: u64) -> Result<Vec<Record>, String> {
    if raw.len() > MAX_RECORD_BYTES {
        return Err("Archive retirement manifest too large".into());
    }
    let rows:Value=serde_json::from_str(raw).map_err(|e| e.to_string())?;
    let rows=rows.as_array().ok_or("Invalid archive retirement manifest")?;
    if rows.is_empty() || rows.len()>MAX_LEASES {
        return Err("Invalid archive retirement lease count".into());
    }
    let mut records=Vec::<Record>::with_capacity(rows.len());
    for row in rows {
        let obj=row.as_object().ok_or("Invalid archive retirement record")?;
        if obj.len()!=4{return Err("Invalid archive retirement record fields".into());}
        let field=|name|obj.get(name).and_then(Value::as_str).ok_or_else(||format!("Missing archive retirement {name}"));
        let name=field("path")?;
        let path=PathBuf::from(name);
        let suffix=path.file_name().and_then(|s|s.to_str()).and_then(|s|s.strip_prefix("myfm-drag-"));
        if name.len()>4096 || name.contains('\0') || !path.is_absolute() ||
            !suffix.is_some_and(|s| s.len()==6 && s.bytes().all(|b|b.is_ascii_alphanumeric())) ||
            records.iter().any(|r|r.path==path)
        {
            return Err("Invalid or repeated private archive export path".into());
        }
        let identity=field("identity")?;
        let parent=field("parent")?;
        let deadline=field("deadline")?.parse::<u64>().map_err(|_|"Invalid archive retirement deadline")?;
        if identity.len()>160 || parent.len()>48 || deadline==0 || deadline>now.saturating_add(MAX_REMAINING_MS) {
            return Err("Invalid archive retirement identity or deadline".into());
        }
        records.push(Record{path,identity:identity.to_owned(),parent:parent.to_owned(),deadline});
    }
    Ok(records)
}

struct Lease {
    record:Record,
    parent:File,
    root:File,
    root_meta:Metadata,
}
impl Lease {
    fn pin(record:Record) -> Result<Self,String> {
        canonical(&record.path)?;
        let parent_path=record.path.parent().ok_or("Invalid export parent")?;
        let parent=open_parent(parent_path)?;
        let base=metadata(&parent)?;
        if parent_identity(&base)!=record.parent||!known_parent(parent_path,&parent,&base) {
            return Err("Archive export parent changed or is not a known private temp root".into());
        }
        let root=crate::delete::open_child(&parent,record.path.file_name().ok_or("Invalid export name")?)?;
        let root_meta=metadata(&root)?;
        if !private_directory(&root_meta)||identity(&root_meta)!=record.identity {
            return Err("Archive export identity changed before handoff".into());
        }
        // Pin descriptors before any sleep; a deleted inode cannot be
        // reused to authorize a new directory under the original name.
        Ok(Self{record,parent,root,root_meta})
    }
    fn verify_named(&self) -> Result<(),String> {
        let path=&self.record.path;
        canonical(path)?;
        let parent_path=path.parent().ok_or("Invalid export parent")?;
        let named_parent=open_parent(parent_path)?;
        let named_meta=metadata(&named_parent)?;
        if parent_identity(&named_meta)!=self.record.parent ||
            !known_parent(parent_path,&named_parent,&named_meta)||
            parent_identity(&metadata(&self.parent)?)!=self.record.parent {
            return Err("Archive export parent moved or replaced".into());
        }
        let root=crate::delete::open_child(&self.parent,path.file_name().ok_or("Invalid export name")?)?;
        let held=metadata(&self.root)?;
        let named=metadata(&root)?;
        if !private_directory(&held)||!private_directory(&named)||
            identity(&held)!=self.record.identity||identity(&named)!=self.record.identity {
            return Err("Archive export changed during lease".into());
        }
        Ok(())
    }
    fn retire(self) -> Result<(),RetirementFailure> {
        let deadline=Instant::now()+Duration::from_secs(30);
        self.verify_named().map_err(|_|RetirementFailure::Refused)?;
        // Includes same-device bind mounts; openat2 on every child also
        // refuses a mount appearing after this preflight.
        crate::delete::guard_mounts(&self.record.path).map_err(|_|RetirementFailure::Refused)?;
        self.verify_named().map_err(|_|RetirementFailure::Refused)?;
        crate::delete::remove_pinned_private_directory(&self.parent,
            self.record.path.file_name().ok_or(RetirementFailure::Refused)?,&self.root_meta,deadline)
            .map_err(|_|RetirementFailure::Incomplete)
    }
}
enum RetirementFailure {Refused,Incomplete}
pub(crate) fn run(raw:&str)->Result<(),String>{
    let records=parse(raw,now_ms()?)?;
    let mut leases=Vec::with_capacity(records.len());
    let mut refused=0;
    let mut incomplete=0;
    for record in records {
        match Lease::pin(record) {
            Ok(lease)=>leases.push(lease),
            Err(_)=>{refused+=1;}
        }
    }
    // A direct synthetic fixture may observe admission, before performing
    // a replacement race. The GUI sends stdout to /dev/null; a lost receipt
    // cannot make cleanup early or panic the helper.
    {
        let mut out=io::stdout().lock();
        let _=writeln!(out,"ARCHIVE_RETIRE_ADMITTED {}",leases.len());
        let _=out.flush();
    }
    leases.sort_by_key(|l|l.record.deadline);
    for lease in leases {
        loop {
            let now=now_ms()?;
            if now>=lease.record.deadline {break;}
            std::thread::sleep(Duration::from_millis(lease.record.deadline-now));
        }
        match lease.retire(){
            Ok(())=>{},
            Err(RetirementFailure::Refused)=>refused+=1,
            Err(RetirementFailure::Incomplete)=>incomplete+=1,
        }
    }
    if refused>0||incomplete>0 {
        Err(format!("{refused} archive export retirement(s) refused before traversal; {incomplete} incomplete checked cleanup(s), residual entries preserved"))
    }else{Ok(())}
}
