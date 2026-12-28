//! Read-only virtual archive paths. Native libarchive streaming; no archive
//! extraction/index on navigation, even for nested ZIP/tar streams.
use crate::{Entry, write_entries};
use std::{
    collections::{BTreeMap, HashSet},
    ffi::{CStr, CString, c_char, c_void},
    fs::{self, File, OpenOptions},
    io::{self, Write},
    os::unix::{
        ffi::OsStrExt,
        fs::{MetadataExt, OpenOptionsExt},
        io::AsRawFd,
    },
    path::{Path, PathBuf},
    ptr,
    sync::atomic::{AtomicBool, Ordering},
};

const EOF: i32 = 1;
const WARN: i32 = -20;
// libarchive public format and filter values.
const FORMAT_RAW: i32 = 0x90000;
const FORMAT_EMPTY: i32 = 0x60000;
const FILTER_NONE: i32 = 0;
const BLOCK: usize = 64 * 1024;
const MAX_DEPTH: usize = 8;
const MAX_NESTED_BYTES: u64 = 8 * 1024 * 1024 * 1024;
const MAX_EXTRACT_BYTES: u64 = 64 * 1024 * 1024 * 1024;
const MAX_MEMBER_BYTES: u64 = 8 * 1024 * 1024 * 1024;
const MAX_MEMBERS: usize = 1_000_000;
static CANCELLED: AtomicBool = AtomicBool::new(false);
extern "C" fn cancel(_: libc::c_int) {
    CANCELLED.store(true, Ordering::Relaxed);
}
pub fn cancellation() {
    unsafe {
        // libarchive converts entry names through libc's C locale. Rust does
        // not initialize it from the environment; explicitly use UTF-8.
        libc::setlocale(libc::LC_CTYPE, c"C.UTF-8".as_ptr());
        libc::signal(libc::SIGTERM, cancel as *const () as libc::sighandler_t);
    }
}
fn check_cancel() -> Result<(), String> {
    if CANCELLED.load(Ordering::Relaxed) {
        Err("Archive operation cancelled".into())
    } else {
        Ok(())
    }
}
#[link(name = "archive")]
unsafe extern "C" {
    fn archive_read_new() -> *mut c_void;
    fn archive_read_support_filter_all(a: *mut c_void) -> i32;
    fn archive_read_support_format_all(a: *mut c_void) -> i32;
    fn archive_read_support_format_raw(a: *mut c_void) -> i32;
    fn archive_read_open_fd(a: *mut c_void, fd: i32, block: usize) -> i32;
    fn archive_read_open(
        a: *mut c_void,
        data: *mut c_void,
        open: Option<unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32>,
        read: Option<unsafe extern "C" fn(*mut c_void, *mut c_void, *mut *const c_void) -> isize>,
        close: Option<unsafe extern "C" fn(*mut c_void, *mut c_void) -> i32>,
    ) -> i32;
    fn archive_read_free(a: *mut c_void) -> i32;
    fn archive_read_next_header(a: *mut c_void, e: *mut *mut c_void) -> i32;
    fn archive_format(a: *mut c_void) -> i32;
    fn archive_filter_count(a: *mut c_void) -> i32;
    fn archive_filter_code(a: *mut c_void, index: i32) -> i32;
    fn archive_read_data(a: *mut c_void, b: *mut c_void, len: usize) -> isize;
    fn archive_error_string(a: *mut c_void) -> *const c_char;
    fn archive_entry_pathname(e: *mut c_void) -> *const c_char;
    fn archive_entry_filetype(e: *mut c_void) -> libc::mode_t;
    fn archive_entry_size(e: *mut c_void) -> i64;
    fn archive_entry_size_is_set(e: *mut c_void) -> i32;
    fn archive_entry_is_encrypted(e: *mut c_void) -> i32;
    fn archive_entry_mtime(e: *mut c_void) -> libc::time_t;
    fn archive_entry_hardlink(e: *mut c_void) -> *const c_char;
    fn archive_entry_symlink(e: *mut c_void) -> *const c_char;
}

#[derive(Debug)]
struct Location {
    outer: PathBuf,
    nested: Vec<String>,
    member: String,
}
fn decode(s: &str) -> Result<String, String> {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    let hex = |v: u8| match v {
        b'0'..=b'9' => Some(v - b'0'),
        b'a'..=b'f' => Some(v - b'a' + 10),
        b'A'..=b'F' => Some(v - b'A' + 10),
        _ => None,
    };
    while i < b.len() {
        if b[i] == b'%' {
            let a = hex(*b.get(i + 1).ok_or("Bad archive URI")?).ok_or("Bad archive URI")?;
            let c = hex(*b.get(i + 2).ok_or("Bad archive URI")?).ok_or("Bad archive URI")?;
            out.push(a * 16 + c);
            i += 3;
        } else {
            out.push(b[i]);
            i += 1;
        }
    }
    let text = String::from_utf8(out).map_err(|_| "Invalid archive URI encoding")?;
    if text.contains('\0') {
        return Err("Invalid archive URI".into());
    }
    Ok(text)
}
fn safe_name(raw: &str) -> Option<String> {
    if raw.starts_with('/') || raw.contains('\0') || raw.contains('\\') {
        return None;
    }
    let mut out = String::with_capacity(raw.len());
    for p in raw.split('/') {
        match p {
            "" | "." => {}
            ".." => return None,
            _ => {
                if !out.is_empty() {
                    out.push('/')
                }
                out.push_str(p)
            }
        }
    }
    if out.is_empty() { None } else { Some(out) }
}
fn parse(uri: &str) -> Result<Location, String> {
    let tail = uri
        .strip_prefix("archive:/")
        .ok_or("Invalid archive location")?;
    let mut parts = tail.split("!/");
    let outer = PathBuf::from(decode(parts.next().ok_or("Invalid archive URI")?)?);
    if !outer.is_absolute() {
        return Err("Archive source must be absolute".into());
    }
    let mut members = parts.map(decode).collect::<Result<Vec<_>, _>>()?;
    let member = members.pop().ok_or("Missing archive path separator")?;
    if members.len() > MAX_DEPTH {
        return Err("Archive nesting limit reached".into());
    }
    for item in &mut members {
        *item = safe_name(item).ok_or("Unsafe nested archive path")?;
    }
    let member = if member.is_empty() {
        member
    } else {
        safe_name(&member).ok_or("Unsafe archive member path")?
    };
    Ok(Location {
        outer,
        nested: members,
        member,
    })
}
fn raw_name(name: &str) -> Option<String> {
    let lower = name.to_ascii_lowercase();
    if [".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst"]
        .iter()
        .any(|s| lower.ends_with(s))
    {
        return None;
    }
    for suffix in [".gz", ".xz", ".bz2", ".zst"] {
        if lower.ends_with(suffix) {
            // A compressed stream still needs an ordinary child name.
            // Basenames like ".gz" or "...gz" cannot become an empty,
            // dot or parent directory row in the virtual archive.
            let stem = &name[..name.len() - suffix.len()];
            return Some(safe_name(stem).unwrap_or_else(|| "data".into()));
        }
    }
    None
}
fn below(path: &str, ancestor: &str) -> bool {
    !ancestor.is_empty() && path.strip_prefix(ancestor).is_some_and(|rest| rest.starts_with('/'))
}
struct Reader {
    a: *mut c_void,
    _file: Option<File>,
    _source: Option<Box<Nested>>,
    raw: Option<String>,
    skipped: usize,
    seen: usize,
    require_stream_metadata: bool,
    summary_name_limit: Option<usize>,
}
struct Nested {
    parent: Reader,
    buf: Box<[u8]>,
    total: u64,
    member: String,
}
unsafe extern "C" fn read_nested(
    _: *mut c_void,
    data: *mut c_void,
    buffer: *mut *const c_void,
) -> isize {
    if CANCELLED.load(Ordering::Relaxed) || data.is_null() || buffer.is_null() {
        return -1;
    }
    let s = unsafe { &mut *data.cast::<Nested>() };
    let n = unsafe { archive_read_data(s.parent.a, s.buf.as_mut_ptr().cast(), s.buf.len()) };
    if n < 0 {
        return n;
    }
    s.total = s.total.saturating_add(n as u64);
    if s.total > MAX_NESTED_BYTES {
        return -1;
    }
    unsafe {
        *buffer = s.buf.as_ptr().cast();
    }
    n
}
impl Drop for Reader {
    fn drop(&mut self) {
        if !self.a.is_null() {
            unsafe {
                archive_read_free(self.a);
            }
        }
    }
}
#[derive(Clone)]
struct Header {
    path: String,
    dir: bool,
    regular: bool,
    size: u64,
    size_known: bool,
    time: i64,
}
impl Reader {
    fn new(name: &str) -> Result<Self, String> {
        let a = unsafe { archive_read_new() };
        if a.is_null() {
            return Err("Cannot allocate archive reader".into());
        }
        let raw = raw_name(name);
        let r = Self {
            a,
            _file: None,
            _source: None,
            raw,
            skipped: 0,
            seen: 0,
            require_stream_metadata: false,
            summary_name_limit: None,
        };
        if unsafe { archive_read_support_filter_all(a) } < WARN
            || unsafe { archive_read_support_format_all(a) } < WARN
        {
            return Err(r.error("Archive support unavailable"));
        }
        if r.raw.is_some() && unsafe { archive_read_support_format_raw(a) } < WARN {
            return Err(r.error("Raw compression unavailable"));
        }
        Ok(r)
    }
    fn error(&self, fallback: &str) -> String {
        let p = unsafe { archive_error_string(self.a) };
        if p.is_null() {
            fallback.into()
        } else {
            unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
        }
    }
    fn local(path: &Path) -> Result<Self, String> {
        // Inspect the resolved inode without opening it for I/O. A FIFO
        // named *.zip otherwise blocks in open before metadata validation,
        // and a device node can have side effects merely by being opened.
        // Pinning the inode also prevents a path replacement between the
        // type check and the actual read. Regular symlinks remain supported.
        let pinned = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_PATH | libc::O_CLOEXEC)
            .open(path)
            .map_err(|e| e.to_string())?;
        Self::pinned(&pinned, path.file_name().and_then(|s| s.to_str()).unwrap_or("archive"))
    }
    fn pinned(pinned: &File, name: &str) -> Result<Self, String> {
        let mut r = Self::new(name)?;
        if !pinned.metadata().map_err(|e| e.to_string())?.is_file() {
            return Err("Archive is not a regular file".into());
        }
        let f = File::open(format!("/proc/self/fd/{}", pinned.as_raw_fd()))
            .map_err(|e| e.to_string())?;
        // Borrow the descriptor until the archive reader has been freed.
        let fd = f.as_raw_fd();
        r._file = Some(f);
        if unsafe { archive_read_open_fd(r.a, fd, BLOCK) } < WARN {
            return Err(r.error("Cannot open archive"));
        }
        Ok(r)
    }
    fn nested(mut self, member: &str) -> Result<Self, String> {
        self.find(member)?;
        let mut r = Self::new(member.rsplit('/').next().unwrap_or(member))?;
        r.summary_name_limit = self.summary_name_limit;
        let mut source = Box::new(Nested {
            parent: self,
            buf: vec![0; BLOCK].into_boxed_slice(),
            total: 0,
            member: member.to_owned(),
        });
        let data = (&mut *source as *mut Nested).cast();
        r._source = Some(source);
        if unsafe { archive_read_open(r.a, data, None, Some(read_nested), None) } < WARN {
            return Err(r.error("Cannot open nested archive"));
        }
        Ok(r)
    }
    fn validate_raw_format(&self) -> Result<(), String> {
        // Only raw-enabled readers need this check, once format bidding is
        // complete. Do not add a per-entry FFI call to normal listings.
        if self.raw.is_none() || self.seen != 0 { return Ok(()); }
        // RAW is a catch-all bidder, not proof that the input is a
        // compressed file. Require an actual libarchive filter for raw
        // streams, including an empty stream selected by its filename.
        let format = unsafe { archive_format(self.a) };
        if format == FORMAT_RAW || format == FORMAT_EMPTY {
            let filters = unsafe { archive_filter_count(self.a) };
            if !(0..filters).any(|index| unsafe { archive_filter_code(self.a, index) } > FILTER_NONE) {
                return Err("Archive has no recognized compression filter".into());
            }
        }
        Ok(())
    }
    fn next(&mut self) -> Result<Option<Header>, String> {
        loop {
            check_cancel()?;
            let mut e = ptr::null_mut();
            let status = unsafe { archive_read_next_header(self.a, &mut e) };
            if status == EOF {
                self.validate_raw_format()?;
                return Ok(None);
            }
            if status != 0 || e.is_null() {
                return Err(self.error("Cannot read archive entry"));
            }
            self.validate_raw_format()?;
            self.seen += 1;
            if self.seen > MAX_MEMBERS {
                return Err("Archive entry limit reached".into());
            }
            let name = unsafe { archive_entry_pathname(e) };
            if name.is_null() {
                self.skipped += 1;
                continue;
            }
            let Ok(raw) = unsafe { CStr::from_ptr(name) }.to_str() else {
                self.skipped += 1;
                continue;
            };
            // The Properties name budget also bounds temporary normalization
            // of a single untrusted header, not just the retained map.
            if self.summary_name_limit.is_some_and(|limit| raw.len() > limit) {
                return Err("Incomplete archive contents: filename memory limit reached".into());
            }
            // Tar created from "." commonly contains an explicit root
            // directory. It is metadata, not an unsafe child or a payload.
            if unsafe { archive_entry_filetype(e) == libc::S_IFDIR
                && archive_entry_hardlink(e).is_null() && archive_entry_symlink(e).is_null() }
                && !raw.starts_with('/') && raw.split('/').all(|c| c.is_empty() || c == ".")
                && !raw.is_empty() {
                continue;
            }
            let path = if raw == "data"
                && self.raw.is_some()
                && unsafe { archive_format(self.a) } == FORMAT_RAW
            {
                self.raw.clone().unwrap()
            } else {
                match safe_name(raw) {
                    Some(n) => n,
                    None => {
                        self.skipped += 1;
                        continue;
                    }
                }
            };
            let kind = unsafe { archive_entry_filetype(e) };
            let dir = kind == libc::S_IFDIR;
            let regular = kind == libc::S_IFREG
                && unsafe {
                    archive_entry_hardlink(e).is_null() && archive_entry_symlink(e).is_null()
                };
            if (!dir && !regular) || (self.summary_name_limit.is_some() && dir && unsafe {
                !archive_entry_hardlink(e).is_null() || !archive_entry_symlink(e).is_null()
            }) {
                self.skipped += 1;
                continue;
            }
            if self.require_stream_metadata && regular &&
                unsafe { archive_entry_size_is_set(e) == 0 ||
                    archive_entry_size(e) < 0 || archive_entry_is_encrypted(e) != 0 } {
                return Err("Archive member requires bounded extraction".into());
            }
            return Ok(Some(Header {
                path,
                dir,
                regular,
                size: unsafe { archive_entry_size(e) }.max(0) as u64,
                size_known: self.summary_name_limit.is_none() || !regular || unsafe {
                    archive_entry_size_is_set(e) != 0 && archive_entry_size(e) >= 0
                },
                time: unsafe { archive_entry_mtime(e) } as i64,
            }));
        }
    }
    fn find(&mut self, name: &str) -> Result<Header, String> {
        while let Some(h) = self.next()? {
            if h.path == name {
                if h.regular { return Ok(h); }
                return Err("Archive member is not a regular file".into());
            }
            if below(&h.path, name) || (h.regular && below(name, &h.path)) {
                return Err("Archive file/directory path conflict".into());
            }
        }
        Err("Archive member not found or not a regular file".into())
    }
    fn copy(&mut self, mut out: impl Write, buffer: &mut [u8], limit: u64) -> Result<u64, String> {
        let mut total = 0u64;
        loop {
            check_cancel()?;
            let n = unsafe { archive_read_data(self.a, buffer.as_mut_ptr().cast(), buffer.len()) };
            if n < 0 {
                return Err(self.error("Cannot decode archive member"));
            }
            if n == 0 {
                return Ok(total);
            }
            total = total
                .checked_add(n as u64)
                .filter(|v| *v <= limit)
                .ok_or("Expanded archive size limit reached")?;
            out.write_all(&buffer[..n as usize])
                .map_err(|e| e.to_string())?;
        }
    }
    fn unique_remaining(&mut self, name: &str) -> Result<(), String> {
        while let Some(h) = self.next()? {
            if h.path == name {
                return Err("Duplicate archive member".into());
            }
            if below(&h.path, name) || (h.regular && below(name, &h.path)) {
                return Err("Archive file/directory path conflict".into());
            }
        }
        Ok(())
    }
    // Closing the nested reader first ends all callbacks. Its parent then
    // verifies the rest of the enclosing member (including CRC) and any
    // duplicate occurrence of the nested source before publication.
    fn finish(mut self) -> Result<(), String> {
        if !self.a.is_null() {
            let status = unsafe { archive_read_free(self.a) };
            self.a = ptr::null_mut();
            if status < 0 {
                return Err("Archive close failed".into());
            }
        }
        if let Some(mut nested) = self._source.take() {
            nested.parent.copy(
                io::sink(),
                &mut nested.buf,
                MAX_NESTED_BYTES.saturating_sub(nested.total),
            )?;
            nested.parent.unique_remaining(&nested.member)?;
            nested.parent.finish()?;
        }
        Ok(())
    }
}
// A clipboard item identifies the exact outer inode and byte version, not
// just a pathname. Nested member names are part of the URI. No extraction
// or archive indexing is needed when creating the clipboard.
fn transfer_identity(m: &fs::Metadata) -> String {
    format!("{}:{}:{}:{}:{}:{}:{}", m.dev(), m.ino(), m.ctime(),
            m.ctime_nsec(), m.size(), m.mtime(), m.mtime_nsec())
}
fn check_transfer_source(l: &Location, expected: &str, f: &File) -> Result<(), String> {
    let matches = |m: fs::Metadata| m.is_file() && transfer_identity(&m) == expected;
    if !f.metadata().is_ok_and(matches) || !fs::metadata(&l.outer).is_ok_and(matches) {
        return Err("Source archive changed since Copy; copy the selection again".into());
    }
    Ok(())
}
#[cfg(myfm_fuse3)]
#[path = "archive_vfs.rs"]
mod vfs;

pub fn mount_stream(mount: &Path, items: &str, control: &Path) -> Result<(), String> {
    #[cfg(myfm_fuse3)]
    { vfs::mount(mount, items, control) }
    #[cfg(not(myfm_fuse3))]
    { let _ = (mount, items); let _ = std::os::unix::net::UnixStream::connect(control); Err("Optional FUSE archive streaming is unavailable".into()) }
}
fn reader(l: &Location) -> Result<Reader, String> {
    let mut r = Reader::local(&l.outer)?;
    for item in &l.nested {
        r = r.nested(item)?;
    }
    Ok(r)
}

/// Resolve an edited slash path by actual archive member types. A regular
/// prefix enters a nested archive, never a directory merely named *.zip.
/// No files are extracted; the final scan validates the resolved directory.
pub fn locate(root: &str, tail: &str) -> Result<(), String> {
    let mut loc = parse(root)?;
    if !loc.member.is_empty() { return Err("Expected an archive root".into()); }
    let mut remaining = if tail.is_empty() { String::new() } else {
        safe_name(tail).ok_or("Invalid archive path")?
    };
    if remaining.is_empty() {
        let mut r = reader(&loc)?;
        while r.next()?.is_some() {}
        r.finish()?;
    }
    while !remaining.is_empty() {
        let mut r = reader(&loc)?;
        let mut regular = None::<String>;
        let mut directory = false;
        let mut explicit_directory = false;
        while let Some(h) = r.next()? {
            if h.regular && (h.path == remaining || below(&remaining, &h.path)) {
                if regular.is_some() { return Err("Conflicting archive path".into()); }
                regular = Some(h.path);
            } else if h.dir && h.path == remaining {
                if explicit_directory { return Err("Duplicate archive directory".into()); }
                explicit_directory = true;
                directory = true;
            } else if below(&h.path, &remaining) {
                directory = true;
            }
        }
        r.finish()?;
        if let Some(member) = regular {
            if directory || loc.nested.len() >= MAX_DEPTH { return Err("Conflicting or overly nested archive path".into()); }
            remaining = remaining[member.len()..].trim_start_matches('/').to_owned();
            loc.nested.push(member);
            // Validate the nested archive even if the edit ends at its root.
            if remaining.is_empty() { let mut r = reader(&loc)?; while r.next()?.is_some() {} r.finish()?; }
        } else if directory {
            loc.member = remaining;
            break;
        } else { return Err("Archive directory not found".into()); }
    }
    let encode = |s: &str| -> String {
        use std::fmt::Write as _;
        let mut out = String::new();
        for b in s.bytes() {
            if b.is_ascii_alphanumeric() || matches!(b, b'-'|b'.'|b'_'|b'~') { out.push(b as char); }
            else { write!(out, "%{b:02X}").unwrap(); }
        }
        out
    };
    let mut uri = format!("archive:/{}!/", encode(loc.outer.to_str().ok_or("Invalid archive source")?));
    for member in loc.nested { uri.push_str(&encode(&member)); uri.push_str("!/"); }
    uri.push_str(&encode(&loc.member));
    print!("{uri}");
    Ok(())
}

pub fn scan(uri: &str, expected:Option<&str>) -> Result<(), String> {
    let loc=parse(uri)?;
    let verify=|reader:Option<&Reader>|->Result<(),String>{
        if let Some(expected)=expected{
            if !fs::metadata(&loc.outer).is_ok_and(|m|m.is_file()&&transfer_identity(&m)==expected) ||
                reader.is_some_and(|r|!reader_source(r).is_ok_and(|m|m.is_file()&&transfer_identity(&m)==expected)){
                return Err("Archive changed while listing; reopen it".into());
            }
        }
        Ok(())
    };
    verify(None)?;
    let mut r=reader(&loc)?;
    verify(Some(&r))?;
    let pinned=if expected.is_some(){Some(reader_file(&r)?.try_clone().map_err(|e|e.to_string())?)}else{None};
    let prefix = if loc.member.is_empty() {
        String::new()
    } else {
        format!("{}/", loc.member)
    };
    let mut entries: BTreeMap<String, Header> = BTreeMap::new();
    let mut explicit = HashSet::new();
    let mut exists = prefix.is_empty();
    let mut explicit_dir = false;
    while let Some(h) = r.next()? {
        if h.regular && (h.path == loc.member || below(&loc.member, &h.path)) {
            return Err("Archive file/directory path conflict".into());
        }
        if h.path == loc.member && h.dir {
            if explicit_dir { return Err("Duplicate archive directory".into()); }
            explicit_dir = true;
            exists = true;
            continue;
        }
        let Some(rest) = h.path.strip_prefix(&prefix) else {
            continue;
        };
        exists = true;
        if rest.is_empty() {
            continue;
        }
        let (name, implicit) = rest
            .split_once('/')
            .map_or((rest, false), |(n, _)| (n, true));
        if name.is_empty() {
            continue;
        }
        if !implicit && !explicit.insert(name.to_owned()) {
            return Err("Duplicate archive member".into());
        }
        let mut child = h.clone();
        child.path = name.to_owned();
        if implicit {
            child.dir = true;
            child.regular = false;
            child.size = 0;
        }
        match entries.entry(name.to_owned()) {
            std::collections::btree_map::Entry::Occupied(entry) => {
                if entry.get().dir != child.dir {
                    return Err("Archive file/directory path conflict".into());
                }
            }
            std::collections::btree_map::Entry::Vacant(entry) => { entry.insert(child); }
        }
    }
    r.finish()?;
    if let (Some(expected),Some(pinned))=(expected,pinned.as_ref()){check_transfer_source(&loc,expected,pinned)?;}
    if !exists {
        return Err("Archive directory not found".into());
    }
    let mut packed = Vec::with_capacity(entries.len());
    let mut names = Vec::new();
    for (name, h) in entries {
        let n = name.as_bytes();
        let offset = u32::try_from(names.len()).map_err(|_| "Archive listing too large")?;
        let len = u32::try_from(n.len()).map_err(|_| "Archive filename too long")?;
        names.extend_from_slice(n);
        packed.push(Entry {
            size: h.size,
            mtime: h.time,
            offset,
            len,
            flags: u32::from(h.dir),
            reserved: 0,
        });
    }
    write_entries(packed, names).map_err(|e| e.to_string())
}
// Scalar, bounded metadata-only Properties scan. No extracted files or
// durable archive index; the temporary name map only detects ambiguity
// and counts implicit directories once for the exact selected subtree.
const SUMMARY_NODES: usize = 100_000;
const SUMMARY_NAMES: usize = 8 * 1024 * 1024;
#[derive(Clone, Copy)]
struct SummaryNode { dir: bool, explicit: bool }
#[derive(Default)]
struct FolderSummary {
    nodes: BTreeMap<String, SummaryNode>,
    names: usize,
    bytes: u64,
    unknown: usize,
}
impl FolderSummary {
    fn insert(&mut self, path: &str, dir: bool, explicit: bool) -> Result<(), String> {
        if let Some(old) = self.nodes.get_mut(path) {
            if old.dir != dir || (old.explicit && explicit) {
                return Err("Incomplete archive contents: duplicate member or file/directory conflict".into());
            }
            old.explicit |= explicit;
            return Ok(());
        }
        let names = self.names.checked_add(path.len()).filter(|n| *n <= SUMMARY_NAMES)
            .ok_or("Incomplete archive contents: filename memory limit reached")?;
        if self.nodes.len() >= SUMMARY_NODES {
            return Err("Incomplete archive contents: item limit reached".into());
        }
        self.nodes.insert(path.to_owned(), SummaryNode { dir, explicit });
        self.names = names;
        Ok(())
    }
    fn add(&mut self, relative: &str, h: &Header) -> Result<(), String> {
        for (i, _) in relative.match_indices('/') {
            check_cancel()?;
            self.insert(&relative[..i], true, false)?;
        }
        self.insert(relative, h.dir, true)?;
        if h.regular {
            if h.size_known {
                self.bytes = self.bytes.checked_add(h.size)
                    .ok_or("Incomplete archive contents: logical size overflow")?;
            } else {
                self.unknown += 1; // bounded by SUMMARY_NODES
            }
        }
        Ok(())
    }
}
fn summary_source(l: &Location, expected: &str, f: &File) -> Result<(), String> {
    check_transfer_source(l, expected, f)
        .map_err(|_| "Archive changed since listing; reopen it".into())
}
#[cfg(test)]
fn folder_summary(uri: &str, expected: &str) -> Result<serde_json::Value, String> {
    folder_summary_progress(uri,expected,&mut super::summary_progress::SummaryProgress::new(false))
}
fn folder_summary_progress(uri: &str, expected: &str, progress:&mut super::summary_progress::SummaryProgress) -> Result<serde_json::Value, String> {
    let loc = parse(uri)?;
    // Check the admitted version before opening bytes, then retain the exact
    // descriptor over nested readers, header traversal and final verification.
    let pinned = OpenOptions::new().read(true)
        .custom_flags(libc::O_PATH | libc::O_CLOEXEC).open(&loc.outer)
        .map_err(|e| e.to_string())?;
    summary_source(&loc, expected, &pinned)?;
    let mut r = Reader::pinned(&pinned, loc.outer.file_name().and_then(|s| s.to_str()).unwrap_or("archive"))?;
    r.summary_name_limit = Some(SUMMARY_NAMES);
    for item in &loc.nested { r = r.nested(item)?; }
    let prefix = if loc.member.is_empty() { String::new() } else { format!("{}/", loc.member) };
    let mut exists = prefix.is_empty();
    let mut explicit_dir = false;
    let mut summary = FolderSummary::default();
    while let Some(h) = r.next()? {
        if h.regular && (h.path == loc.member || below(&loc.member, &h.path)) {
            return Err("Incomplete archive contents: file/directory conflict".into());
        }
        if h.dir && h.path == loc.member {
            if explicit_dir { return Err("Incomplete archive contents: duplicate directory".into()); }
            explicit_dir = true;
            exists = true;
            continue;
        }
        let Some(relative) = h.path.strip_prefix(&prefix) else { continue; };
        if relative.is_empty() { continue; }
        exists = true;
        summary.add(relative, &h)?;
        // Provisional observed metadata only, not a verified total until
        // all remaining headers and the pinned outer identity are checked.
        progress.update(||serde_json::json!({"version":1,"apparent":summary.bytes.to_string(),
            "items":summary.nodes.len(),"unknown":summary.unknown,"skipped":r.skipped,"complete":false}))?;
    }
    // Skipped unsafe/unrepresentable names and special entries cannot
    // reliably be attributed to this subtree. Mark the result conservative.
    let skipped = r.skipped;
    r.finish()?;
    check_cancel()?;
    summary_source(&loc, expected, &pinned)?;
    if !exists { return Err("Archive directory not found".into()); }
    Ok(serde_json::json!({
        "version": 1,
        "apparent": summary.bytes.to_string(),
        "items": summary.nodes.len(),
        "unknown": summary.unknown,
        "skipped": skipped,
        "complete": summary.unknown == 0 && skipped == 0,
    }))
}
pub fn summarize_folder(uri: &str, expected: &str,stream:bool) -> Result<(), String> {
    let mut progress=super::summary_progress::SummaryProgress::new(stream);
    let result = folder_summary_progress(uri, expected,&mut progress)?;
    progress.finish(result)
}
fn create_file(path: &Path) -> io::Result<File> {
    OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(path)
}
pub(crate) fn publish(from: &Path, to: &Path) -> Result<(), String> {
    let from_c = CString::new(from.as_os_str().as_bytes()).map_err(|_| "Invalid staging path")?;
    let to_c = CString::new(to.as_os_str().as_bytes()).map_err(|_| "Invalid destination path")?;
    if unsafe {
        libc::renameat2(
            libc::AT_FDCWD,
            from_c.as_ptr(),
            libc::AT_FDCWD,
            to_c.as_ptr(),
            libc::RENAME_NOREPLACE,
        )
    } == 0
    {
        return Ok(());
    }
    let err = io::Error::last_os_error();
    if from.is_file()
        && matches!(
            err.raw_os_error(),
            Some(libc::ENOSYS | libc::EINVAL | libc::EOPNOTSUPP)
        )
    {
        fs::hard_link(from, to).map_err(|e| e.to_string())?;
        Ok(())
    } else {
        Err(err.to_string())
    }
}
struct Stage(PathBuf, File, File, std::cell::Cell<bool>);
fn fd_path(file: &File) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}",file.as_raw_fd()))
}
fn same_inode(a: &fs::Metadata,b: &fs::Metadata) -> bool {
    (a.dev(),a.ino(),a.mode()&libc::S_IFMT)==(b.dev(),b.ino(),b.mode()&libc::S_IFMT)
}
fn open_directory(path: &Path) -> Result<File,String> {
    OpenOptions::new().read(true).custom_flags(libc::O_PATH|libc::O_DIRECTORY|libc::O_NOFOLLOW|libc::O_CLOEXEC).open(path).map_err(|e|e.to_string())
}
fn dir_child(parent:&File,name:&std::ffi::OsStr,create:bool) -> Result<File,String> {
    if create {
        let name_c=CString::new(name.as_bytes()).map_err(|_|"Invalid directory")?;
        if unsafe{libc::mkdirat(parent.as_raw_fd(),name_c.as_ptr(),0o700)}!=0 {
            let error=io::Error::last_os_error();
            if error.kind()!=io::ErrorKind::AlreadyExists{return Err(error.to_string());}
        }
    }
    let child=crate::delete::open_child(parent,name)?;
    if !child.metadata().map_err(|e|e.to_string())?.is_dir(){return Err("Unsafe staging directory".into());}
    Ok(child)
}
fn new_dir(parent:&File,name:&std::ffi::OsStr)->Result<File,String>{
    let name_c=CString::new(name.as_bytes()).map_err(|_|"Invalid directory")?;
    if unsafe{libc::mkdirat(parent.as_raw_fd(),name_c.as_ptr(),0o700)}!=0{return Err(io::Error::last_os_error().to_string());}
    dir_child(parent,name,false)
}
fn directory_chain(base:&File,relative:&Path) -> Result<File,String> {
    let mut dir=base.try_clone().map_err(|e|e.to_string())?;
    for part in relative.components(){
        let std::path::Component::Normal(name)=part else{return Err("Invalid staging member".into());};
        dir=dir_child(&dir,name,true)?;
    }
    Ok(dir)
}
fn member_file(base:&File,relative:&Path) -> Result<File,String> {
    let name=relative.file_name().ok_or("Invalid staging member")?;
    let parent=directory_chain(base,relative.parent().unwrap_or(Path::new("")))?;
    create_file(&fd_path(&parent).join(name)).map_err(|e|e.to_string())
}
// O_PATH is the authority, but cannot itself be fsynced. Reopen only
// the held directory, never its mutable display pathname.
fn sync_archive_directory(dir:&File)->Result<(),String>{
    let readable=OpenOptions::new().read(true).custom_flags(libc::O_DIRECTORY|libc::O_CLOEXEC)
        .open(fd_path(dir)).map_err(|e|e.to_string())?;
    if !same_inode(&readable.metadata().map_err(|e|e.to_string())?,&dir.metadata().map_err(|e|e.to_string())?){
        return Err("Archive directory changed before synchronization".into());
    }
    readable.sync_all().map_err(|e|e.to_string())
}
// Postorder, one directory synchronization per staged directory. Only
// private generated staging is walked; open_child refuses symlink descent
// and mount crossings. No recursion, whole-filesystem sync or file copy.
fn sync_archive_tree(root:&File)->Result<(),String>{
    let mut stack=vec![(root.try_clone().map_err(|e|e.to_string())?,fs::read_dir(fd_path(root)).map_err(|e|e.to_string())?)];
    while !stack.is_empty(){
        check_cancel()?;
        let entry=stack.last_mut().unwrap().1.next();
        match entry {
            Some(entry)=>{
                let entry=entry.map_err(|e|e.to_string())?;
                let child=crate::delete::open_child(&stack.last().unwrap().0,&entry.file_name())?;
                let meta=child.metadata().map_err(|e|e.to_string())?;
                if meta.is_dir(){
                    // Keep only ancestor handles. A deeper tree that cannot
                    // be synchronized within descriptor limits fails closed.
                    let entries=fs::read_dir(fd_path(&child)).map_err(|e|e.to_string())?;
                    stack.push((child,entries));
                }else if !meta.is_file(){return Err("Unexpected staged archive entry; source not trashed".into());}
            }
            None=>{let(dir,_)=stack.pop().unwrap();sync_archive_directory(&dir)?;}
        }
    }
    check_cancel()
}
fn rename_at(from:&File,name:&std::ffi::OsStr,to:&File,new:&std::ffi::OsStr) -> Result<(),String> {
    let a=CString::new(name.as_bytes()).map_err(|_|"Invalid staging member")?;
    let b=CString::new(new.as_bytes()).map_err(|_|"Invalid destination member")?;
    if unsafe{libc::renameat2(from.as_raw_fd(),a.as_ptr(),to.as_raw_fd(),b.as_ptr(),libc::RENAME_NOREPLACE)}==0{Ok(())}
    else {Err(io::Error::last_os_error().to_string())}
}
fn moved_signature(m:&fs::Metadata)->(u64,u64,u32,u64,i64,i64){
    (m.dev(),m.ino(),m.mode(),m.size(),m.mtime(),m.mtime_nsec())
}
struct Published { path:PathBuf, handle:File, parent:File, stamp:(u64,u64,u32,u64,i64,i64) }
impl Published {
    fn verify(&self)->Result<(),String>{
        let parent=self.path.parent().ok_or("Invalid destination")?;
        let current=fs::symlink_metadata(parent).map_err(|e|e.to_string())?;
        if !same_inode(&current,&self.parent.metadata().map_err(|e|e.to_string())?){return Err("Destination directory changed; source retained".into());}
        let actual=crate::delete::open_child(&self.parent,self.path.file_name().ok_or("Invalid destination")?)?;
        let expected=self.handle.metadata().map_err(|e|e.to_string())?;
        if moved_signature(&actual.metadata().map_err(|e|e.to_string())?)!=self.stamp||moved_signature(&expected)!=self.stamp{return Err("Published archive entry changed; source retained".into());}
        Ok(())
    }
    // The undo token must describe the actual published fd, never adopt a
    // pathname replacement between publication and the receipt emission.
    fn undo_identity(&self)->Option<String>{
        self.verify().ok()?;
        let m=self.handle.metadata().ok()?;
        if !m.is_file()||moved_signature(&m)!=self.stamp{return None;}
        // Rename changes ctime. Read the post-publication token from the
        // owned inode, then compare the currently visible path. If the
        // path changes after this check, the pinned token still cannot
        // authorize the replacement during a later Undo.
        let expected=format!("{}:{}:{}:{}:{}:{}",m.dev(),m.ino(),m.ctime(),m.ctime_nsec(),m.size(),m.mode());
        (crate::undo::identity(&self.path).ok().as_ref()==Some(&expected)).then_some(expected)
    }
}
impl Stage {
    fn verify(&self)->Result<(),String>{
        let parent=self.0.parent().ok_or("Invalid stage")?;
        let current=fs::symlink_metadata(parent).map_err(|e|e.to_string())?;
        if !same_inode(&current,&self.2.metadata().map_err(|e|e.to_string())?){return Err("Destination directory changed".into());}
        let stage=crate::delete::open_child(&self.2,self.0.file_name().ok_or("Invalid stage")?)?;
        if !same_inode(&stage.metadata().map_err(|e|e.to_string())?,&self.1.metadata().map_err(|e|e.to_string())?){return Err("Staging directory changed".into());}
        Ok(())
    }
    fn publish_entry(&self,source:&File,name:&std::ffi::OsStr,expected:File,to:&Path)->Result<Published,String>{
        self.verify()?;
        if to.parent()!=self.0.parent(){return Err("Destination outside pinned directory".into());}
        let new=to.file_name().ok_or("Invalid destination")?;
        let current=crate::delete::open_child(source,name)?;
        let meta=expected.metadata().map_err(|e|e.to_string())?;
        if moved_signature(&current.metadata().map_err(|e|e.to_string())?)!=moved_signature(&meta){self.3.set(true);return Err("Staged archive entry changed; staging retained".into());}
        let parent=self.2.try_clone().map_err(|e|e.to_string())?;
        rename_at(source,name,&self.2,new)?;
        let receipt=Published{path:to.to_path_buf(),handle:expected,parent,stamp:moved_signature(&meta)};
        if let Err(error)=receipt.verify(){
            self.3.set(true);
            // A substitution between check and rename is detectable, not
            // atomically preventable. Restore a still-present moved entry
            // into its original slot only with NOREPLACE; otherwise retain
            // the data at the reported destination, never trash the source.
            if let Ok(moved)=crate::delete::open_child(&self.2,new){
                if let Ok(m)=moved.metadata(){
                    if !same_inode(&m,&meta){let _=rename_at(&self.2,new,source,name);}
                }
            }
            return Err(error);
        }
        Ok(receipt)
    }
}

impl Drop for Stage {
    fn drop(&mut self) {
        // Never recursively remove a replacement directory or mount reached
        // through the original staging pathname. Keep data if the identity
        // or mount boundary has changed since we created the scratch root.
        if self.3.get(){return;}
        let Ok(original)=self.1.metadata() else {return;};
        let Ok(current)=fs::symlink_metadata(&self.0) else {return;};
        if !current.is_dir()||(original.dev(),original.ino())!=(current.dev(),current.ino()){return;}
        let expected=format!("{}:{}:{}:{}:{}:{}",current.dev(),current.ino(),current.ctime(),current.ctime_nsec(),current.size(),current.mode());
        let _=crate::delete::remove_checked(&self.0,Some(&expected));
    }
}
fn resolved_dest(dest: &Path) -> Result<PathBuf, String> {
    let name = dest.file_name().ok_or("Invalid destination")?;
    let parent = dest
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    Ok(parent.canonicalize().map_err(|e| e.to_string())?.join(name))
}
fn available(path: &Path) -> u64 {
    let Ok(c) = CString::new(path.as_os_str().as_bytes()) else {
        return 0;
    };
    let mut st = std::mem::MaybeUninit::<libc::statvfs>::uninit();
    if unsafe { libc::statvfs(c.as_ptr(), st.as_mut_ptr()) } != 0 {
        return 0;
    }
    let st = unsafe { st.assume_init() };
    (st.f_bavail as u64).saturating_mul(st.f_frsize as u64)
}
fn staging(dest: &Path) -> Result<Stage, String> {
    if dest.symlink_metadata().is_ok() {
        return Err("Destination exists".into());
    }
    let parent = dest
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    // Pin the canonical parent chosen by the user. The staging tree is fresh
    // mode 0700, and we never create symlinks/device nodes inside it.
    staging_in(parent)
}
fn staging_in(parent: &Path) -> Result<Stage, String> {
    let parent = parent.canonicalize().map_err(|e| e.to_string())?;
    let parent_handle=open_directory(&parent)?;
    staging_in_pinned(parent,parent_handle)
}
fn staging_in_pinned(parent:PathBuf,parent_handle:File)->Result<Stage,String>{
    let mut pattern=CString::new(fd_path(&parent_handle).join(".myfm-extract-XXXXXX").as_os_str().as_bytes())
        .map_err(|_|"Invalid destination")?.into_bytes_with_nul();
    if unsafe{libc::mkdtemp(pattern.as_mut_ptr().cast())}.is_null(){return Err(io::Error::last_os_error().to_string());}
    use std::os::unix::ffi::OsStringExt;
    let temp=PathBuf::from(std::ffi::OsString::from_vec(pattern[..pattern.len()-1].to_vec()));
    let name=temp.file_name().ok_or("Invalid stage")?;
    let handle=crate::delete::open_child(&parent_handle,name)?;
    let meta=handle.metadata().map_err(|e|e.to_string())?;
    if !meta.is_dir()||meta.uid()!=unsafe{libc::geteuid()}||meta.mode()&0o077!=0{return Err("Unsafe staging directory".into());}
    let stage=Stage(parent.join(name),handle,parent_handle,std::cell::Cell::new(false));
    stage.verify()?;
    Ok(stage)
}

pub fn member(uri: &str, dest: &Path, expected:Option<&str>) -> Result<(), String> {
    member_limited(uri, dest, MAX_MEMBER_BYTES, expected).map(|_| ())
}
fn member_limited(uri: &str, dest: &Path, budget: u64, expected: Option<&str>) -> Result<u64, String> {
    let dest = resolved_dest(dest)?;
    let dest = dest.as_path();
    let loc = parse(uri)?;
    let (mut r, source) = reader_for_selected_source(&loc, expected)?;
    let h = r.find(&loc.member)?;
    let stage = staging(dest)?;
    let limit = MAX_MEMBER_BYTES.min(budget).min(available(&fd_path(&stage.1)));
    if h.size > limit {
        return Err("Archive member exceeds available space or export size limit".into());
    }
    let mut out = member_file(&stage.1,Path::new("member"))?;
    let bytes = r.copy(&mut out, &mut vec![0; BLOCK], limit)?;
    out.flush().map_err(|e| e.to_string())?;
    r.unique_remaining(&loc.member)?;
    r.finish()?;
    check_cancel()?;
    verify_export_source(&loc, expected, source.as_ref())?;
    stage.publish_entry(&stage.1,std::ffi::OsStr::new("member"),out,dest)?;
    Ok(bytes)
}
pub fn extract(uri: &str, dest: &Path) -> Result<(), String> {
    extract_limited(uri, dest, MAX_EXTRACT_BYTES, usize::MAX).map(|_| ())
}
fn extract_limited(uri: &str, dest: &Path, budget: u64, node_budget: usize) -> Result<(u64, usize), String> {
    extract_impl(uri, dest, budget, node_budget, false, false,None,None).map(|(bytes, nodes, _)| (bytes,nodes))
}

fn archive_stem(name: &str) -> String {
    let lower = name.to_ascii_lowercase();
    for suffix in [".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst", ".tgz", ".tbz2", ".txz", ".zip", ".tar", ".7z", ".rar", ".gz", ".xz", ".bz2", ".zst", ".cpio", ".ar", ".iso"] {
        if lower.ends_with(suffix) {
            return safe_name(&name[..name.len()-suffix.len()]).unwrap_or_else(|| "Archive".into());
        }
    }
    safe_name(name).map(|s| format!("{s} extracted")).unwrap_or_else(|| "Archive".into())
}
fn file_signature(meta: &fs::Metadata) -> (u64,u64,i64,i64,u64,u32) {
    (meta.dev(),meta.ino(),meta.ctime(),meta.ctime_nsec(),meta.size(),meta.mode())
}
fn reader_file(reader:&Reader)->Result<&File,String>{
    if let Some(file)=&reader._file{return Ok(file);}
    if let Some(nested)=&reader._source{return reader_file(&nested.parent);}
    Err("Missing archive source".into())
}
// Reject a stale selected outer version before descending into nested
// streams. The actual pinned outer reader and current pathname must both
// match, then keep its descriptor across finish() and final publication.
fn reader_for_selected_source(loc:&Location, expected:Option<&str>) -> Result<(Reader,Option<File>),String> {
    if let Some(expected)=expected {
        if !fs::metadata(&loc.outer).is_ok_and(|m|m.is_file()&&transfer_identity(&m)==expected){
            return Err("Source archive changed since selection; refresh and try again".into());
        }
    }
    let mut reader=Reader::local(&loc.outer)?;
    let pinned=if let Some(expected)=expected {
        let file=reader_file(&reader)?.try_clone().map_err(|e|e.to_string())?;
        verify_export_source(loc,Some(expected),Some(&file))?;
        Some(file)
    }else{None};
    for nested in &loc.nested{reader=reader.nested(nested)?;}
    Ok((reader,pinned))
}
fn verify_export_source(loc:&Location, expected:Option<&str>, pinned:Option<&File>) -> Result<(),String> {
    if let Some(expected)=expected {
        check_transfer_source(loc,expected,pinned.ok_or("Missing archive export source")?)
            .map_err(|_|"Source archive changed since selection; refresh and try again".to_owned())?;
    }
    Ok(())
}
fn reader_source(reader: &Reader) -> Result<fs::Metadata,String> {
    if let Some(file) = &reader._file {return file.metadata().map_err(|e| e.to_string());}
    if let Some(nested) = &reader._source {return reader_source(&nested.parent);}
    Err("Missing archive source".into())
}

pub fn extract_here(uri: &str, dest: &Path, trash: bool,expected:Option<&str>) -> Result<(),String> {
    let (_,_,published) = extract_impl(uri,dest,MAX_EXTRACT_BYTES,usize::MAX,true,trash,
        if trash{expected}else{None},if trash{None}else{expected})?;
    println!("{}", published.display());
    Ok(())
}

#[derive(Clone,Copy)]
struct ArchiveDurability {
    file:fn(&File)->Result<(),String>,
    tree:fn(&File)->Result<(),String>,
    parent:fn(&File)->Result<(),String>,
}
const ARCHIVE_DURABILITY:ArchiveDurability=ArchiveDurability{
    file:|f|f.sync_all().map_err(|e|e.to_string()),
    tree:sync_archive_tree,
    parent:sync_archive_directory,
};
fn extract_impl(uri: &str, dest: &Path, budget: u64, node_budget: usize, smart: bool, trash: bool,expected:Option<&str>,export_expected:Option<&str>) -> Result<(u64, usize, PathBuf), String> {
    extract_impl_with_sync(uri,dest,budget,node_budget,smart,trash,expected,export_expected,ARCHIVE_DURABILITY)
}
fn extract_impl_with_sync(uri: &str, dest: &Path, budget: u64, node_budget: usize, smart: bool, trash: bool,expected:Option<&str>,export_expected:Option<&str>,durability:ArchiveDurability) -> Result<(u64, usize, PathBuf), String> {
    let dest = if smart {dest.canonicalize().map_err(|e|e.to_string())?} else {resolved_dest(dest)?};
    let loc = parse(uri)?;
    // A destructive action is only meaningful for a real local archive,
    // never a nested member or a symlink to a different source inode.
    let trash_identity = if trash {
        if !smart || !loc.nested.is_empty() || !loc.member.is_empty() ||
            !fs::symlink_metadata(&loc.outer).map_err(|e|e.to_string())?.is_file() {
            return Err("Extract and Trash requires a regular local archive".into());
        }
        let identity=crate::undo::identity(&loc.outer)?;
        if expected.is_some_and(|value|value!=identity){return Err("Archive changed since action was offered".into());}
        Some(identity)
    } else {None};
    let (mut r,export_reader) = reader_for_selected_source(&loc,export_expected)?;
    let source_signature = if smart {Some(file_signature(&reader_source(&r)?))} else {None};
    if trash_identity.as_ref().is_some_and(|expected|
        crate::undo::identity(&loc.outer).as_ref() != Ok(expected)) {
        return Err("Archive changed before extraction".into());
    }
    if let Some(expected) = source_signature {
        if !fs::metadata(&loc.outer).is_ok_and(|m| file_signature(&m)==expected) {
            return Err("Archive changed before extraction".into());
        }
    }
    let stage = if smart {staging_in(&dest)?} else {staging(&dest)?};
    let root=new_dir(&stage.1,std::ffi::OsStr::new("contents"))?;
    let root_path=fd_path(&root);
    let prefix = if loc.member.is_empty() {
        String::new()
    } else {
        format!("{}/", loc.member)
    };
    let mut explicit_dir = false;
    let mut found = prefix.is_empty();
    let initial = MAX_EXTRACT_BYTES.min(budget).min(available(&fd_path(&stage.1)));
    let mut remaining = initial;
    let mut nodes = 1usize;
    if nodes > node_budget { return Err("Archive export entry limit reached".into()); }
    let mut scratch = vec![0; BLOCK];
    let mut dirs = HashSet::new();
    let mut first_top:Option<(std::ffi::OsString,File)>=None;
    let mut multiple_top=false;
    while let Some(h) = r.next()? {
        if h.regular && (h.path == loc.member || below(&loc.member, &h.path)) {
            return Err("Archive file/directory path conflict".into());
        }
        if h.path == loc.member && h.dir {
            if explicit_dir { return Err("Duplicate archive directory".into()); }
            explicit_dir = true;
            found = true;
            continue;
        }
        let Some(rest) = h.path.strip_prefix(&prefix) else {
            continue;
        };
        if rest.is_empty() {
            continue;
        }
        found = true;
        // Count all components conservatively, including implicit directories.
        // A tiny compressed entry can otherwise create an unbounded tree.
        if node_budget != usize::MAX {
            nodes = nodes.checked_add(rest.split('/').count()).filter(|n| *n <= node_budget).ok_or("Archive export entry limit reached")?;
        }
        let path=Path::new(rest);
        if h.dir {
            if !dirs.insert(path.to_path_buf()){return Err("Duplicate archive directory".into());}
            directory_chain(&root,path)?;
        } else if h.regular {
            let mut out=member_file(&root,path)?;
            remaining -= r.copy(&mut out, &mut scratch, remaining)?;
            out.flush().map_err(|e|e.to_string())?;
            // Keep/extract retains the existing fast path. A destructive
            // Extract-and-Trash cannot rely on delayed writeback.
            if trash_identity.is_some(){(durability.file)(&out).map_err(|e|format!("Cannot durably confirm archive member; source not trashed: {e}"))?;}
        }
        if !multiple_top {
            let name=path.components().next().and_then(|part|match part{std::path::Component::Normal(n)=>Some(n),_=>None}).ok_or("Invalid staged member")?;
            if let Some((first,_))=&first_top {if first!=name{multiple_top=true;}}
            else{first_top=Some((name.to_os_string(),crate::delete::open_child(&root,name)?));}
        }
    }
    if r.skipped != 0 {
        return Err("Archive contains unsafe names or unsupported link/special entries; extraction was not published".into());
    }
    r.finish()?;
    if !found {
        return Err("Archive directory not found".into());
    }
    check_cancel()?;
    if let Some(expected) = source_signature {
        if !fs::metadata(&loc.outer).is_ok_and(|m| file_signature(&m)==expected) {
            return Err("Archive changed during extraction".into());
        }
    }
    if trash_identity.is_some(){
        (durability.tree)(&root).map_err(|e|if e=="Archive operation cancelled"{e}else{format!("Cannot durably confirm extracted directories; source not trashed: {e}")})?;
        check_cancel()?;
        if let Some(expected)=source_signature {
            if !fs::metadata(&loc.outer).is_ok_and(|m|file_signature(&m)==expected){
                return Err("Archive changed while synchronizing extraction; source not trashed".into());
            }
        }
    }
    let to=if smart {
        if !loc.member.is_empty(){dest.join(loc.member.rsplit('/').next().unwrap())}
        else {
            let mut entries=fs::read_dir(&root_path).map_err(|e|e.to_string())?;
            let first=entries.next().transpose().map_err(|e|e.to_string())?.ok_or("Archive is empty; no files extracted")?;
            if entries.next().transpose().map_err(|e|e.to_string())?.is_none(){
                let name=first.file_name();
                let Some((expected,child))=first_top else{return Err("Missing staged archive member".into());};
                if multiple_top||name!=expected{stage.3.set(true);return Err("Staged archive member set changed".into());}
                let to=dest.join(&name);
                // Verify the enclosing contents inode was not substituted.
                let current=crate::delete::open_child(&stage.1,std::ffi::OsStr::new("contents"))?;
                if !same_inode(&current.metadata().map_err(|e|e.to_string())?,&root.metadata().map_err(|e|e.to_string())?){return Err("Staged archive contents changed".into());}
                verify_export_source(&loc,export_expected,export_reader.as_ref())?;
                let published=stage.publish_entry(&root,&name,child,&to)?;
                return finish_extraction(initial-remaining,nodes,published,&loc,trash_identity.as_deref(),durability.parent);
            }
            let name=loc.nested.last().map(|s|s.rsplit('/').next().unwrap())
                .or_else(||loc.outer.file_name().and_then(|s|s.to_str())).unwrap_or("Archive");
            dest.join(archive_stem(name))
        }
    }else{dest};
    verify_export_source(&loc, export_expected, export_reader.as_ref())?;
    let published=stage.publish_entry(&stage.1,std::ffi::OsStr::new("contents"),root,&to)?;
    finish_extraction(initial-remaining,nodes,published,&loc,trash_identity.as_deref(),durability.parent)
}

fn finish_extraction(bytes:u64,nodes:usize,published:Published,loc:&Location,trash_identity:Option<&str>,sync_parent:fn(&File)->Result<(),String>) -> Result<(u64,usize,PathBuf),String> {
    published.verify()?;
    if let Some(expected) = trash_identity {
        // Do not remove a new or modified archive or trash after cancellation.
        // Destination is already committed; report partial success if trash fails.
        if CANCELLED.load(Ordering::Relaxed) ||
            !crate::undo::identity(&loc.outer).is_ok_and(|id|id==expected) {
            return Err(format!("Extracted to {}, but archive changed or extraction was cancelled; source not trashed",published.path.display()));
        }
        // Persist the no-replace publication in its exact destination
        // parent, then revalidate the receipt and cancellation/source
        // identity. Failure leaves published bytes and the original archive.
        sync_parent(&published.parent).map_err(|e|format!("Extracted to {}, but destination synchronization failed; source not trashed: {e}",published.path.display()))?;
        published.verify().map_err(|e|format!("Published extraction at {} could not be revalidated; source not trashed: {e}",published.path.display()))?;
        if CANCELLED.load(Ordering::Relaxed) ||
            !crate::undo::identity(&loc.outer).is_ok_and(|id|id==expected) {
            return Err(format!("Extracted to {}, but archive changed or extraction was cancelled; source not trashed",published.path.display()));
        }
        let path=loc.outer.to_str().ok_or("Invalid archive source")?;
        crate::trash::move_record_checked(path,Some(expected)).map_err(|e|format!("Extracted to {}, but could not trash source: {e}",published.path.display()))?;
        if crate::undo::identity(&loc.outer).is_ok_and(|id|id==expected) {
            return Err(format!("Extracted to {}, but source remains",published.path.display()));
        }
    }
    Ok((bytes,nodes,published.path))
}

fn archive_transfer_cancel_error(confirmed:usize,uncertain:bool,clean:String)->String{
    if confirmed==0&&!uncertain{return clean;}
    format!("Archive copy cancelled after {confirmed} confirmed item(s) published; completed copies retained{}",
        if uncertain {"; another publication could not be confirmed"}else{""})
}
#[cfg(test)]
#[test]
fn archive_copy_cancellation_distinguishes_publication_receipts(){
    let clean="Archive operation cancelled";
    assert_eq!(archive_transfer_cancel_error(0,false,clean.into()),clean);
    assert!(archive_transfer_cancel_error(1,false,clean.into()).contains("1 confirmed item"));
    assert!(archive_transfer_cancel_error(0,true,clean.into()).contains("publication could not be confirmed"));
}
/// Copy sibling virtual archive entries in one streaming pass. Only final
/// destination-filesystem staging is used, not exported temporary copies.
pub fn transfer_paste(dest: &Path, rows: &[String]) -> Result<(), String> {
    transfer_group(dest,rows,None,None).map(|_| ())
}
pub(super) fn transfer_paste_checked(dest:&crate::drop_ingress::VirtualDestination,rows:&[String])->Result<(),String>{
    transfer_group(&dest.path,rows,None,Some(dest)).map(|_| ())
}
// Fallback external drag exports are one group of siblings into a private
// pre-pinned directory. The GUI advertises no local paths until this
// entire group has returned a successful, bounded receipt.
struct ExportBudget<'a>{bytes:u64,nodes:usize,root:&'a str}
fn checked_export_parent(path:&Path,expected:&str)->Result<(PathBuf,File),String>{
    let named=fs::symlink_metadata(path).map_err(|e|e.to_string())?;
    let canonical=path.canonicalize().map_err(|e|e.to_string())?;
    let fd=open_directory(&canonical)?;
    let meta=fd.metadata().map_err(|e|e.to_string())?;
    if !path.is_absolute()||!named.is_dir()||!same_inode(&named,&meta)||
       meta.uid()!=unsafe{libc::geteuid()}||meta.mode()&0o077!=0||
       format!("{}:{}",meta.dev(),meta.ino())!=expected{
        return Err("Private archive export directory changed".into());
    }
    if fs::read_dir(fd_path(&fd)).map_err(|e|e.to_string())?.next().is_some(){
        return Err("Private archive export directory is not empty".into());
    }
    Ok((canonical,fd))
}
fn add_export_nodes(nodes:&mut usize,amount:usize,limit:usize)->Result<(),String>{
    *nodes=nodes.checked_add(amount).filter(|n|*n<=limit).ok_or("Archive export entry limit reached")?;
    Ok(())
}
fn transfer_group(dest: &Path, rows: &[String],export:Option<ExportBudget<'_>>,checked:Option<&crate::drop_ingress::VirtualDestination>) -> Result<(u64,usize), String> {
    use serde_json::{Value, json};
    let (dest,export_parent)=if let Some(spec)=&export{
        if rows.is_empty()||rows.len()>64||spec.nodes==0||
           rows.iter().any(|row|row.len()>64*1024)||rows.iter().map(String::len).sum::<usize>()>512*1024{
            return Err("Invalid archive export selection or entry limit".into());
        }
        let (dest,fd)=checked_export_parent(dest,spec.root)?;
        (dest,Some(fd))
    }else if let Some(pinned)=checked {pinned.check()?;(pinned.path.clone(),None)}else{(dest.canonicalize().map_err(|e|e.to_string())?,None)};
    if !dest.is_dir() || rows.is_empty() { return Err("Choose a local destination folder".into()); }
    let target_parent=checked.map(|p|fd_path(&p.handle)).unwrap_or_else(||dest.clone());
    struct Item { dir: bool, seen: bool, handle:Option<File> }
    let mut items: BTreeMap<String, Item> = BTreeMap::new();
    let mut source: Option<(Location, String)> = None;
    let mut errors = Vec::new();
    for row in rows {
        let row: Value = serde_json::from_str(row).map_err(|_| "Invalid archive clipboard item")?;
        let uri = row["uri"].as_str().ok_or("Missing archive location")?;
        let identity = row["identity"].as_str().ok_or("Missing archive identity")?;
        let mut loc = parse(uri)?;
        if loc.member.is_empty() { return Err("Select archive members, not the archive root".into()); }
        let (parent, name) = loc.member.rsplit_once('/').unwrap_or(("", &loc.member));
        let name = name.to_owned();
        loc.member = parent.to_owned();
        let dir = match row["kind"].as_str() {
            Some("file") => false, Some("directory") => true,
            _ => return Err("Invalid archive clipboard entry type".into()),
        };
        if let Some((first, stamp)) = &source {
            if first.outer != loc.outer || first.nested != loc.nested || first.member != loc.member || stamp != identity {
                return Err("Archive selections must belong to the same directory and source version".into());
            }
        } else { source = Some((loc, identity.to_owned())); }
        if items.contains_key(&name) { return Err("Duplicate archive clipboard entry".into()); }
        if target_parent.join(&name).symlink_metadata().is_ok() {
            if export.is_some(){return Err(format!("{name}: Destination exists"));}
            errors.push(format!("{name}: Destination exists"));
        } else { items.insert(name, Item {dir, seen:false, handle:None}); }
    }
    if items.is_empty() { return Err(errors.join("\n")); }
    let (loc, identity) = source.ok_or("Missing archive selection")?;
    // Fast rejection before entering a changed, potentially large nested archive.
    if !fs::metadata(&loc.outer).is_ok_and(|m| m.is_file() && transfer_identity(&m) == identity) {
        return Err("Source archive changed since Copy; copy the selection again".into());
    }
    let mut reader = Reader::local(&loc.outer)?;
    let pinned = reader._file.as_ref().ok_or("Missing archive source")?
        .try_clone().map_err(|e| e.to_string())?;
    check_transfer_source(&loc, &identity, &pinned)?;
    for nested in &loc.nested { reader = reader.nested(nested)?; }
    // For export, only the already verified private directory fd can
    // create staging. A renamed/substituted display path cannot redirect
    // the output to a different inode.
    if export.is_some(){check_cancel()?;}
    let stage = if let Some(parent)=export_parent{
        let meta=parent.metadata().map_err(|e|e.to_string())?;
        let current=fs::symlink_metadata(&dest).map_err(|e|e.to_string())?;
        if !current.is_dir()||!same_inode(&current,&meta)||meta.uid()!=unsafe{libc::geteuid()}||
           meta.mode()&0o077!=0||fs::read_dir(fd_path(&parent)).map_err(|e|e.to_string())?.next().is_some(){
            return Err("Private archive export directory changed or is not empty".into());
        }
        staging_in_pinned(dest.clone(),parent)?
    }else if let Some(pinned)=checked{pinned.check()?;staging_in_pinned(dest.clone(),pinned.handle.try_clone().map_err(|e|e.to_string())?)?}else {staging(&dest.join(items.keys().next().unwrap()))?};
    let prefix = if loc.member.is_empty() { String::new() } else { format!("{}/", loc.member) };
    let mut explicit_dirs = HashSet::new();
    let mut parent_seen = false;
    let mut scratch = vec![0; BLOCK];
    let initial=export.as_ref().map_or(MAX_EXTRACT_BYTES,|spec|spec.bytes).min(available(&fd_path(&stage.1)));
    let mut remaining=initial;
    let mut nodes = 0usize;
    while let Some(h) = reader.next()? {
        if h.regular && (h.path == loc.member || below(&loc.member, &h.path)) {
            return Err("Archive file/directory path conflict".into());
        }
        if h.dir && h.path == loc.member {
            if parent_seen { return Err("Duplicate archive directory".into()); }
            parent_seen = true;
            continue;
        }
        let Some(rest) = h.path.strip_prefix(&prefix).filter(|r| !r.is_empty()) else { continue };
        let (name, subpath) = rest.split_once('/').unwrap_or((rest, ""));
        let Some(item) = items.get_mut(name) else { continue };
        if !item.dir {
            if !subpath.is_empty() || !h.regular || item.seen {
                return Err(format!("{name}: duplicate archive member or file/directory conflict"));
            }
            if let Some(spec)=&export{
                add_export_nodes(&mut nodes,1,spec.nodes)?;
                if h.size>remaining{return Err("Archive export size limit reached".into());}
            }
            item.seen = true;
            let mut file=member_file(&stage.1,Path::new(name))?;
            remaining -= reader.copy(&mut file,&mut scratch,remaining.min(MAX_MEMBER_BYTES))?;
            item.handle=Some(file);
        } else {
            if subpath.is_empty() && !h.dir { return Err(format!("{name}: archive directory changed type")); }
            if !item.seen {
                if let Some(spec)=&export{add_export_nodes(&mut nodes,1,spec.nodes)?;}
                item.handle=Some(new_dir(&stage.1,std::ffi::OsStr::new(name))?);
                item.seen=true;
            }
            let root=item.handle.as_ref().ok_or("Missing staged archive directory")?;
            if let Some(spec)=&export{
                // Same conservative per-selected-directory bound as the
                // legacy individual export, including implicit parents.
                if !subpath.is_empty(){add_export_nodes(&mut nodes,subpath.split('/').count(),spec.nodes)?;}
                if h.regular&&h.size>remaining{return Err("Archive export size limit reached".into());}
            }else{
                nodes = nodes.checked_add(rest.split('/').count()).filter(|n| *n <= MAX_MEMBERS)
                    .ok_or("Archive clipboard entry limit reached")?;
            }
            if h.dir {
                directory_chain(root,Path::new(subpath))?;
                if !explicit_dirs.insert(h.path) { return Err("Duplicate archive directory".into()); }
            } else {
                let file=member_file(root,Path::new(subpath))?;
                let bytes=reader.copy(file,&mut scratch,remaining)?;
                remaining -= bytes;
            }
        }
    }
    if reader.skipped != 0 && items.values().any(|item| item.dir) {
        return Err("Archive contains unsafe names or unsupported link/special entries; extraction was not published".into());
    }
    reader.finish()?;
    check_transfer_source(&loc, &identity, &pinned)?;
    if export.is_some()&&items.values().any(|item|!item.seen){
        return Err("Archive export selection is missing".into());
    }
    let total = items.len();
    let mut published=0usize;
    let mut publication_uncertain=false;
    // Bounded (64 selections) export retains each exact publication fd
    // until the final whole-group receipt, not just the last item.
    let mut exported=Vec::new();
    for (i, (name, item)) in items.into_iter().enumerate() {
        if let Err(error)=check_cancel(){
            return Err(archive_transfer_cancel_error(published,publication_uncertain,error));
        }
        if export.is_some()||checked.is_some(){check_transfer_source(&loc,&identity,&pinned)?;}
        if let Some(pinned)=checked{pinned.check()?;}
        let target = dest.join(&name);
        if !item.seen { errors.push(format!("{name}: Archive member not found")); }
        else {
            match stage.publish_entry(&stage.1,std::ffi::OsStr::new(&name),item.handle.ok_or("Missing staged archive item")?,&target) {
                Err(e)=>{
                    if export.is_some(){return Err(format!("{name}: {e}"));}
                    publication_uncertain=true;errors.push(format!("{name}: {e}"));
                }
                Ok(receipt)=>{
                    published+=1;
                    if export.is_none(){
                        println!("changed {}", json!({"path":target,"recursive":true}));
                        if !item.dir {
                            if let Some(id)=receipt.undo_identity(){
                                println!("undo-copy {}", json!({"from":target,"identity":id}));
                            }
                        }
                    }else{exported.push(receipt);}
                }
            }
        }
        if export.is_none(){
            println!("{} {}", i+1, total);
            let _ = io::stdout().flush();
        }
    }
    if export.is_some(){
        check_cancel()?;
        if exported.len()!=total{return Err("Incomplete archive export publication".into());}
        for receipt in &exported{receipt.verify()?;}
        check_transfer_source(&loc,&identity,&pinned)?;
    }
    if errors.is_empty() { Ok((initial-remaining,nodes)) } else { Err(errors.join("\n")) }
}
pub fn export_group(dest:&Path,rows:&[String],bytes:u64,nodes:usize,root:&str)->Result<(),String>{
    let (written,count)=transfer_group(dest,rows,Some(ExportBudget{
        bytes:bytes.min(512*1024*1024),nodes:nodes.min(10_000),root}),None)?;
    println!("{written} {count}");
    Ok(())
}

// A drag only promises a local, read-only copy. Bound the entire group at the
// caller and enforce both byte and entry budgets for every publication here.
pub fn export(uri: &str, dest: &Path, kind: &str, bytes: u64, nodes: usize, expected: &str) -> Result<(), String> {
    let bytes = bytes.min(512 * 1024 * 1024);
    let nodes = nodes.min(10_000);
    if nodes == 0 { return Err("Archive export entry limit reached".into()); }
    let (written, count) = match kind {
        "file" => (member_limited(uri, dest, bytes, Some(expected))?, 1),
        "directory" => {let (bytes,nodes,_) = extract_impl(uri,dest,bytes,nodes,false,false,None,Some(expected))?; (bytes,nodes)},
        _ => return Err("Invalid archive export kind".into()),
    };
    println!("{written} {count}");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    fn summary_header(dir: bool, size: u64, known: bool) -> Header {
        Header { path: String::new(), dir, regular: !dir, size, size_known: known, time: 0 }
    }
    #[test]
    fn summary_counts_implicit_dirs_unknown_and_rejects_ambiguity() {
        let mut s = FolderSummary::default();
        s.add("a/b/c", &summary_header(false, 7, true)).unwrap();
        s.add("a", &summary_header(true, 0, true)).unwrap();
        s.add("a/b/unknown", &summary_header(false, 0, false)).unwrap();
        assert_eq!((s.nodes.len(), s.bytes, s.unknown), (4, 7, 1));
        assert!(s.add("a/b/c", &summary_header(false, 7, true)).is_err());
        assert!(s.add("a/b", &summary_header(false, 0, true)).is_err());
        assert!(s.add("a", &summary_header(true, 0, true)).is_err());
        assert!(s.add("a/b/c/child", &summary_header(false, 1, true)).is_err());
        let mut capped = FolderSummary { names: SUMMARY_NAMES, ..Default::default() };
        assert!(capped.add("x", &summary_header(false, 1, true)).is_err());
        let mut overflow = FolderSummary { bytes: u64::MAX, ..Default::default() };
        assert!(overflow.add("x", &summary_header(false, 1, true)).is_err());
    }
    fn summary_tar(entries: &[(&str, &[u8], u8)]) -> Vec<u8> {
        let mut bytes = Vec::new();
        for &(name, payload, kind) in entries {
            let mut h = [0u8; 512];
            h[..name.len()].copy_from_slice(name.as_bytes());
            h[100..108].copy_from_slice(b"0000600\0");
            h[108..116].copy_from_slice(b"0000000\0");
            h[116..124].copy_from_slice(b"0000000\0");
            h[124..136].copy_from_slice(format!("{:011o}\0", payload.len()).as_bytes());
            h[136..148].copy_from_slice(b"00000000000\0");
            h[148..156].fill(b' ');
            h[156] = kind;
            h[257..263].copy_from_slice(b"ustar\0");
            h[263..265].copy_from_slice(b"00");
            let checksum: u32 = h.iter().map(|&b| u32::from(b)).sum();
            h[148..156].copy_from_slice(format!("{checksum:06o}\0 ").as_bytes());
            bytes.extend_from_slice(&h);
            bytes.extend_from_slice(payload);
            bytes.resize(bytes.len().next_multiple_of(512), 0);
        }
        bytes.extend_from_slice(&[0; 1024]);
        bytes
    }
    #[test]
    fn summary_name_budget_inherits_through_nested_find_and_finish() {
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/archive-summary-names")).unwrap();
        let outer = stage.0.join("outer.tar");
        let inner = summary_tar(&[("entry", b"x", b'0')]);
        let long = "longer-than-the-budget";
        // Exercise the real cap gate with a deliberately tiny test limit;
        // no huge allocation or archive is required. Both parent find()
        // and finish()->unique_remaining() must honor the same scope.
        fs::write(&outer, summary_tar(&[(long, b"", b'0'), ("inner.tar", &inner, b'0')])).unwrap();
        let mut r = Reader::local(&outer).unwrap();
        r.summary_name_limit = Some(16);
        assert!(r.nested("inner.tar").err().unwrap().contains("filename memory limit"));
        fs::write(&outer, summary_tar(&[("inner.tar", &inner, b'0'), (long, b"", b'0')])).unwrap();
        let mut r = Reader::local(&outer).unwrap();
        r.summary_name_limit = Some(16);
        let mut r = r.nested("inner.tar").unwrap();
        assert_eq!(r.summary_name_limit, Some(16));
        assert!(r.next().unwrap().is_some());
        assert!(r.next().unwrap().is_none());
        assert!(r.finish().unwrap_err().contains("filename memory limit"));
        // Ordinary browsing still has no Properties-specific cap.
        let mut normal = Reader::local(&outer).unwrap().nested("inner.tar").unwrap();
        assert_eq!(normal.summary_name_limit, None);
        assert!(normal.next().unwrap().is_some());
        assert!(normal.next().unwrap().is_none());
        normal.finish().unwrap();
    }
    #[test]
    fn summary_nested_declared_size_exact_identity_and_skipped_metadata() {
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/archive-summary-fixture")).unwrap();
        let outer = stage.0.join("outer.tar");
        let inner = summary_tar(&[("folder/a", b"abc", b'0'),
            ("folder/sub/b", b"12345", b'0'), ("folder/sub", b"", b'5'),
            ("elsewhere", b"outside", b'0'), ("../unsafe", b"x", b'0')]);
        fs::write(&outer, summary_tar(&[("inner.tar", &inner, b'0')])).unwrap();
        let outer = outer.canonicalize().unwrap();
        let id = transfer_identity(&outer.metadata().unwrap());
        let uri = format!("archive:/{}!/inner.tar!/folder", outer.display());
        let result = folder_summary(&uri, &id).unwrap();
        assert_eq!(result["apparent"], "8");
        assert_eq!(result["items"], 3);
        assert_eq!(result["unknown"], 0);
        assert_eq!(result["skipped"], 1);
        assert_eq!(result["complete"], false);
        assert!(folder_summary(&format!("{uri}/a"), &id).is_err());
        assert!(folder_summary(&format!("{uri}/missing"), &id).is_err());
        fs::write(&outer, summary_tar(&[("changed", b"new", b'0')])).unwrap();
        assert!(folder_summary(&uri, &id).unwrap_err().contains("changed"));
    }
    #[test]
    fn stage_cleanup_preserves_replacement_inode(){
        fs::create_dir_all(".tmp").unwrap();
        let stage=staging(Path::new(".tmp/archive-stage-fixture")).unwrap();
        let path=stage.0.clone();
        let moved=path.with_extension("original");
        fs::write(path.join("original"),b"keep").unwrap();
        fs::rename(&path,&moved).unwrap();
        fs::create_dir(&path).unwrap();
        fs::write(path.join("replacement"),b"keep").unwrap();
        drop(stage);
        assert_eq!(fs::read(path.join("replacement")).unwrap(),b"keep");
        assert_eq!(fs::read(moved.join("original")).unwrap(),b"keep");
        crate::delete::remove(&path).unwrap();
        crate::delete::remove(&moved).unwrap();
    }

    #[test]
    fn pinned_stage_rejects_replacement_and_symlink_descent() {
        fs::create_dir_all(".tmp").unwrap();
        let outer=staging_in(Path::new(".tmp")).unwrap();
        let base=fd_path(&outer.1);
        let dest=base.join("destination");
        fs::create_dir(&dest).unwrap();
        let stage=staging_in(&dest).unwrap();
        let mut file=member_file(&stage.1,Path::new("data")).unwrap();
        file.write_all(b"genuine").unwrap();
        let moved=dest.join("moved-stage");
        fs::rename(&stage.0,&moved).unwrap();
        fs::create_dir(&stage.0).unwrap();
        fs::write(stage.0.join("data"),b"decoy").unwrap();
        member_file(&stage.1,Path::new("later")).unwrap().write_all(b"pinned").unwrap();
        assert!(stage.publish_entry(&stage.1,std::ffi::OsStr::new("data"),file,&stage.0.parent().unwrap().join("published")).is_err());
        assert!(!dest.join("published").exists());
        assert_eq!(fs::read(stage.0.join("data")).unwrap(),b"decoy");
        assert_eq!(fs::read(moved.join("later")).unwrap(),b"pinned");
        drop(stage);
        let next=staging_in(&dest).unwrap();
        std::os::unix::fs::symlink(&dest,fd_path(&next.1).join("escape")).unwrap();
        assert!(member_file(&next.1,Path::new("escape/unwanted")).is_err());
        assert!(!dest.join("unwanted").exists());
        let mut member=member_file(&next.1,Path::new("expected")).unwrap();member.write_all(b"genuine").unwrap();
        let path=next.0.parent().unwrap().join("published");
        let receipt=next.publish_entry(&next.1,std::ffi::OsStr::new("expected"),member,&path).unwrap();
        let original_token=receipt.undo_identity().expect("fresh published original identity");
        assert_eq!(crate::undo::identity(&path).unwrap(),original_token);
        fs::rename(&path,dest.join("published-original")).unwrap();
        fs::write(&path,b"replacement").unwrap();
        assert_ne!(crate::undo::identity(&path).unwrap(),original_token);
        assert!(receipt.verify().is_err());
        assert!(receipt.undo_identity().is_none(),"replacement must never receive an undo token");
        assert_eq!(fs::read(&path).unwrap(),b"replacement");
        assert_eq!(fs::read(dest.join("published-original")).unwrap(),b"genuine");
    }
    #[test]
    fn extract_and_trash_requires_durable_publication(){
        fs::create_dir_all(".tmp").unwrap();
        let outer=staging_in(Path::new(".tmp")).unwrap();
        let source=outer.0.join("source.tar");
        let bytes=summary_tar(&[("nested/payload",b"synthetic",b'0')]);
        fs::write(&source,&bytes).unwrap();
        let identity=crate::undo::identity(&source).unwrap();
        let uri=format!("archive:/{}!/",source.display());
        let fail_file=ArchiveDurability{file:|_|Err("synthetic delayed file writeback".into()),..ARCHIVE_DURABILITY};
        let fail_tree=ArchiveDurability{tree:|_|Err("synthetic staged directory sync".into()),..ARCHIVE_DURABILITY};
        let fail_parent=ArchiveDurability{parent:|_|Err("synthetic destination sync".into()),..ARCHIVE_DURABILITY};
        for (name,policy,diagnostic,published) in [
            ("file-failure",fail_file,"Cannot durably confirm archive member",false),
            ("tree-failure",fail_tree,"Cannot durably confirm extracted directories",false),
            ("parent-failure",fail_parent,"destination synchronization failed",true),
        ]{
            let dest=outer.0.join(name);fs::create_dir(&dest).unwrap();
            let error=extract_impl_with_sync(&uri,&dest,1024,32,true,true,Some(&identity),None,policy).unwrap_err();
            assert!(error.contains(diagnostic)&&error.contains("source not trashed"),"{error}");
            assert_eq!(fs::read(&source).unwrap(),bytes);
            assert_eq!(crate::undo::identity(&source).unwrap(),identity);
            let entries=fs::read_dir(&dest).unwrap().map(|e|e.unwrap().file_name()).collect::<Vec<_>>();
            if published{
                assert_eq!(entries,vec![std::ffi::OsString::from("nested")]);
                assert_eq!(fs::read(dest.join("nested/payload")).unwrap(),b"synthetic");
            }else{assert!(entries.is_empty(),"failed staging was published or leaked: {entries:?}");}
        }
        // Ordinary Extract must not pay for the destructive-only gates.
        let keep=outer.0.join("keep");fs::create_dir(&keep).unwrap();
        let no_sync=ArchiveDurability{
            file:|_|panic!("keep file sync"),tree:|_|panic!("keep tree sync"),parent:|_|panic!("keep parent sync"),
        };
        let saved=extract_impl_with_sync(&uri,&keep,1024,32,true,false,None,None,no_sync).unwrap().2;
        assert_eq!(saved,keep.join("nested"));
        assert_eq!(fs::read(saved.join("payload")).unwrap(),b"synthetic");
        assert_eq!(fs::read(&source).unwrap(),bytes);
    }
    #[test]
    fn budget_counts_skipped_headers() {
        // Two minimal USTAR regular headers. Start one below the bound;
        // the unsafe first header must count even though next() skips it.
        fn header(name: &[u8]) -> [u8; 512] {
            let mut h = [0u8; 512];
            h[..name.len()].copy_from_slice(name);
            h[100..108].copy_from_slice(b"0000600\0");
            h[108..116].copy_from_slice(b"0000000\0");
            h[116..124].copy_from_slice(b"0000000\0");
            h[124..136].copy_from_slice(b"00000000000\0");
            h[136..148].copy_from_slice(b"00000000000\0");
            h[148..156].fill(b' ');
            h[156] = b'0';
            h[257..263].copy_from_slice(b"ustar\0");
            h[263..265].copy_from_slice(b"00");
            let checksum: u32 = h.iter().map(|&b| u32::from(b)).sum();
            h[148..156].copy_from_slice(format!("{checksum:06o}\0 ").as_bytes());
            h
        }
        fs::create_dir_all(".tmp").unwrap();
        let stage = staging(Path::new(".tmp/archive-budget-fixture")).unwrap();
        let path = stage.0.join("headers.tar");
        let mut file = create_file(&path).unwrap();
        file.write_all(&header(b"../unsafe")).unwrap();
        file.write_all(&header(b"safe")).unwrap();
        file.write_all(&[0; 1024]).unwrap();
        drop(file);
        let mut r = Reader::local(&path).unwrap();
        r.seen = MAX_MEMBERS - 1;
        assert!(r.next().err().unwrap().contains("entry limit"));
        assert_eq!(r.skipped, 1);
    }
    #[test]
    fn uri_validates_paths() {
        let p = parse("archive:/%2Ftmp%2Fa.zip!/dir%2Finner.zip!/hello%20world").unwrap();
        assert_eq!(p.outer, Path::new("/tmp/a.zip"));
        assert_eq!(p.nested, ["dir/inner.zip"]);
        assert_eq!(p.member, "hello world");
        for x in [
            "archive:/relative!/",
            "archive:/%2Fa.zip!/%2E%2E%2Fetc",
            "archive:/%2Fa.zip!/%2Fetc",
            "archive:/%2Fa.zip!/%00",
        ] {
            assert!(parse(x).is_err())
        }
    }
}

/// Create the archive in a pinned private same-directory staging tree.
/// Compression helpers write the already-open descriptor, never a mutable
/// destination pathname; publication verifies identity and cannot overwrite.
pub fn compress(dest: &Path, base: &Path, names: &[String]) -> Result<(), String> {
    use std::process::{Command, Stdio};
    let dest = resolved_dest(dest)?;
    let dest = dest.as_path();
    if names.is_empty() {
        return Err("No files selected".into());
    }
    if dest.symlink_metadata().is_ok() {
        return Err("Archive exists".into());
    }
    if !names
        .iter()
        .all(|n| safe_name(n).as_deref() == Some(n.as_str()) && !n.contains('/'))
    {
        return Err("Invalid archive input name".into());
    }
    let parent = dest.parent().ok_or("Invalid archive destination")?;
    let base_real = base.canonicalize().map_err(|e| e.to_string())?;
    let base_handle = open_directory(&base_real)?;
    let base_pinned = fd_path(&base_handle);
    for n in names {
        let input = base_real.join(n);
        if fs::symlink_metadata(base_pinned.join(n)).is_ok_and(|m| m.is_dir()) && parent.starts_with(&input) {
            return Err("Archive destination cannot be inside a selected directory".into());
        }
    }
    let lower = dest.to_string_lossy().to_ascii_lowercase();
    let mut c = if lower.ends_with(".xz") && !lower.ends_with(".tar.xz")
        || lower.ends_with(".gz") && !lower.ends_with(".tar.gz")
        || lower.ends_with(".bz2") && !lower.ends_with(".tar.bz2")
    {
        if names.len() != 1
            || !fs::symlink_metadata(base_pinned.join(&names[0])).is_ok_and(|m| m.is_file())
        {
            return Err("Single-file compression requires one regular file".into());
        }
        let program = if lower.ends_with(".xz") {
            "xz"
        } else if lower.ends_with(".gz") {
            "gzip"
        } else {
            "bzip2"
        };
        let mut c = Command::new(program);
        // A literal file named "-" must not become compressor stdin.
        c.args(["-c", "--"]).arg(Path::new(".").join(&names[0]));
        c
    } else {
        let mut c = Command::new("bsdtar");
        c.arg("-c");
        if lower.ends_with(".zip") {
            c.arg("--format=zip");
        } else if lower.ends_with(".tar.xz") || lower.ends_with(".txz") {
            c.arg("-J");
        } else if lower.ends_with(".tar.gz") || lower.ends_with(".tgz") {
            c.arg("-z");
        } else if lower.ends_with(".tar.bz2") || lower.ends_with(".tbz2") {
            c.arg("-j");
        } else if lower.ends_with(".tar.zst") {
            c.arg("--zstd");
        } else if !lower.ends_with(".tar") {
            return Err("Unsupported archive extension".into());
        }
        // libarchive's stdout mode pads the final block (even with -b 1).
        // A named regular-file output avoids invalid trailing bytes in zstd
        // and retains the same child-owned staging inode via its stdout FD.
        c.args(["-f", "/proc/self/fd/1", "--"]).args(names);
        c
    };
    let stage = staging(dest)?;
    let name = std::ffi::OsStr::new("archive");
    let file = member_file(&stage.1, Path::new(name))?;
    // chdir occurs while the pinned directory handle is still available,
    // before exec closes it; selected relative names remain conventional.
    // Stdio owns a clone, so the helper cannot reopen a substituted output.
    c.current_dir(&base_pinned)
        .stdout(Stdio::from(file.try_clone().map_err(|e|e.to_string())?));
    let result = (|| {
        check_cancel()?;
        let mut child = c.spawn().map_err(|e| e.to_string())?;
        loop {
            if check_cancel().is_err() {
                let _ = child.kill();
                if child.wait().is_err(){
                    stage.3.set(true);
                    return Err("Archive cancellation could not confirm helper exit; staging retained".into());
                }
                return Err("Archive operation cancelled".into());
            }
            match child.try_wait() {
                Ok(Some(status)) => {
                    if !status.success() {return Err("Archive creation failed".into());}
                    break;
                }
                Ok(None) => std::thread::sleep(std::time::Duration::from_millis(50)),
                Err(error) => {
                    // Never drop the stage while the exact helper may still
                    // have writable ownership of its descriptor.
                    let _=child.kill();
                    if child.wait().is_err(){stage.3.set(true);}
                    return Err(error.to_string());
                }
            }
        }
        check_cancel()?;
        stage.publish_entry(&stage.1,name,file.try_clone().map_err(|e|e.to_string())?,dest)?;
        Ok(())
    })();
    if result.is_err() {
        // Even on cancellation, a different entry placed in our stage must
        // not disappear through Stage::drop. Fail closed on missing/uncertain
        // identity rather than recursively cleaning a substituted tree.
        let matches = crate::delete::open_child(&stage.1,name).ok()
            .and_then(|current|Some(same_inode(&current.metadata().ok()?,&file.metadata().ok()?)))
            .unwrap_or(false);
        if !matches {stage.3.set(true);}
    }
    result
}
