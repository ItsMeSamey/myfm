use std::{fs, os::unix::fs::MetadataExt, path::Path};
use std::ffi::CString;
use std::os::unix::ffi::OsStrExt;
pub fn identity(p: &Path) -> Result<String, String> {
    let m = fs::symlink_metadata(p).map_err(|e| e.to_string())?;
    Ok(format!(
        "{}:{}:{}:{}:{}:{}",
        m.dev(),
        m.ino(),
        m.ctime(),
        m.ctime_nsec(),
        m.size(),
        m.mode()
    ))
}
pub fn reverse(from: &Path, to: &Path, expected: &str) -> Result<(), String> {
    if identity(from)? != expected {
        return Err("File changed since operation; undo refused".into());
    }
    super::transfer(from, to, true)
}

pub fn uncopy(file: &Path, expected: &str) -> Result<(), String> {
    let meta = fs::symlink_metadata(file).map_err(|e| e.to_string())?;
    if !meta.is_file() && !meta.file_type().is_symlink() {
        return Err("Undo copy of a directory is not yet supported".into());
    }
    if identity(file)? != expected {
        return Err("File changed since copy; undo refused".into());
    }
    let output = std::process::Command::new("gio").args(["trash", "--"]).arg(file)
        .output().map_err(|e| e.to_string())?;
    if !output.status.success() || fs::symlink_metadata(file).is_ok() {
        return Err(String::from_utf8_lossy(&output.stderr).into_owned());
    }
    Ok(())
}
pub fn untrash(file:&Path, expected:&str)->Result<(),String>{
    if identity(file)?!=expected {
        return Err("Trash item changed since deletion; undo refused".into());
    }
    super::trash::change("restore",&file.to_string_lossy())
}

pub fn rename_record(from: &Path, to: &Path) -> Result<(), String> {
    let s = CString::new(from.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let d = CString::new(to.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    if unsafe {
        libc::renameat2(libc::AT_FDCWD, s.as_ptr(), libc::AT_FDCWD, d.as_ptr(), libc::RENAME_NOREPLACE)
    } != 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    println!("{}", identity(to)?);
    Ok(())
}
