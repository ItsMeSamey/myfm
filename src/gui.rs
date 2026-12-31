//! The app has one installed executable. Only GUI/default CLI operations map
//! Qt; filesystem workers and the linked host never load Qt or graphics.
use std::{
    ffi::{CStr, CString, OsString},
    fs::OpenOptions,
    os::{
        fd::AsRawFd,
        unix::{
            ffi::OsStrExt,
            fs::{MetadataExt, OpenOptionsExt},
        },
    },
    path::{Path, PathBuf},
    process::ExitCode,
};
fn load_path() -> Result<PathBuf, String> {
    let exe = std::env::current_exe().map_err(|e| e.to_string())?;
    let parent = exe.parent().ok_or("Missing executable directory")?;
    if parent == Path::new("/usr/bin") {
        return Ok(PathBuf::from("/usr/lib/myfm/libmyfm_gui.so"));
    }
    // A source checkout/private test installs the exact same GUI module next
    // to the executable. There is no system fallback, search path or shim.
    Ok(parent.join("libmyfm_gui.so"))
}
fn run(args: Vec<OsString>) -> Result<i32, String> {
    let path = load_path()?;
    let file = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(&path)
        .map_err(|e| format!("Open MyFm GUI module {}: {e}", path.display()))?;
    let meta = file.metadata().map_err(|e| e.to_string())?;
    let installed = path.starts_with("/usr/lib/myfm");
    let uid = unsafe { libc::geteuid() };
    if !meta.is_file() || meta.mode() & 0o022 != 0 || meta.uid() != if installed { 0 } else { uid }
    {
        return Err("MyFm GUI module ownership or mode is invalid".into());
    }
    let fd = CString::new(format!("/proc/self/fd/{}", file.as_raw_fd())).unwrap();
    let handle = unsafe { libc::dlopen(fd.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL) };
    if handle.is_null() {
        return Err(dlerror());
    }
    // The module stays mapped until exit, including Qt static destructors.
    let symbol = unsafe { libc::dlsym(handle, c"myfm_qt_main_v2".as_ptr()) };
    if symbol.is_null() {
        return Err(dlerror());
    }
    type CopyNamePlanner=unsafe extern "C" fn(*const u8,usize,u8,u32,*mut u8,usize)->usize;
    type Main = unsafe extern "C" fn(libc::c_int, *mut *mut libc::c_char,CopyNamePlanner) -> libc::c_int;
    let entry: Main = unsafe { std::mem::transmute(symbol) };
    let mut bytes: Vec<Vec<u8>> = args
        .iter()
        .map(|a| {
            let mut b = a.as_os_str().as_bytes().to_vec();
            b.push(0);
            b
        })
        .collect();
    let mut argv: Vec<*mut libc::c_char> =
        bytes.iter_mut().map(|b| b.as_mut_ptr().cast()).collect();
    argv.push(std::ptr::null_mut());
    let count = libc::c_int::try_from(args.len()).map_err(|_| "Too many arguments")?;
    Ok(unsafe { entry(count, argv.as_mut_ptr(),crate::self_copy::copy_name_candidate) })
}
fn dlerror() -> String {
    let ptr = unsafe { libc::dlerror() };
    if ptr.is_null() {
        "MyFm GUI module unavailable".into()
    } else {
        unsafe { CStr::from_ptr(ptr) }
            .to_string_lossy()
            .into_owned()
    }
}
pub(crate) fn main(args: Vec<OsString>) -> ExitCode {
    match run(args) {
        Ok(code) => ExitCode::from(code as u8),
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}
