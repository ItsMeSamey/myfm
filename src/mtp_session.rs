//! A single opened MTP device session. Android object handles are session
//! scoped; never reopen a device behind an existing handle or retry transfers.
use super::Entry;
mod tree;
use serde_json::Value;
use std::{
    collections::HashMap,
    ffi::{CStr, CString, c_char, c_void},
    fs::{self, File, OpenOptions},
    io::{self, BufRead, Read, Write},
    os::{
        fd::{AsRawFd, FromRawFd},
        unix::{
            ffi::OsStrExt,
            fs::{MetadataExt, OpenOptionsExt},
        },
    },
    path::{Path, PathBuf},
    ptr::NonNull,
    time::{Duration, Instant},
};
const ROOT: u32 = u32::MAX;
const MAX_ROWS: usize = 1_000_000;
const MAX_ARENA: usize = 32 * 1024 * 1024;
const MAX_VISITED: usize = 4096;
const MAX_COMMAND: usize = 128 * 1024;
const OK: u32 = 0;
const ERROR: u32 = 1;
const LOST: u32 = 2;
const PROGRESS: u32 = 3;
const LISTING_BATCH: u32 = 4;
const MAX_TICKETS: usize = 1024;
const MAX_NAME: usize = 1024;
#[repr(C)]
struct ExpectedObject {
    name: *const c_char,
    size: u64,
    mtime: i64,
    folder: u32,
}
unsafe extern "C" {
    fn mtp_session_install_cancel();
    fn mtp_session_cancelled() -> i32;
    fn mtp_session_open(bus: u32, dev: u32) -> *mut c_void;
    fn mtp_session_close(handle: *mut c_void);
    fn mtp_session_request(
        handle: *mut c_void,
        storage: u32,
        parent: u32,
        op: u32,
        fd: i32,
        name: *const c_char,
        size: u64,
        expected_parent: u32,
        expected: *const ExpectedObject,
        progress: Option<extern "C" fn(*mut c_void, u64, u64) -> i32>,
        progress_ctx: *mut c_void,
        emit: extern "C" fn(*mut c_void, *const c_char, u64, i64, u32, u32) -> i32,
        ctx: *mut c_void,
    ) -> i32;
}
struct Device(NonNull<c_void>);
impl Drop for Device {
    fn drop(&mut self) {
        unsafe { mtp_session_close(self.0.as_ptr()) }
    }
}
#[derive(Default)]
struct Rows {
    entries: Vec<Entry>,
    names: Vec<u8>,
    overflow: bool,
}
extern "C" fn emit(
    ctx: *mut c_void,
    name: *const c_char,
    size: u64,
    mtime: i64,
    flags: u32,
    id: u32,
) -> i32 {
    if ctx.is_null() || name.is_null() {
        return 1;
    }
    let rows = unsafe { &mut *ctx.cast::<Rows>() };
    if rows.overflow {
        return 1;
    }
    let bytes = unsafe { CStr::from_ptr(name) }.to_bytes();
    if bytes.is_empty()
        || rows.entries.len() >= MAX_ROWS
        || bytes.len() > MAX_ARENA.saturating_sub(rows.names.len())
        || rows.entries.try_reserve(1).is_err()
        || rows.names.try_reserve(bytes.len()).is_err()
    {
        rows.overflow = true;
        return 1;
    }
    rows.entries.push(Entry {
        size,
        mtime,
        offset: rows.names.len() as u32,
        len: bytes.len() as u32,
        flags,
        reserved: id,
    });
    rows.names.extend_from_slice(bytes);
    0
}
// The normal scan receipt remains authoritative. Only navigation explicitly
// opts into early display batches; mutation/preflight scans are unchanged.
struct ListingStream<'a> {
    id: u64,
    out: &'a mut dyn Write,
    first: usize,
    last: Option<Instant>,
    failed: bool,
}
struct ListingContext<'a,'b> {
    rows: Rows,
    stream: &'a mut ListingStream<'b>,
}
extern "C" fn listing_emit(ctx:*mut c_void,name:*const c_char,size:u64,mtime:i64,flags:u32,id:u32)->i32 {
    if ctx.is_null(){return 1;}
    let c=unsafe{&mut *ctx.cast::<ListingContext<'_,'_>>()};
    if c.stream.failed{return 1;}
    if emit((&mut c.rows as *mut Rows).cast(),name,size,mtime,flags,id)!=0{return 1;}
    let now=Instant::now();
    let len=c.rows.entries.len();
    // First row immediately; later batches bounded by count and time on
    // arriving rows. Never require a timer thread or concurrent MTP request.
    if len-c.stream.first>=128 || c.stream.last.is_none_or(|t|now.duration_since(t)>=Duration::from_millis(40)){
        c.stream.failed=write_listing_range(c.stream.out,c.stream.id,LISTING_BATCH,&c.rows,c.stream.first,len).is_err();
        if c.stream.failed{return 1;}
        c.stream.first=len;
        c.stream.last=Some(now);
    }
    0
}
fn write_listing_range(out:&mut dyn Write,id:u64,status:u32,rows:&Rows,first:usize,end:usize)->io::Result<()> {
    let entries=&rows.entries[first..end];
    let start=entries.first().map_or(0,|e|e.offset as usize);
    let last=entries.last().map_or(start,|e|e.offset as usize+e.len as usize);
    let names=&rows.names[start..last];
    let len=4+32*entries.len()+names.len();
    out.write_all(&id.to_le_bytes())?;
    out.write_all(&status.to_le_bytes())?;
    out.write_all(&(len as u32).to_le_bytes())?;
    out.write_all(&(entries.len() as u32).to_le_bytes())?;
    for e in entries {
        out.write_all(&e.size.to_le_bytes())?;
        out.write_all(&e.mtime.to_le_bytes())?;
        for n in [e.offset-start as u32,e.len,e.flags,e.reserved]{out.write_all(&n.to_le_bytes())?;}
    }
    out.write_all(names)?;
    out.flush()
}
struct Progress<'a> {
    id: u64,
    out: &'a mut dyn Write,
    last: Option<Instant>,
    failed: bool,
}
extern "C" fn progress_emit(ctx: *mut c_void, sent: u64, total: u64) -> i32 {
    let p = unsafe { &mut *ctx.cast::<Progress<'_>>() };
    if p.failed { return 1; }
    let now = Instant::now();
    if p.last.is_some_and(|last| now.duration_since(last) < Duration::from_millis(100)) {
        return i32::from(p.failed);
    }
    p.last = Some(now);
    let mut frame = [0u8; 32];
    frame[..8].copy_from_slice(&p.id.to_le_bytes());
    frame[8..12].copy_from_slice(&PROGRESS.to_le_bytes());
    frame[12..16].copy_from_slice(&16u32.to_le_bytes());
    frame[16..24].copy_from_slice(&sent.to_le_bytes());
    frame[24..].copy_from_slice(&total.to_le_bytes());
    p.failed = p.out.write_all(&frame).and_then(|_| p.out.flush()).is_err();
    i32::from(p.failed)
}
impl Device {
    fn scan_streaming(&self,storage:u32,parent:u32,id:u64,out:&mut dyn Write)->Result<Rows,(u32,String)>{
        let mut stream=ListingStream{id,out,first:0,last:None,failed:false};
        let mut context=ListingContext{rows:Rows::default(),stream:&mut stream};
        let r=unsafe{mtp_session_request(self.0.as_ptr(),storage,parent,0,-1,std::ptr::null(),0,ROOT,std::ptr::null(),None,std::ptr::null_mut(),
            listing_emit,(&mut context as *mut ListingContext<'_,'_>).cast())};
        let rows=context.rows;
        if r == -2 || stream.failed{return Err((LOST,"MTP device session lost or cancelled; reopen device from its root".into()));}
        if rows.overflow{return Err(rejected("MTP directory exceeds bounded listing capacity"));}
        if r!=0{return Err(rejected("MTP directory listing failed; incomplete entries are not admitted"));}
        Ok(rows)
    }
    fn request(
        &self, storage: u32, parent: u32, op: u32, fd: i32,
        name: Option<&CStr>, size: u64,
    ) -> Result<Rows, (u32, String)> {
        self.request_checked(storage, parent, op, fd, name, size, ROOT, None, None)
    }
    fn request_checked(
        &self,
        storage: u32,
        parent: u32,
        op: u32,
        fd: i32,
        name: Option<&CStr>,
        size: u64,
        expected_parent: u32,
        expected: Option<&Receipt>,
        mut progress: Option<&mut Progress<'_>>,
    ) -> Result<Rows, (u32, String)> {
        let mut rows = Rows::default();
        let expected_name=expected.map(|r|CString::new(r.name.as_slice()))
            .transpose().map_err(|_|rejected("Invalid MTP receipt filename"))?;
        let native_expected=expected.zip(expected_name.as_ref()).map(|(r,n)|ExpectedObject{
            name:n.as_ptr(),size:r.size,mtime:r.mtime,folder:u32::from(r.folder),
        });
        let progress_ctx = progress.as_deref_mut()
            .map_or(std::ptr::null_mut(), |p| (p as *mut Progress<'_>).cast());
        let r = unsafe {
            mtp_session_request(
                self.0.as_ptr(),
                storage,
                parent,
                op,
                fd,
                name.map_or(std::ptr::null(), CStr::as_ptr),
                size,
                expected_parent,
                native_expected.as_ref().map_or(std::ptr::null(),|r|r as *const _),
                progress.as_ref().map(|_| progress_emit as extern "C" fn(*mut c_void, u64, u64) -> i32),
                progress_ctx,
                emit,
                (&mut rows as *mut Rows).cast(),
            )
        };
        if r == -2 || progress.is_some_and(|p| p.failed) {
            return Err((
                LOST,
                "MTP device session lost or cancelled; reopen device from its root".into(),
            ));
        }
        if rows.overflow {
            return Err((
                ERROR,
                "MTP directory exceeds bounded listing capacity".into(),
            ));
        }
        if r == -4 {
            return Err(rejected("MTP storage is read-only for this operation"));
        }
        if r == -3 {
            return Err(rejected("MTP folder is not empty; recursive deletion is not supported"));
        }
        if r != 0 {
            return Err((
                ERROR,
                "MTP operation failed; no partial listing or automatic transfer retry".into(),
            ));
        }
        Ok(rows)
    }
}
fn location(uri: &str) -> Option<Vec<u32>> {
    let ids = uri
        .strip_prefix("mtp:/")?
        .split('/')
        .map(str::parse::<u32>)
        .collect::<Result<Vec<_>, _>>()
        .ok()?;
    if !(2..=128).contains(&ids.len()) || ids.contains(&0) {
        None
    } else {
        Some(ids)
    }
}
fn invalid_sorted_ids(ids: &[u32]) -> bool {
    ids.first()==Some(&0) || ids.last()==Some(&ROOT)
        || ids.windows(2).any(|pair| pair[0]==pair[1])
}
#[derive(Clone, PartialEq, Eq, Debug)]
struct Receipt {
    storage: u32,
    parent: u32,
    id: u32,
    size: u64,
    mtime: i64,
    folder: bool,
    name: Vec<u8>,
}
impl Rows {
    fn name(&self, e: &Entry) -> &[u8] {
        &self.names[e.offset as usize..e.offset as usize + e.len as usize]
    }
    fn receipt(&self, storage: u32, parent: u32, id: u32) -> Option<Receipt> {
        let e = self.entries.iter().find(|e| e.reserved == id)?;
        let name = self.name(e);
        if name.len() > MAX_NAME { return None; }
        Some(Receipt {storage, parent, id, size:e.size, mtime:e.mtime,
            folder:e.flags & 1 != 0, name:name.to_vec()})
    }
    fn verify_mutation_listing(&self) -> Result<(), (u32,String)> {
        let mut ids = Vec::new();
        ids.try_reserve_exact(self.entries.len()).map_err(|_| rejected("MTP listing too large to verify safely"))?;
        ids.extend(self.entries.iter().map(|e|e.reserved));
        ids.sort_unstable();
        if invalid_sorted_ids(&ids) { return Err(rejected("MTP listing contains ambiguous object IDs")); }
        Ok(())
    }
    fn check_name(&self, name: &str, except: Option<u32>) -> Result<(), (u32,String)> {
        for e in &self.entries {
            if except == Some(e.reserved) {continue;}
            let old = std::str::from_utf8(self.name(e))
                .map_err(|_| rejected("MTP folder has invalid filename encoding; cannot safely check collision"))?;
            if old.eq_ignore_ascii_case(name) || old.chars().flat_map(char::to_lowercase)
                .eq(name.chars().flat_map(char::to_lowercase)) {
                return Err(rejected("A file or folder with that name already exists on the device"));
            }
        }
        Ok(())
    }
}
fn basename(name:&str) -> Result<CString,(u32,String)> {
    if name.is_empty() || name.len()>MAX_NAME || name=="." || name==".."
        || name.chars().any(|c| c=='/' || c=='\\' || c.is_control()) {
        return Err(rejected("Invalid MTP file or folder name"));
    }
    CString::new(name).map_err(|_| rejected("Invalid MTP file or folder name"))
}
#[derive(Default)]
struct Admission {
    storages: Vec<u32>,
    visited: HashMap<(u32, u32), u32>,
    latest: Option<(u32, u32)>,
    folders: Vec<u32>,
    files: Vec<(u32, u64)>,
    latest_rows: Option<Rows>,
    tickets: HashMap<u64, Receipt>,
    next_ticket: u64,
}
impl Admission {
    fn allowed_dir(&self, ids: &[u32]) -> bool {
        if ids.len() == 2 {
            return true;
        }
        let storage = ids[2];
        if self.storages.binary_search(&storage).is_err() {
            return false;
        }
        let mut parent = ROOT;
        for (i, &child) in ids[3..].iter().enumerate() {
            if self.visited.get(&(storage, child)) == Some(&parent) {
                parent = child;
                continue;
            }
            if i + 4 == ids.len()
                && self.latest == Some((storage, parent))
                && self.folders.binary_search(&child).is_ok()
            {
                parent = child;
                continue;
            }
            return false;
        }
        true
    }
    fn parent(ids: &[u32]) -> u32 {
        if ids.len() > 3 {
            *ids.last().unwrap()
        } else {
            ROOT
        }
    }
    fn update(&mut self, ids: &[u32], rows: &Rows) -> Result<(), (u32, String)> {
        self.invalidate_listing();
        if ids.len() == 2 {
            self.storages.clear();
            self.storages
                .extend(rows.entries.iter().map(|e| e.reserved));
            self.storages.sort_unstable();
            if invalid_sorted_ids(&self.storages) {
                self.storages.clear();
                self.visited.clear();
                self.tickets.clear();
                return Err(rejected("MTP directory returned invalid or duplicate object handles"));
            }
            self.visited
                .retain(|&(storage, _), _| self.storages.binary_search(&storage).is_ok());
            self.tickets.retain(|_,r|self.storages.binary_search(&r.storage).is_ok());
            return Ok(());
        }
        let storage = ids[2];
        let parent = Self::parent(ids);
        for e in &rows.entries {
            if e.flags & 1 != 0 {
                self.folders.push(e.reserved)
            } else {
                self.files.push((e.reserved, e.size))
            }
        }
        self.folders.sort_unstable();
        self.files.sort_unstable_by_key(|entry| entry.0);
        // Validate using the sorted vectors admission already needs. No
        // per-listing extra ID arena or second sort just to spot duplicates.
        let mut file_ids=self.files.iter().map(|entry| entry.0).peekable();
        let mut cross=false;
        for &folder in &self.folders {
            while file_ids.peek().is_some_and(|&file| file<folder) { file_ids.next(); }
            if file_ids.peek()==Some(&folder) { cross=true; break; }
        }
        if invalid_sorted_ids(&self.folders)
            || self.files.first().is_some_and(|entry| entry.0==0)
            || self.files.last().is_some_and(|entry| entry.0==ROOT)
            || self.files.windows(2).any(|pair| pair[0].0==pair[1].0)
            || cross
        {
            self.folders.clear();
            self.files.clear();
            return Err(rejected("MTP directory returned invalid or duplicate object handles"));
        }
        // Remove visited immediate children that disappeared from this listing.
        self.visited.retain(|&(s, child), &mut p| {
            s != storage || p != parent || self.folders.binary_search(&child).is_ok()
        });
        if ids.len() > 3 {
            if self.visited.len() >= MAX_VISITED {
                self.visited.clear();
                for pair in ids[3..].windows(2) {
                    self.visited.insert((storage, pair[1]), pair[0]);
                }
                self.visited.insert((storage, ids[3]), ROOT);
            } else {
                let prior = if ids.len() > 4 {
                    ids[ids.len() - 2]
                } else {
                    ROOT
                };
                self.visited.insert((storage, parent), prior);
            }
        }
        self.latest = Some((storage, parent));
        Ok(())
    }
    fn admitted_size(&self, ids: &[u32]) -> Option<u64> {
        if ids.len() != 4 || !self.latest.is_some_and(|(s, _)| s == ids[2]) {
            return None;
        }
        self.files.binary_search_by_key(&ids[3], |entry| entry.0)
            .ok().map(|i| self.files[i].1)
    }
    fn allowed_put(&self, ids: &[u32]) -> bool {
        ids.len() >= 3 && self.allowed_dir(ids) && self.latest == Some((ids[2], Self::parent(ids)))
    }
    fn invalidate_listing(&mut self) {
        self.latest = None;
        self.latest_rows = None;
        self.folders.clear();
        self.files.clear();
    }
    fn object(&self, ids: &[u32], ticket: Option<u64>) -> Option<Receipt> {
        if ids.len()!=4 { return None; }
        if let Some(ticket)=ticket {
            let r=self.tickets.get(&ticket)?;
            return (r.storage==ids[2] && r.id==ids[3]).then(||r.clone());
        }
        let (storage,parent)=self.latest?;
        if storage!=ids[2] {return None;}
        self.latest_rows.as_ref()?.receipt(storage,parent,ids[3])
    }
    fn pin(&mut self, ids:&[u32]) -> Result<u64,(u32,String)> {
        let receipt=self.object(ids,None)
            .ok_or_else(||rejected("Only objects in the current MTP folder can be pinned"))?;
        if self.tickets.len()>=MAX_TICKETS {
            return Err(rejected("MTP clipboard ticket limit reached; release old tickets or reopen the device"));
        }
        self.next_ticket=self.next_ticket.checked_add(1).ok_or_else(||rejected("MTP ticket counter exhausted"))?;
        let ticket=self.next_ticket;
        self.tickets.insert(ticket,receipt);
        Ok(ticket)
    }
    fn forget_object(&mut self, receipt:&Receipt) {
        self.tickets.retain(|_,r|r.storage!=receipt.storage||r.id!=receipt.id);
        if receipt.folder {
            self.visited.remove(&(receipt.storage,receipt.id));
        }
    }
}
struct Stage(PathBuf);
impl Drop for Stage {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}
fn rejected(s: impl Into<String>) -> (u32, String) {
    (ERROR, s.into())
}
fn download(device: &Device, ids: &[u32], expected: u64, dest: &Path, stage: &Path, receipt:Option<&Receipt>, progress: Option<&mut Progress<'_>>) -> Result<Option<String>, (u32, String)> {
    // Stage is a caller-tracked unique sibling so a killed worker cannot leave
    // a partial user-visible file. Neither local existing file is overwritten.
    let private = stage
        .parent()
        .ok_or_else(|| rejected("Invalid private download directory"))?;
    if !dest.is_absolute()
        || !stage.is_absolute()
        || dest == stage
        || private.parent() != dest.parent()
        || !private
            .file_name()
            .is_some_and(|n| n.as_bytes().starts_with(b".myfm-mtp-"))
        || stage.file_name() != Some(std::ffi::OsStr::new("payload.part"))
    {
        return Err(rejected("Invalid download staging destination"));
    }
    let meta = fs::symlink_metadata(private).map_err(|e| rejected(e.to_string()))?;
    if !meta.is_dir() || meta.mode() & 0o077 != 0 || meta.uid() != unsafe { libc::geteuid() } {
        return Err(rejected("Download staging directory is not private"));
    }
    if fs::symlink_metadata(dest).is_ok() {
        return Err(rejected("Destination already exists"));
    }
    let file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(stage)
        .map_err(|e| rejected(e.to_string()))?;
    let stage = Stage(stage.to_path_buf());
    device.request_checked(ids[2],ids[3],1,file.as_raw_fd(),None,0,receipt.map_or(ROOT,|r|r.parent),receipt,progress)?;
    let actual = file.metadata().map_err(|e| rejected(e.to_string()))?.len();
    // libmtp permits partially populated metadata (zero), and PTP's 32-bit
    // maximum is also the large-object size placeholder. Preserve those
    // legitimate unknown-size transfers, but never publish a known mismatch.
    if expected != 0 && expected != u32::MAX as u64 && expected != u64::MAX
        && actual != expected
    {
        return Err(rejected(format!(
            "MTP download size changed or is incomplete (expected {expected}, received {actual} bytes); refresh the device folder"
        )));
    }
    let known_size=expected!=0 && expected!=u32::MAX as u64 && expected!=u64::MAX;
    // A ticket get can be used by a cut operation. Only issue a deletion
    // receipt after a known-size file is durably published, and only for
    // the exact opened inode. Unknown metadata remains copy-only.
    let durable=receipt.is_some() && known_size;
    if durable {file.sync_all().map_err(|e|rejected(e.to_string()))?;}
    super::archive::publish(&stage.0, dest).map_err(rejected)?;
    if !durable {return Ok(None);}
    let parent=dest.parent().ok_or_else(||rejected("Missing destination parent"))?;
    File::open(parent).and_then(|d|d.sync_all()).map_err(|e|rejected(e.to_string()))?;
    let original=file.metadata().map_err(|e|rejected(e.to_string()))?;
    let current=fs::symlink_metadata(dest).map_err(|e|rejected(e.to_string()))?;
    let identity=|m:&fs::Metadata|(m.dev(),m.ino(),m.ctime(),m.ctime_nsec(),m.size(),m.mode());
    if !current.is_file()||identity(&original)!=identity(&current)||current.size()!=expected {
        return Err(rejected("Published download changed; do not remove the MTP source"));
    }
    let (dev,ino,ctime,nsec,size,mode)=identity(&current);
    Ok(Some(format!("{dev}:{ino}:{ctime}:{nsec}:{size}:{mode}")))
}
fn fresh_listing(device:&Device, storage:u32, parent:u32)->Result<Rows,(u32,String)> {
    let rows=device.request(storage,parent,0,-1,None,0)?;
    rows.verify_mutation_listing()?;
    Ok(rows)
}
fn validate_receipt(device:&Device, receipt:&Receipt)->Result<Rows,(u32,String)> {
    let rows=fresh_listing(device,receipt.storage,receipt.parent)?;
    if rows.receipt(receipt.storage,receipt.parent,receipt.id).as_ref()!=Some(receipt) {
        return Err(rejected("MTP object changed or disappeared; refresh the source folder"));
    }
    Ok(rows)
}
fn folder_parent(ids:&[u32])->u32 {
    if ids.len()>4 { ids[ids.len()-2] } else { ROOT }
}
fn upload(device: &Device, ids: &[u32], path: &Path, progress:Option<&mut Progress<'_>>, attempted:&mut bool) -> Result<(), (u32, String)> {
    if !path.is_absolute(){return Err(rejected("Upload source must be an absolute local path"));}
    let name_str=path.file_name().and_then(|n|n.to_str()).ok_or_else(||rejected("Invalid upload path"))?;
    let name=basename(name_str)?;
    // Inspect and pin a regular inode before opening for I/O. O_NONBLOCK
    // alone does not make a device-node open safe; retain no-symlink policy.
    let pinned = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(path)
        .map_err(|e| rejected(e.to_string()))?;
    let metadata = pinned.metadata().map_err(|e| rejected(e.to_string()))?;
    if !metadata.is_file() {
        return Err(rejected("Only regular files can be uploaded"));
    }
    let file = File::open(format!("/proc/self/fd/{}", pinned.as_raw_fd()))
        .map_err(|e| rejected(e.to_string()))?;
    drop(pinned);
    let parent=Admission::parent(ids);
    fresh_listing(device,ids[2],parent)?.check_name(name_str,None)?;
    *attempted=true;
    let created=device.request_checked(ids[2],parent,2,file.as_raw_fd(),Some(&name),metadata.len(),folder_parent(ids),None,progress)?;
    let new_id=created.entries.first().filter(|_|created.entries.len()==1)
        .map(|e|e.reserved).ok_or_else(||rejected("Device did not report the new upload's object ID; refresh before retrying"))?;
    // A successful upload must create exactly one matching object with the
    // returned handle and advertised byte length. Never delete an uncertain
    // or partial object.
    let returned=fresh_listing(device,ids[2],parent)?;
    let mut found=returned.entries.iter().filter(|e| returned.name(e)==name_str.as_bytes());
    if !found.next().is_some_and(|e|e.reserved==new_id && e.flags&1==0 && e.size==metadata.len()) || found.next().is_some() {
        return Err(rejected("Upload may have completed, but the device did not confirm its exact size; refresh before retrying"));
    }
    let after=file.metadata().map_err(|e|rejected(e.to_string()))?;
    if (after.len(),after.mtime(),after.mtime_nsec(),after.ctime(),after.ctime_nsec())
       !=(metadata.len(),metadata.mtime(),metadata.mtime_nsec(),metadata.ctime(),metadata.ctime_nsec()){
        return Err(rejected("Local file changed during upload; device copy may be incomplete, refresh before retrying"));
    }
    Ok(())
}
fn response(
    out: &mut impl Write,
    id: u64,
    status: u32,
    message: &[u8],
    rows: Option<&Rows>,
) -> io::Result<()> {
    let len = if let Some(r) = rows {
        4 + 32 * r.entries.len() + r.names.len()
    } else {
        message.len()
    };
    out.write_all(&id.to_le_bytes())?;
    out.write_all(&status.to_le_bytes())?;
    out.write_all(&(len as u32).to_le_bytes())?;
    if let Some(r) = rows {
        out.write_all(&(r.entries.len() as u32).to_le_bytes())?;
        for e in &r.entries {
            out.write_all(&e.size.to_le_bytes())?;
            out.write_all(&e.mtime.to_le_bytes())?;
            for n in [e.offset, e.len, e.flags, e.reserved] {
                out.write_all(&n.to_le_bytes())?
            }
        }
        out.write_all(&r.names)?;
    } else {
        out.write_all(message)?;
    }
    out.flush()
}
fn protocol_output() -> io::Result<File> {
    // Native diagnostics may use stdout at any point of the session. Preserve
    // the original pipe as a separate CLOEXEC fd, then redirect fd1 permanently.
    let fd = unsafe { libc::fcntl(libc::STDOUT_FILENO, libc::F_DUPFD_CLOEXEC, 3) };
    if fd < 0 {
        return Err(io::Error::last_os_error());
    }
    let out = unsafe { File::from_raw_fd(fd) };
    if unsafe { libc::dup2(libc::STDERR_FILENO, libc::STDOUT_FILENO) } < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(out)
}
pub fn run(mount: &str) -> Result<(), String> {
    let endpoint = location(mount)
        .filter(|v| v.len() == 2)
        .ok_or("Invalid MTP session endpoint")?;
    let mut out = io::BufWriter::new(protocol_output().map_err(|e| e.to_string())?);
    unsafe { mtp_session_install_cancel() };
    let Some(device) = NonNull::new(unsafe { mtp_session_open(endpoint[0], endpoint[1]) }) else {
        response(&mut out, 0, LOST, b"MTP device unavailable", None).map_err(|e| e.to_string())?;
        return Ok(());
    };
    let device = Device(device);
    // Do not let a numeric ticket from a previous USB worker accidentally
    // match one in a newly opened session. Keep integers exactly representable
    // in Qt JSON while still using a fresh random 52-bit starting point.
    let mut nonce=[0u8;8];
    File::open("/dev/urandom").and_then(|mut f|f.read_exact(&mut nonce)).map_err(|e|e.to_string())?;
    let mut admission = Admission {next_ticket:u64::from_ne_bytes(nonce)&((1u64<<52)-1),..Admission::default()};
    response(&mut out,0,OK,b"",None).map_err(|e|e.to_string())?;
    let mut tree_plan:Option<tree::DeletePlan>=None;
    let stdin = io::stdin();
    let mut input = stdin.lock();
    let mut line = Vec::new();
    loop {
        line.clear();
        let n = (&mut input)
            .take((MAX_COMMAND + 1) as u64)
            .read_until(b'\n', &mut line)
            .map_err(|e| e.to_string())?;
        if n == 0 || unsafe { mtp_session_cancelled() } != 0 {
            break;
        }
        if n > MAX_COMMAND || line.last() != Some(&b'\n') {
            return Err("MTP session command exceeds bound or is incomplete".into());
        }
        let request: Value =
            serde_json::from_slice(&line).map_err(|_| "Invalid MTP session command")?;
        let id = request["id"]
            .as_u64()
            .filter(|&i| i != 0)
            .ok_or("Missing request id")?;
        let uri = request["uri"].as_str().unwrap_or("");
        let op = request["op"].as_str().unwrap_or("");
        enum Reply { Empty, Rows(Rows), Ticket(u64), Identity(String), Json(Value) }
        let result = (|| -> Result<Reply, (u32, String)> {
            let ids = location(uri)
                .filter(|v| v[..2] == endpoint)
                .ok_or_else(|| rejected("MTP request belongs to a different or invalid session"))?;
            let ticket=match request.get("ticket") {
                None|Some(Value::Null)=>None,
                Some(value)=>Some(value.as_u64().or_else(||value.as_str()?.parse().ok())
                    .filter(|&i|i!=0).ok_or_else(||rejected("Invalid MTP ticket"))?),
            };
            let path=request["path"].as_str().unwrap_or("");
            let wants_progress=request["progress"].as_bool()==Some(true);
            match op {
                "scan" if admission.allowed_dir(&ids) => {
                    let storage=*ids.get(2).unwrap_or(&0);
                    let parent=Admission::parent(&ids);
                    let listing=if request["listing"].as_bool()==Some(true){
                        device.scan_streaming(storage,parent,id,&mut out)
                    }else{device.request(storage,parent,0,-1,None,0)};
                    let rows = match listing {
                        Ok(rows) => rows,
                        Err(error) => {
                            if ids.len()==2 {
                                admission.storages.clear();
                                admission.visited.clear();
                                admission.tickets.clear();
                                tree_plan=None;
                                admission.invalidate_listing();
                            } else if admission.latest==Some((ids[2],Admission::parent(&ids))) {
                                admission.invalidate_listing();
                            }
                            return Err(error);
                        }
                    };
                    if let Err(e)=admission.update(&ids,&rows) {
                        if ids.len()==2 {tree_plan=None;}
                        return Err(e);
                    }
                    if ids.len()==2 {tree_plan=None;}
                    Ok(Reply::Rows(rows))
                }
                "pin" => Ok(Reply::Ticket(admission.pin(&ids)?)),
                "plan-delete-tree" => {
                    let receipt=admission.object(&ids,ticket).ok_or_else(||rejected("MTP folder not admitted in this session"))?;
                    if admission.storages.binary_search(&receipt.storage).is_err(){
                        return Err(rejected("MTP tree storage is no longer admitted"));
                    }
                    tree_plan=None;
                    admission.next_ticket=admission.next_ticket.checked_add(1).ok_or_else(||rejected("MTP plan counter exhausted"))?;
                    let plan=tree::plan_delete(&device,receipt,admission.next_ticket)?;
                    let summary=plan.summary();
                    tree_plan=Some(plan);
                    Ok(Reply::Json(summary))
                }
                "cancel-tree-plan"|"delete-tree" => {
                    let token=ticket.ok_or_else(||rejected("Missing MTP tree plan token"))?;
                    if !tree_plan.as_ref().is_some_and(|p|p.matches(&ids,token)){
                        return Err(rejected("MTP tree plan does not belong to this object/session"));
                    }
                    if op=="cancel-tree-plan" {
                        tree_plan=None;
                        return Ok(Reply::Empty);
                    }
                    if request["confirm"].as_bool()!=Some(true){
                        return Err(rejected("Recursive MTP deletion requires explicit confirmation of the current plan"));
                    }
                    if admission.storages.binary_search(&ids[2]).is_err(){
                        tree_plan=None;
                        return Err(rejected("MTP tree storage is no longer admitted"));
                    }
                    let plan=tree_plan.take().expect("validated plan");
                    plan.invalidate(&mut admission);
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    Ok(Reply::Json(tree::delete_tree(&device,plan,wants_progress.then_some(&mut progress))?))
                }
                "get-tree" => {
                    let receipt=admission.object(&ids,ticket).filter(|r|r.folder)
                        .ok_or_else(||rejected("MTP folder not admitted in this session"))?;
                    if admission.storages.binary_search(&receipt.storage).is_err(){
                        return Err(rejected("MTP tree storage is no longer admitted"));
                    }
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    Ok(Reply::Json(tree::download_tree(&device,receipt,Path::new(path),
                        Path::new(request["stage"].as_str().unwrap_or("")),wants_progress.then_some(&mut progress))?))
                }
                "put-tree" if admission.allowed_put(&ids) => {
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    let mut attempted=false;
                    let result=tree::upload_tree(&device,&ids,Path::new(path),wants_progress.then_some(&mut progress),&mut attempted);
                    if attempted {admission.invalidate_listing();}
                    Ok(Reply::Json(result?))
                }
                "unpin" => {
                    let token=ticket.ok_or_else(||rejected("Missing MTP ticket"))?;
                    admission.object(&ids,Some(token)).ok_or_else(||rejected("Unknown or stale MTP ticket"))?;
                    admission.tickets.remove(&token);
                    Ok(Reply::Empty)
                }
                "get" => {
                    let receipt=if ticket.is_some() {
                        let receipt=admission.object(&ids,ticket).filter(|r|!r.folder)
                            .ok_or_else(||rejected("Unknown or stale MTP file ticket"))?;
                        validate_receipt(&device,&receipt)?;
                        Some(receipt)
                    } else {None};
                    let expected=match receipt.as_ref() {
                        Some(r)=>r.size,
                        None=>admission.admitted_size(&ids).ok_or_else(||rejected("MTP file not admitted in this session; open its folder again"))?,
                    };
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    let identity=download(&device,&ids,expected,Path::new(path),
                        Path::new(request["stage"].as_str().unwrap_or("")),receipt.as_ref(),
                        wants_progress.then_some(&mut progress))?;
                    Ok(identity.map_or(Reply::Empty,Reply::Identity))
                }
                "put" if admission.allowed_put(&ids) => {
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    let mut attempted=false;
                    let result=upload(&device,&ids,Path::new(path),wants_progress.then_some(&mut progress),&mut attempted);
                    if attempted {admission.invalidate_listing();}
                    result?;
                    Ok(Reply::Empty)
                }
                "mkdir" if admission.allowed_put(&ids) => {
                    let name=basename(path)?;
                    let parent=Admission::parent(&ids);
                    fresh_listing(&device,ids[2],parent)?.check_name(path,None)?;
                    admission.invalidate_listing();
                    device.request_checked(ids[2],parent,3,-1,Some(&name),0,folder_parent(&ids),None,None)?;
                    Ok(Reply::Empty)
                }
                "rename"|"delete" => {
                    let receipt=admission.object(&ids,ticket).ok_or_else(||rejected("MTP object not admitted in this session; open its folder again"))?;
                    let listing=validate_receipt(&device,&receipt)?;
                    let name=if op=="rename" {
                        let name=basename(path)?;
                        listing.check_name(path,Some(receipt.id))?;
                        if receipt.name==path.as_bytes() {return Ok(Reply::Empty);}
                        Some(name)
                    }else {None};
                    // Invalidate source leases before the write: even a
                    // failed result may leave an ambiguous device state.
                    admission.forget_object(&receipt);
                    admission.invalidate_listing();
                    device.request_checked(receipt.storage,receipt.id,if op=="rename"{4}else{5},-1,name.as_deref(),0,receipt.parent,Some(&receipt),None)?;
                    Ok(Reply::Empty)
                }
                _ => Err(rejected(
                    "MTP object not admitted in this session; open its device/folder again",
                )),
            }
        })();
        match result {
            Ok(Reply::Rows(rows)) => {
                response(&mut out,id,OK,b"",Some(&rows)).map_err(|e|e.to_string())?;
                if admission.latest.is_some(){admission.latest_rows=Some(rows);}
            }
            Ok(Reply::Ticket(ticket)) => response(&mut out,id,OK,ticket.to_string().as_bytes(),None).map_err(|e|e.to_string())?,
            Ok(Reply::Identity(identity)) => response(&mut out,id,OK,identity.as_bytes(),None).map_err(|e|e.to_string())?,
            Ok(Reply::Json(value)) => response(&mut out,id,OK,value.to_string().as_bytes(),None).map_err(|e|e.to_string())?,
            Ok(Reply::Empty) => response(&mut out,id,OK,b"",None).map_err(|e|e.to_string())?,
            Err((status, message)) => {
                response(&mut out, id, status, message.as_bytes(), None)
                    .map_err(|e| e.to_string())?;
                if status == LOST {break;}
            }
        }
    }
    Ok(())
}
