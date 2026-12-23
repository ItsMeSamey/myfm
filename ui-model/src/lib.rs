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

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        ffi::CString,
        fs,
        os::unix::{ffi::OsStrExt, fs::symlink},
        path::PathBuf,
    };
    struct Fixture(PathBuf);
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    #[test]
    fn bounded_mime_prefix_refuses_symlink_fifo_and_directory() {
        let parent = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../.tmp");
        fs::create_dir_all(&parent).unwrap();
        let id = format!(
            "mime-prefix-{}-{:?}",
            std::process::id(),
            std::thread::current().id()
        );
        let f = Fixture(parent.join(id));
        fs::create_dir(&f.0).unwrap();
        let regular = f.0.join("regular");
        fs::write(&regular, b"owned mime fixture").unwrap();
        let link = f.0.join("link");
        symlink(&regular, &link).unwrap();
        let fifo = f.0.join("fifo");
        let name = CString::new(fifo.as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(name.as_ptr(), 0o600) }, 0);
        let mut out = [0u8; 5];
        let mut read = |path: &std::path::Path| {
            let raw = path.as_os_str().as_bytes();
            unsafe { myfm_read_prefix(raw.as_ptr(), raw.len(), out.as_mut_ptr(), out.len()) }
        };
        assert_eq!(read(&link), 0);
        assert_eq!(read(&fifo), 0);
        assert_eq!(read(&f.0), 0);
        assert_eq!(read(&regular), 5);
        assert_eq!(&out, b"owned");
    }
}
