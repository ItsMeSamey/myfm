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
const BATCH_ROWS: usize = 128;
const MAX_TICKETS: usize = 1024;
const MAX_NAME: usize = 1024;
#[repr(C)]
struct ExpectedObject {
    name: *const c_char,
    size: u64,
    mtime: i64,
    folder: u32,
}
#[repr(C)]
struct ExpectedStorage {
    id: u32, storage_type: u16, filesystem_type: u16, access: u16,
    capacity: u64, description: *const c_char, volume: *const c_char,
}
#[derive(Clone, PartialEq, Eq, Debug)]
struct StorageReceipt {
    id: u32, storage_type: u16, filesystem_type: u16, access: u16,
    capacity: u64, description: Option<CString>, volume: Option<CString>,
}
impl StorageReceipt {
    fn raw(&self)->ExpectedStorage {
        ExpectedStorage {id:self.id, storage_type:self.storage_type,filesystem_type:self.filesystem_type,
            access:self.access,capacity:self.capacity,
            description:self.description.as_ref().map_or(std::ptr::null(),|v|v.as_ptr()),
            volume:self.volume.as_ref().map_or(std::ptr::null(),|v|v.as_ptr())}
    }
}
extern "C" fn storage_emit(ctx:*mut c_void,raw:*const ExpectedStorage)->i32{
    if ctx.is_null()||raw.is_null(){return 1;}
    let result=unsafe{&mut *ctx.cast::<Option<StorageReceipt>>()};
    let raw=unsafe{&*raw};if result.is_some()||raw.id==0||raw.access!=0{return 1;}
    fn text(p:*const c_char)->Option<Option<CString>>{
        if p.is_null(){return Some(None);}
        // C storage snapshot bounds these strings before this callback.
        let v=unsafe{CStr::from_ptr(p)};
        (v.to_bytes().len()<=4096).then(||Some(v.to_owned()))
    }
    let (Some(description),Some(volume))=(text(raw.description),text(raw.volume))else{return 1;};
    *result=Some(StorageReceipt{id:raw.id,storage_type:raw.storage_type,filesystem_type:raw.filesystem_type,
        access:raw.access,capacity:raw.capacity,description,volume});0
}
unsafe extern "C" {
    fn mtp_session_install_cancel();
    fn mtp_session_cancelled() -> i32;
    fn mtp_session_open(bus: u32, dev: u32) -> *mut c_void;
    fn mtp_session_close(handle: *mut c_void);
    fn mtp_session_storage_receipt(handle:*mut c_void,storage:u32,
        emit:extern "C" fn(*mut c_void,*const ExpectedStorage)->i32,ctx:*mut c_void)->i32;
    fn mtp_session_request_storage_checked(
        handle:*mut c_void,storage:u32,parent:u32,op:u32,fd:i32,name:*const c_char,size:u64,
        expected_parent:u32,expected:*const ExpectedObject,volume:*const ExpectedStorage,
        progress:Option<extern "C" fn(*mut c_void,u64,u64)->i32>,progress_ctx:*mut c_void,
        emit:extern "C" fn(*mut c_void,*const c_char,u64,i64,u32,u32)->i32,ctx:*mut c_void,
    )->i32;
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
    if len-c.stream.first>=BATCH_ROWS || c.stream.last.is_none_or(|t|now.duration_since(t)>=Duration::from_millis(40)){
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
    // One bounded scratch block for both preview and terminal frames.
    // Rebase offsets for each preview without copying the name arena.
    let mut block = [0u8; 32 * BATCH_ROWS];
    for chunk in entries.chunks(BATCH_ROWS) {
        for (e, record) in chunk.iter().zip(block.chunks_exact_mut(32)) {
            record[..8].copy_from_slice(&e.size.to_le_bytes());
            record[8..16].copy_from_slice(&e.mtime.to_le_bytes());
            record[16..20].copy_from_slice(&(e.offset - start as u32).to_le_bytes());
            record[20..24].copy_from_slice(&e.len.to_le_bytes());
            record[24..28].copy_from_slice(&e.flags.to_le_bytes());
            record[28..].copy_from_slice(&e.reserved.to_le_bytes());
        }
        out.write_all(&block[..32 * chunk.len()])?;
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
        progress: Option<&mut Progress<'_>>,
    ) -> Result<Rows, (u32, String)> {
        self.request_checked_volume(storage,parent,op,fd,name,size,expected_parent,expected,None,progress)
    }
    fn storage_receipt(&self,storage:u32)->Result<StorageReceipt,(u32,String)>{
        let mut result:Option<StorageReceipt>=None;
        let status=unsafe{mtp_session_storage_receipt(self.0.as_ptr(),storage,storage_emit,(&mut result as *mut Option<StorageReceipt>).cast())};
        if status == -2{return Err((LOST,"MTP device session lost while checking storage".into()));}
        if status!=0{return Err(rejected("MTP storage disappeared, changed, or is read-only"));}
        result.filter(|r|r.id==storage).ok_or_else(||rejected("Invalid MTP storage receipt"))
    }
    fn request_checked_volume(
        &self,storage:u32,parent:u32,op:u32,fd:i32,name:Option<&CStr>,size:u64,
        expected_parent:u32,expected:Option<&Receipt>,volume:Option<&StorageReceipt>,
        mut progress:Option<&mut Progress<'_>>,
    )->Result<Rows,(u32,String)>{
        let mut rows = Rows::default();
        let expected_name=expected.map(|r|CString::new(r.name.as_slice()))
            .transpose().map_err(|_|rejected("Invalid MTP receipt filename"))?;
        let native_expected=expected.zip(expected_name.as_ref()).map(|(r,n)|ExpectedObject{
            name:n.as_ptr(),size:r.size,mtime:r.mtime,folder:u32::from(r.folder),
        });
        let progress_ctx = progress.as_deref_mut()
            .map_or(std::ptr::null_mut(), |p| (p as *mut Progress<'_>).cast());
        let r = unsafe {
            if let Some(volume)=volume {
                let storage_receipt=volume.raw();
                mtp_session_request_storage_checked(
                    self.0.as_ptr(),storage,parent,op,fd,name.map_or(std::ptr::null(), CStr::as_ptr),size,
                    expected_parent,native_expected.as_ref().map_or(std::ptr::null(),|r|r as *const _),&storage_receipt,
                    progress.as_ref().map(|_|progress_emit as extern "C" fn(*mut c_void,u64,u64)->i32),
                    progress_ctx,emit,(&mut rows as *mut Rows).cast(),
                )
            }else{mtp_session_request(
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
            )}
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
            return Err(rejected(if volume.is_some(){"MTP storage changed or is read-only for this operation"}else{"MTP storage is read-only for this operation"}));
        }
        if r == -5 {
            return Err(rejected("Device file exceeds the 8 GiB private preview limit; use Copy to download it"));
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
// Regular downloads own both the actual private directory and payload fd.
// No pathname is reopened for publication; a changed name is a terminal
// rejection, never permission to delete the new occupant.
struct RegularStage {
    destination: PathBuf,
    parent: File,
    private: File,
    private_path: PathBuf,
    name: CString,
    file: File,
    retained: bool,
}
fn same_file(a: &fs::Metadata, b: &fs::Metadata) -> bool {
    a.dev()==b.dev() && a.ino()==b.ino() && (a.mode()&libc::S_IFMT)==(b.mode()&libc::S_IFMT)
}
// Optional exact directory receipts are carried as decimal strings.
// A supplied malformed receipt is never treated as an absent legacy field.
#[derive(Clone, Copy)]
struct DirectoryIdentity { dev:u64, ino:u64 }
impl DirectoryIdentity {
    fn parse(value:Option<&Value>)->Result<Option<Self>,(u32,String)> {
        let Some(value)=value else{return Ok(None);};
        let invalid=||rejected("Invalid MTP directory identity receipt");
        let text=value.as_str().filter(|s|s.len()<=41).ok_or_else(invalid)?;
        let (dev,ino)=text.split_once(':').ok_or_else(invalid)?;
        let (dev,ino)=(dev.parse::<u64>().map_err(|_|invalid())?,ino.parse::<u64>().map_err(|_|invalid())?);
        if text!=format!("{dev}:{ino}") {return Err(invalid());}
        Ok(Some(Self{dev,ino}))
    }
    fn matches(self,meta:&fs::Metadata)->bool {
        meta.is_dir()&&meta.dev()==self.dev&&meta.ino()==self.ino
    }
}
fn regular_stamp(m:&fs::Metadata)->(u64,u64,u32,u64,i64,i64){
    (m.dev(),m.ino(),m.mode(),m.size(),m.mtime(),m.mtime_nsec())
}
fn fd_dir(path: &Path) -> Result<File, (u32,String)> {
    OpenOptions::new().read(true).custom_flags(libc::O_PATH|libc::O_DIRECTORY|libc::O_NOFOLLOW|libc::O_CLOEXEC)
        .open(path).map_err(|e| rejected(e.to_string()))
}
impl RegularStage {
    fn create(dest: &Path, stage: &Path, expected_root: Option<DirectoryIdentity>, expected_parent: Option<DirectoryIdentity>) -> Result<Self,(u32,String)> {
        let private=stage.parent().ok_or_else(||rejected("Invalid private download directory"))?;
        if !dest.is_absolute() || !stage.is_absolute() || dest==stage || private.parent()!=dest.parent()
            || !private.file_name().is_some_and(|n|n.as_bytes().starts_with(b".myfm-mtp-"))
            || stage.file_name()!=Some(std::ffi::OsStr::new("payload.part")) {
            return Err(rejected("Invalid download staging destination"));
        }
        let dest_parent=dest.parent().ok_or_else(||rejected("Missing destination parent"))?;
        let canonical=dest_parent.canonicalize().map_err(|e|rejected(e.to_string()))?;
        let parent=fd_dir(&canonical)?;
        let parent_meta=parent.metadata().map_err(|e|rejected(e.to_string()))?;
        if expected_parent.is_some_and(|id|!id.matches(&parent_meta)){
            return Err(rejected("Download destination directory changed"));
        }
        let private_name=private.file_name().ok_or_else(||rejected("Invalid stage name"))?;
        let private_fd=crate::delete::open_child(&parent,private_name).map_err(rejected)?;
        let meta=private_fd.metadata().map_err(|e|rejected(e.to_string()))?;
        if !meta.is_dir() || meta.uid()!=unsafe{libc::geteuid()} || meta.mode()&0o077!=0
            || expected_root.is_some_and(|id|!id.matches(&meta)) {
            return Err(rejected("Download staging directory changed or is not private"));
        }
        // Do not trust an apparent ENOENT caused by an inaccessible parent.
        let name=CString::new(dest.file_name().ok_or_else(||rejected("Invalid destination name"))?.as_bytes()).map_err(|_|rejected("Invalid destination name"))?;
        let mut existing: libc::stat=unsafe{std::mem::zeroed()};
        if unsafe{libc::fstatat(parent.as_raw_fd(),name.as_ptr(),&mut existing,libc::AT_SYMLINK_NOFOLLOW)}==0 {
            return Err(rejected("Destination already exists"));
        }
        if io::Error::last_os_error().raw_os_error()!=Some(libc::ENOENT){return Err(rejected("Cannot verify destination absence"));}
        let raw=unsafe{libc::openat(private_fd.as_raw_fd(),c"payload.part".as_ptr(),libc::O_WRONLY|libc::O_CREAT|libc::O_EXCL|libc::O_NOFOLLOW|libc::O_CLOEXEC,0o600)};
        if raw<0{return Err(rejected(io::Error::last_os_error().to_string()));}
        let result=Self{destination:dest.to_path_buf(),parent,private:private_fd,private_path:private.to_path_buf(),name,file:unsafe{File::from_raw_fd(raw)},retained:false};
        result.verify_names()?;
        Ok(result)
    }
    fn verify_names(&self)->Result<(),(u32,String)> {
        let parent_path=self.destination.parent().ok_or_else(||rejected("Missing destination parent"))?;
        let parent=fs::metadata(parent_path).map_err(|e|rejected(e.to_string()))?;
        let private=fs::symlink_metadata(&self.private_path).map_err(|e|rejected(e.to_string()))?;
        if !private.is_dir()||private.uid()!=unsafe{libc::geteuid()}||private.mode()&0o077!=0
            || !same_file(&parent,&self.parent.metadata().map_err(|e|rejected(e.to_string()))?)
            || !same_file(&private,&self.private.metadata().map_err(|e|rejected(e.to_string()))?) {
            return Err(rejected("Download destination or staging directory changed; private data retained"));
        }
        let current=crate::delete::open_child(&self.private,std::ffi::OsStr::new("payload.part")).map_err(rejected)?;
        if !same_file(&current.metadata().map_err(|e|rejected(e.to_string()))?,&self.file.metadata().map_err(|e|rejected(e.to_string()))?) {
            return Err(rejected("Download staging payload changed; private data retained"));
        }
        Ok(())
    }
    fn publish(&mut self,expected:&fs::Metadata)->Result<(),(u32,String)> {
        if let Err(e)=self.verify_names(){self.retained=true;return Err(e);}
        if !self.file.metadata().is_ok_and(|m|regular_stamp(&m)==regular_stamp(expected)){self.retained=true;return Err(rejected("Downloaded payload changed; private data retained"));}
        // Link the actual descriptor, not the mutable stage name, when
        // supported. The destination is always created with no replacement.
        let fd=CString::new(format!("/proc/self/fd/{}",self.file.as_raw_fd())).unwrap();
        let linked=unsafe{libc::linkat(libc::AT_FDCWD,fd.as_ptr(),self.parent.as_raw_fd(),self.name.as_ptr(),libc::AT_SYMLINK_FOLLOW)}==0;
        if !linked {
            let e=io::Error::last_os_error();
            // FAT/exFAT and some filesystems do not support hard links.
            // Preserve normal copy on those filesystems using pinned dirs,
            // NOREPLACE, and a mandatory post-publication inode receipt.
            if !matches!(e.raw_os_error(),Some(libc::EPERM|libc::EOPNOTSUPP|libc::ENOSYS|libc::EINVAL|libc::EXDEV)) {return Err(rejected(e.to_string()));}
            if let Err(e)=self.verify_names(){self.retained=true;return Err(e);}
            if unsafe{libc::renameat2(self.private.as_raw_fd(),c"payload.part".as_ptr(),self.parent.as_raw_fd(),self.name.as_ptr(),libc::RENAME_NOREPLACE)}!=0 {
                return Err(rejected(io::Error::last_os_error().to_string()));
            }
        }
        // Do not report success, or authorize deletion, after either the
        // destination directory or its file name changed. A name-based
        // fallback race can be detected but not atomically undone safely.
        let meta=self.file.metadata().map_err(|e|rejected(e.to_string()))?;
        let actual=fs::symlink_metadata(&self.destination);
        let parent=fs::metadata(self.destination.parent().unwrap());
        if regular_stamp(&meta)!=regular_stamp(expected) || !actual.is_ok_and(|m|m.is_file()&&regular_stamp(&m)==regular_stamp(expected))
            || !parent.is_ok_and(|m|self.parent.metadata().is_ok_and(|p|same_file(&m,&p))) {
            self.retained=true;
            return Err(rejected("Download publication unconfirmed; check destination, source and private data retained"));
        }
        if linked {self.remove_owned_payload();}
        Ok(())
    }
    fn publication_identity(&self,completed:&fs::Metadata,expected:u64)->Result<String,(u32,String)> {
        // The pinned directory must still be the visible parent;
        // the actual payload must retain its pre-publication size/mtime.
        // Ctime can change due to publication/link removal, so derive the
        // final local identity only from the pinned file after both checks.
        let original=self.file.metadata().map_err(|e|rejected(e.to_string()))?;
        let current=fs::symlink_metadata(&self.destination).map_err(|e|rejected(e.to_string()))?;
        let parent=fs::metadata(self.destination.parent().ok_or_else(||rejected("Missing destination parent"))?).map_err(|e|rejected(e.to_string()))?;
        let pinned_parent=self.parent.metadata().map_err(|e|rejected(e.to_string()))?;
        let identity=|m:&fs::Metadata|(m.dev(),m.ino(),m.ctime(),m.ctime_nsec(),m.size(),m.mode());
        if !same_file(&parent,&pinned_parent)||!current.is_file()||regular_stamp(&original)!=regular_stamp(completed)
            ||regular_stamp(&current)!=regular_stamp(completed)||identity(&original)!=identity(&current)||current.size()!=expected {
            return Err(rejected("Download publication unconfirmed; destination changed, MTP source retained"));
        }
        let (dev,ino,ctime,nsec,size,mode)=identity(&original);
        Ok(format!("{dev}:{ino}:{ctime}:{nsec}:{size}:{mode}"))
    }
    fn remove_owned_payload(&mut self) {
        // Never traverse or remove a substituted file or private root.
        // As with any pathname unlink, a concurrent same-UID rename can
        // occur between inspection and unlink; keep on detected ambiguity.
        if self.verify_names().is_ok(){
            let _=unsafe{libc::unlinkat(self.private.as_raw_fd(),c"payload.part".as_ptr(),0)};
        } else {self.retained=true;}
    }
}
impl Drop for RegularStage {
    fn drop(&mut self){if !self.retained{self.remove_owned_payload();}}
}
fn rejected(s: impl Into<String>) -> (u32, String) {
    (ERROR, s.into())
}
fn download(device: &Device, ids: &[u32], expected: u64, dest: &Path, stage: &Path, expected_root:Option<DirectoryIdentity>, expected_parent:Option<DirectoryIdentity>, receipt:Option<&Receipt>, progress: Option<&mut Progress<'_>>) -> Result<Option<String>, (u32, String)> {
    let mut stage=RegularStage::create(dest,stage,expected_root,expected_parent)?;
    device.request_checked(ids[2],ids[3],1,stage.file.as_raw_fd(),None,0,receipt.map_or(ROOT,|r|r.parent),receipt,progress)?;
    let completed=stage.file.metadata().map_err(|e|rejected(e.to_string()))?;
    let actual=completed.len();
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
    if durable {stage.file.sync_all().map_err(|e|rejected(e.to_string()))?;}
    stage.publish(&completed)?;
    if !durable {return Ok(None);}
    File::open(format!("/proc/self/fd/{}",stage.parent.as_raw_fd())).and_then(|d|d.sync_all()).map_err(|e|rejected(e.to_string()))?;
    stage.publication_identity(&completed,expected).map(Some)
}
const PREVIEW_LIMIT:u64=8*1024*1024*1024;
fn preview_download(device:&Device, ids:&[u32], receipt:&Receipt, dest:&Path, stage:&Path, expected_root:Option<DirectoryIdentity>, expected_parent:Option<DirectoryIdentity>, progress:Option<&mut Progress<'_>>) -> Result<String,(u32,String)> {
    let expected=receipt.size;
    let known=expected!=0&&expected!=u32::MAX as u64&&expected!=u64::MAX;
    if known&&expected>PREVIEW_LIMIT{return Err(rejected("Device file exceeds the 8 GiB private preview limit; use Copy to download it"));}
    let mut stage=RegularStage::create(dest,stage,expected_root,expected_parent)?;
    let received=device.request_checked(ids[2],ids[3],8,stage.file.as_raw_fd(),None,0,receipt.parent,Some(receipt),progress)?;
    let count=received.entries.first().filter(|entry|received.entries.len()==1&&entry.reserved==receipt.id&&received.name(entry)==receipt.name.as_slice()&&entry.flags&1==0)
        .map(|entry|entry.size).ok_or_else(||rejected("Device did not confirm the exact preview byte count"))?;
    let completed=stage.file.metadata().map_err(|e|rejected(e.to_string()))?;
    let actual=completed.len();
    if actual!=count||actual>PREVIEW_LIMIT||(known&&actual!=expected){return Err(rejected("MTP preview size changed or exceeded its private byte limit"));}
    stage.publish(&completed)?;
    // A preview is a read-only export, not a durable cut authorization.
    // The receipt identifies the actual published local inode, even if the
    // device advertised an unknown or genuinely zero-byte file size.
    stage.publication_identity(&completed,actual)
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
    upload_opened(device,ids,name_str,&name,&file,&metadata,None,None,progress,attempted)
}
fn upload_opened(device:&Device,ids:&[u32],name_str:&str,name:&CStr,file:&File,metadata:&fs::Metadata,
    expected_parent:Option<&Receipt>,volume:Option<&StorageReceipt>,progress:Option<&mut Progress<'_>>,attempted:&mut bool)->Result<(),(u32,String)>{
    let parent=Admission::parent(ids);
    fresh_listing(device,ids[2],parent)?.check_name(name_str,None)?;
    *attempted=true;
    let created=device.request_checked_volume(ids[2],parent,2,file.as_raw_fd(),Some(name),metadata.len(),folder_parent(ids),expected_parent,volume,progress)?;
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
    if let Some(r) = rows {
        return write_listing_range(out, id, status, r, 0, r.entries.len());
    }
    out.write_all(&id.to_le_bytes())?;
    out.write_all(&status.to_le_bytes())?;
    out.write_all(&(message.len() as u32).to_le_bytes())?;
    out.write_all(message)?;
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
    let mut put_plan:Option<tree::PutDropPlan>=None;
    let mut properties:Option<tree::PropertiesWalk>=None;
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
        let mut retire_after_reply=false;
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
            // Other navigation or device mutation revokes the private
            // upload plan. Read-only metadata and ticket unpin do not.
            if matches!(op,"scan"|"put"|"put-tree"|"mkdir"|"rename"|"delete"|"delete-tree"|"plan-delete-tree"){
                put_plan=None;
            }
            match op {
                "prepare-put-drop" if ticket.is_none()&&ids.len()>=3&&admission.allowed_dir(&ids) => {
                    if put_plan.is_some(){return Err(rejected("Previous upload drop plan is still held"));}
                    let displayed=if ids.len()>3&&admission.latest==Some((ids[2],folder_parent(&ids))){
                        admission.latest_rows.as_ref().and_then(|rows|rows.receipt(ids[2],folder_parent(&ids),Admission::parent(&ids)))
                    }else{None};
                    admission.next_ticket=admission.next_ticket.checked_add(1).ok_or_else(||rejected("MTP plan counter exhausted"))?;
                    let plan=tree::PutDropPlan::prepare(&device,&ids,displayed.as_ref(),admission.next_ticket,&request["sources"])?;
                    let value=serde_json::json!({"token":admission.next_ticket.to_string(),"total":plan.count()});
                    put_plan=Some(plan);Ok(Reply::Json(value))
                }
                "commit-put-drop"|"drop-put-plan"|"put-drop-next" => {
                    let token=ticket.ok_or_else(||rejected("Missing upload drop plan token"))?;
                    if !put_plan.as_ref().is_some_and(|plan|plan.matches(&ids,token)){
                        return Err(rejected("Unknown or stale upload drop plan"));
                    }
                    let mut plan=put_plan.take().expect("validated drop plan");
                    if op=="drop-put-plan"{return Ok(Reply::Empty);}
                    if op=="commit-put-drop"{
                        plan.commit(&device)?;
                        let total=plan.count();put_plan=Some(plan);
                        return Ok(Reply::Json(serde_json::json!({"total":total})));
                    }
                    let index=request["index"].as_u64().and_then(|v|usize::try_from(v).ok())
                        .ok_or_else(||rejected("Invalid upload drop index"))?;
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};let mut attempted=false;
                    let result=plan.put_next(&device,index,wants_progress.then_some(&mut progress),&mut attempted);
                    if attempted{admission.invalidate_listing();properties=None;}
                    match result{
                        Ok(value)=>{
                            retire_after_reply=value["sessionLost"].as_bool()==Some(true);
                            if !plan.done()&&value["warning"].is_null(){put_plan=Some(plan);}
                            Ok(Reply::Json(value))
                        }
                        Err((status,why))=>Err((status,format!("{} of {} selected roots fully copied; {}. {why}",plan.completed(),plan.count(),
                            if attempted{"the current root may be partially uploaded; remaining not started"}else{"no current root write started"}))),
                    }
                }
                "properties-begin" if ticket.is_none() => {
                    let root=admission.object(&ids,None).filter(|r|r.folder)
                        .ok_or_else(||rejected("Device properties require the current selected folder receipt"))?;
                    if admission.storages.binary_search(&root.storage).is_err(){
                        return Err(rejected("Device properties storage is no longer admitted"));
                    }
                    admission.next_ticket=admission.next_ticket.checked_add(1).ok_or_else(||rejected("MTP properties counter exhausted"))?;
                    let walk=tree::PropertiesWalk::new(root,admission.next_ticket)?;
                    let summary=walk.summary();properties=Some(walk);
                    Ok(Reply::Json(summary))
                }
                "properties-step"|"properties-drop" => {
                    let token=ticket.ok_or_else(||rejected("Missing device properties token"))?;
                    if !properties.as_ref().is_some_and(|walk|walk.matches(&ids,token)){
                        return Err(rejected("Device contents calculation expired; reopen Properties"));
                    }
                    if op=="properties-drop" {
                        properties=None;return Ok(Reply::Empty);
                    }
                    let walk=properties.as_mut().expect("validated properties walk");
                    if admission.storages.binary_search(&walk.storage()).is_err(){
                        properties=None;return Err(rejected("Device properties storage is no longer admitted"));
                    }
                    walk.step(&device)?;
                    let summary=walk.summary();
                    if walk.done(){properties=None;}
                    Ok(Reply::Json(summary))
                }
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
                                properties=None;
                                admission.invalidate_listing();
                            } else if admission.latest==Some((ids[2],Admission::parent(&ids))) {
                                admission.invalidate_listing();
                            }
                            return Err(error);
                        }
                    };
                    if let Err(e)=admission.update(&ids,&rows) {
                        if ids.len()==2 {tree_plan=None;properties=None;}
                        return Err(e);
                    }
                    if ids.len()==2 {
                        tree_plan=None;
                        if properties.as_ref().is_some_and(|walk|admission.storages.binary_search(&walk.storage()).is_err()) {
                            properties=None;
                        }
                    }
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
                    // A foreground mutation may change any not-yet-read
                    // subtree; do not present mixed pre/post-write metadata.
                    properties=None;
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
                        Path::new(request["stage"].as_str().unwrap_or("")),
                        DirectoryIdentity::parse(request.get("stageIdentity"))?,
                        DirectoryIdentity::parse(request.get("parentIdentity"))?,
                        wants_progress.then_some(&mut progress))?))
                }
                "put-tree" if admission.allowed_put(&ids) => {
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    let mut attempted=false;
                    let result=tree::upload_tree(&device,&ids,Path::new(path),wants_progress.then_some(&mut progress),&mut attempted);
                    if attempted {admission.invalidate_listing();properties=None;}
                    Ok(Reply::Json(result?))
                }
                "unpin" => {
                    let token=ticket.ok_or_else(||rejected("Missing MTP ticket"))?;
                    admission.object(&ids,Some(token)).ok_or_else(||rejected("Unknown or stale MTP ticket"))?;
                    admission.tickets.remove(&token);
                    Ok(Reply::Empty)
                }
                "preview-get" => {
                    let token=ticket.ok_or_else(||rejected("Missing MTP preview ticket"))?;
                    let receipt=admission.object(&ids,Some(token)).filter(|r|!r.folder)
                        .ok_or_else(||rejected("Unknown or stale MTP preview ticket"))?;
                    validate_receipt(&device,&receipt)?;
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    Ok(Reply::Identity(preview_download(&device,&ids,&receipt,Path::new(path),
                        Path::new(request["stage"].as_str().unwrap_or("")),
                        DirectoryIdentity::parse(request.get("stageIdentity"))?,
                        DirectoryIdentity::parse(request.get("parentIdentity"))?,
                        wants_progress.then_some(&mut progress))?))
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
                        Path::new(request["stage"].as_str().unwrap_or("")),
                        DirectoryIdentity::parse(request.get("stageIdentity"))?,
                        DirectoryIdentity::parse(request.get("parentIdentity"))?,receipt.as_ref(),
                        wants_progress.then_some(&mut progress))?;
                    Ok(identity.map_or(Reply::Empty,Reply::Identity))
                }
                "put" if admission.allowed_put(&ids) => {
                    let mut progress=Progress{id,out:&mut out,last:None,failed:false};
                    let mut attempted=false;
                    let result=upload(&device,&ids,Path::new(path),wants_progress.then_some(&mut progress),&mut attempted);
                    if attempted {admission.invalidate_listing();properties=None;}
                    result?;
                    Ok(Reply::Empty)
                }
                "mkdir" if admission.allowed_put(&ids) => {
                    let name=basename(path)?;
                    let parent=Admission::parent(&ids);
                    fresh_listing(&device,ids[2],parent)?.check_name(path,None)?;
                    properties=None;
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
                    properties=None;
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
        if retire_after_reply{break;}
    }
    Ok(())
}

#[test]
fn listing_frames_preserve_offsets_and_values_across_blocks() {
    let mut rows = Rows::default();
    for i in 0..(2 * BATCH_ROWS + 1) {
        let name = CString::new(format!("file-{i}")).unwrap();
        assert_eq!(emit((&mut rows as *mut Rows).cast(), name.as_ptr(),
            u64::MAX - i as u64, -42, 1, i as u32 + 10), 0);
    }
    for (first, end) in [(0, 0), (0, rows.entries.len()), (1, BATCH_ROWS + 1)] {
        let mut bytes = Vec::new();
        write_listing_range(&mut bytes, 71, LISTING_BATCH, &rows, first, end).unwrap();
        let count = end - first;
        assert_eq!(&bytes[..8], &71u64.to_le_bytes());
        assert_eq!(&bytes[8..12], &LISTING_BATCH.to_le_bytes());
        assert_eq!(&bytes[12..16], &((bytes.len() - 16) as u32).to_le_bytes());
        assert_eq!(&bytes[16..20], &(count as u32).to_le_bytes());
        let names = &bytes[20 + count * 32..];
        let mut offset = 0;
        for (i, record) in (first..end).zip(bytes[20..].chunks_exact(32)) {
            let name = format!("file-{i}");
            assert_eq!(&record[..8], &(u64::MAX - i as u64).to_le_bytes());
            assert_eq!(&record[8..16], &(-42i64).to_le_bytes());
            assert_eq!(&record[16..20], &(offset as u32).to_le_bytes());
            assert_eq!(&record[20..24], &(name.len() as u32).to_le_bytes());
            assert_eq!(&record[24..28], &1u32.to_le_bytes());
            assert_eq!(&record[28..32], &(i as u32 + 10).to_le_bytes());
            assert_eq!(&names[offset..offset + name.len()], name.as_bytes());
            offset += name.len();
        }
        assert_eq!(offset, names.len());
    }
}

#[cfg(test)]
mod regular_stage_tests {
    use super::*;
    #[test]
    fn cut_receipt_rechecks_synced_parent_and_completed_stamp() {
        // Unique private synthetic root; no device, external paths or host
        // filesystem state. The actual test runner must isolate TMPDIR.
        let mut pattern=CString::new(std::env::temp_dir().join("myfm-mtp-receipt-XXXXXX").as_os_str().as_bytes()).unwrap().into_bytes_with_nul();
        assert!(!unsafe{libc::mkdtemp(pattern.as_mut_ptr().cast())}.is_null());
        use std::os::unix::ffi::OsStringExt;
        let root=PathBuf::from(std::ffi::OsString::from_vec(pattern[..pattern.len()-1].to_vec()));
        struct TestRoot(PathBuf);
        impl Drop for TestRoot {fn drop(&mut self){let _=fs::remove_dir_all(&self.0);}}
        let _cleanup=TestRoot(root.clone());
        for change in ["parent","bytes"] {
            let parent=root.join(change);fs::create_dir(&parent).unwrap();
            let private=parent.join(".myfm-mtp-test");fs::create_dir(&private).unwrap();
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(&private,fs::Permissions::from_mode(0o700)).unwrap();
            let dest=parent.join("target.bin");
            let mut stage=RegularStage::create(&dest,&private.join("payload.part"),None,None).unwrap();
            stage.file.write_all(b"test").unwrap();stage.file.sync_all().unwrap();
            let completed=stage.file.metadata().unwrap();stage.publish(&completed).unwrap();
            File::open(format!("/proc/self/fd/{}",stage.parent.as_raw_fd())).unwrap().sync_all().unwrap();
            assert!(stage.publication_identity(&completed,4).is_ok());
            if change=="parent" {
                let moved=root.join("parent-moved");fs::rename(&parent,&moved).unwrap();fs::create_dir(&parent).unwrap();
                fs::hard_link(moved.join("target.bin"),&dest).unwrap();
                assert!(same_file(&fs::metadata(&dest).unwrap(),&stage.file.metadata().unwrap()));
            } else {
                let mut f=OpenOptions::new().write(true).open(&dest).unwrap();f.write_all(b"fake").unwrap();
                // Force a different timestamp even on coarse filesystems.
                let before=completed.modified().unwrap();
                f.set_times(fs::FileTimes::new().set_modified(before-std::time::Duration::from_secs(10))).unwrap();
            }
            assert!(stage.publication_identity(&completed,4).is_err());
            assert!(dest.exists());
        }
    }
}
