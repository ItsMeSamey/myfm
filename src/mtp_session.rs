//! A single opened MTP device session. Android object handles are session
//! scoped; never reopen a device behind an existing handle or retry transfers.
use super::Entry;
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
};
const ROOT: u32 = u32::MAX;
const MAX_ROWS: usize = 1_000_000;
const MAX_ARENA: usize = 32 * 1024 * 1024;
const MAX_VISITED: usize = 4096;
const MAX_COMMAND: usize = 128 * 1024;
const OK: u32 = 0;
const ERROR: u32 = 1;
const LOST: u32 = 2;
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
impl Device {
    fn request(
        &self,
        storage: u32,
        parent: u32,
        op: u32,
        fd: i32,
        name: Option<&CStr>,
        size: u64,
    ) -> Result<Rows, (u32, String)> {
        let mut rows = Rows::default();
        let r = unsafe {
            mtp_session_request(
                self.0.as_ptr(),
                storage,
                parent,
                op,
                fd,
                name.map_or(std::ptr::null(), CStr::as_ptr),
                size,
                emit,
                (&mut rows as *mut Rows).cast(),
            )
        };
        if r == -2 {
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
#[derive(Default)]
struct Admission {
    storages: Vec<u32>,
    visited: HashMap<(u32, u32), u32>,
    latest: Option<(u32, u32)>,
    folders: Vec<u32>,
    files: Vec<(u32, u64)>,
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
        self.latest = None;
        self.folders.clear();
        self.files.clear();
        if ids.len() == 2 {
            self.storages.clear();
            self.storages
                .extend(rows.entries.iter().map(|e| e.reserved));
            self.storages.sort_unstable();
            if invalid_sorted_ids(&self.storages) {
                self.storages.clear();
                self.visited.clear();
                return Err(rejected("MTP directory returned invalid or duplicate object handles"));
            }
            self.visited
                .retain(|&(storage, _), _| self.storages.binary_search(&storage).is_ok());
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
fn download(device: &Device, ids: &[u32], expected: u64, dest: &Path, stage: &Path) -> Result<(), (u32, String)> {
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
    device.request(ids[2], ids[3], 1, file.as_raw_fd(), None, 0)?;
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
    drop(file);
    super::archive::publish(&stage.0, dest).map_err(rejected)
}
fn upload(device: &Device, ids: &[u32], path: &Path) -> Result<(), (u32, String)> {
    let name = CString::new(
        path.file_name()
            .ok_or_else(|| rejected("Invalid upload path"))?
            .as_bytes(),
    )
    .map_err(|_| rejected("Invalid upload name"))?;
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
    device.request(
        ids[2],
        Admission::parent(ids),
        2,
        file.as_raw_fd(),
        Some(&name),
        metadata.len(),
    )?;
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
    response(&mut out, 0, OK, b"", None).map_err(|e| e.to_string())?;
    let mut admission = Admission::default();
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
        let result = (|| -> Result<Option<Rows>, (u32, String)> {
            let ids = location(uri)
                .filter(|v| v[..2] == endpoint)
                .ok_or_else(|| rejected("MTP request belongs to a different or invalid session"))?;
            match op {
                "scan" if admission.allowed_dir(&ids) => {
                    let rows = match device.request(
                        *ids.get(2).unwrap_or(&0),
                        Admission::parent(&ids),
                        0,
                        -1,
                        None,
                        0,
                    ) {
                        Ok(rows) => rows,
                        Err(error) => {
                            // Failed refresh of the very listing from which
                            // transfers are admitted makes those receipts stale.
                            if ids.len()==2 || admission.latest==Some((ids[2],Admission::parent(&ids))) {
                                admission.latest=None;
                                admission.folders.clear();
                                admission.files.clear();
                            }
                            return Err(error);
                        }
                    };
                    admission.update(&ids, &rows)?;
                    Ok(Some(rows))
                }
                "get" => {
                    let expected=admission.admitted_size(&ids).ok_or_else(|| rejected("MTP file not admitted in this session; open its folder again"))?;
                    download(
                        &device,
                        &ids,
                        expected,
                        Path::new(request["path"].as_str().unwrap_or("")),
                        Path::new(request["stage"].as_str().unwrap_or("")),
                    )?;
                    Ok(None)
                }
                "put" if admission.allowed_put(&ids) => {
                    upload(
                        &device,
                        &ids,
                        Path::new(request["path"].as_str().unwrap_or("")),
                    )?;
                    Ok(None)
                }
                _ => Err(rejected(
                    "MTP object not admitted in this session; open its device/folder again",
                )),
            }
        })();
        match result {
            Ok(rows) => response(&mut out, id, OK, b"", rows.as_ref()),
            Err((status, message)) => {
                response(&mut out, id, status, message.as_bytes(), None)
                    .map_err(|e| e.to_string())?;
                if status == LOST {
                    break;
                }
                continue;
            }
        }
        .map_err(|e| e.to_string())?;
    }
    Ok(())
}
