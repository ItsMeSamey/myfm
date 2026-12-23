use std::{
    collections::HashSet,
    ffi::CString,
    fs,
    os::unix::ffi::OsStrExt,
    path::{Path, PathBuf},
};
fn move_safe(a: &Path, b: &Path) -> Result<(), String> {
    let a = CString::new(a.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let b = CString::new(b.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    if unsafe {
        libc::renameat2(
            libc::AT_FDCWD,
            a.as_ptr(),
            libc::AT_FDCWD,
            b.as_ptr(),
            libc::RENAME_NOREPLACE,
        )
    } == 0
    {
        Ok(())
    } else {
        Err(std::io::Error::last_os_error().to_string())
    }
}
pub fn plan(paths: &[String], pattern: &str) -> Result<Vec<(PathBuf, PathBuf)>, String> {
    if !pattern.contains("{n}") && !pattern.contains("{name}") {
        return Err("Use {n} or {name} in the pattern".into());
    }
    let mut targets = HashSet::new();
    let mut result = Vec::new();
    for (i, p) in paths.iter().enumerate() {
        let src = PathBuf::from(p);
        fs::symlink_metadata(&src).map_err(|e| e.to_string())?;
        let name = src
            .file_stem()
            .and_then(|n| n.to_str())
            .ok_or("Invalid filename")?;
        let mut new = pattern
            .replace("{n}", &(i + 1).to_string())
            .replace("{name}", name);
        if let Some(ext) = src.extension().and_then(|e| e.to_str()) {
            new.push('.');
            new.push_str(ext);
        }
        if new.is_empty() || new == "." || new == ".." || new.contains('/') || new.contains('\0') {
            return Err("Invalid destination name".into());
        }
        let dst = src.with_file_name(new);
        if !targets.insert(dst.clone()) {
            return Err("Duplicate destination".into());
        }
        if src != dst && fs::symlink_metadata(&dst).is_ok() {
            return Err(format!("Destination exists: {}", dst.display()));
        }
        result.push((src, dst));
    }
    Ok(result)
}
pub fn run(paths: &[String], pattern: &str, preview: bool) -> Result<(), String> {
    let plan = plan(paths, pattern)?;
    if preview {
        for (a, b) in plan {
            println!("{}", serde_json::json!({"from":a,"to":b}));
        }
        return Ok(());
    }
    let mut done = Vec::new();
    for (a, b) in &plan {
        if a == b {
            continue;
        }
        if let Err(e) = move_safe(a, b) {
            let mut errors = vec![e];
            for (a, b) in done.into_iter().rev() {
                if let Err(e) = move_safe(b, a) {
                    errors.push(format!("Rollback failed: {e}"));
                }
            }
            return Err(errors.join("\n"));
        }
        done.push((a.as_path(), b.as_path()));
    }
    Ok(())
}
