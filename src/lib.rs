//! GUI-independent application models and their narrow C ABI.
mod directory_model;

/// Read a bounded regular-file prefix without following symlinks or blocking
/// on a FIFO/device. The caller owns the output buffer, no allocation crosses ABI.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_read_prefix(
    path: *const u8,
    len: usize,
    out: *mut u8,
    cap: usize,
) -> usize {
    use std::{
        ffi::OsStr,
        fs::OpenOptions,
        io::Read,
        os::unix::{ffi::OsStrExt, fs::OpenOptionsExt},
        path::Path,
        slice,
    };
    if path.is_null() || out.is_null() || len > isize::MAX as usize || cap > 16384 || cap == 0 {
        return 0;
    }
    let name = OsStr::from_bytes(unsafe { slice::from_raw_parts(path, len) });
    let Ok(mut file) = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NONBLOCK | libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(Path::new(name))
    else {
        return 0;
    };
    if !file.metadata().is_ok_and(|m| m.is_file()) {
        return 0;
    }
    // The C++ adapter may supply uninitialized QByteArray storage; Read
    // requires an initialized byte slice. Initialize only after open succeeds.
    unsafe { std::ptr::write_bytes(out, 0, cap) };
    let out = unsafe { slice::from_raw_parts_mut(out, cap) };
    let mut n = 0;
    while n < cap {
        match file.read(&mut out[n..]) {
            Ok(0) => break,
            Ok(k) => n += k,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(_) => break,
        }
    }
    n
}
