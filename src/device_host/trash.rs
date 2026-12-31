//! Remote trash uses the existing exact checked desktop worker; no extra
//! privilege path, no recursive mutation of unreviewed descendants.
use super::{
    DIR, DeviceHost, Grants, Result, as_path, bool_field, command, denied, fs as access, hash,
    mime, require, subpath, text,
};
use serde_json::{Value, json};
use std::{
    fs::{Metadata, OpenOptions},
    os::{
        fd::AsRawFd,
        unix::fs::{MetadataExt, OpenOptionsExt},
    },
    path::Path,
    process::Command,
    time::{Duration, Instant},
};
pub(super) fn trash_root() -> Value {
    json!({"id":"trash","name":"Trash","mime":DIR,"size":0,"writable":false,"rename":false,"move":false,"delete":false})
}
fn timestamp(raw: &str) -> Result<i64> {
    use chrono::{Local, NaiveDateTime, TimeZone};
    let date = NaiveDateTime::parse_from_str(raw, "%Y-%m-%dT%H:%M:%S%.f")?;
    Ok(Local
        .from_local_datetime(&date)
        .earliest()
        .ok_or_else(denied)?
        .timestamp_millis())
}
fn stored_identity(m: &Metadata) -> String {
    format!(
        "{}:{}:{}:{}:{}:{}",
        m.dev(),
        m.ino(),
        m.ctime(),
        m.ctime_nsec(),
        m.size(),
        m.mode()
    )
}
fn html(s: &str) -> String {
    s.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
        .replace('\'', "&#x27;")
}
impl DeviceHost {
    pub(super) fn desktop_review(&mut self, path: &Path, info: &Metadata) -> bool {
        let Some(parent) = path.parent() else {
            return false;
        };
        let Ok(meta) = parent.symlink_metadata() else {
            return false;
        };
        if !self.hardware || meta.uid() != 0 || !meta.is_dir() {
            return false;
        }
        let writable =
            std::ffi::CString::new(std::os::unix::ffi::OsStrExt::as_bytes(parent.as_os_str()))
                .is_ok_and(|p| unsafe { libc::access(p.as_ptr(), libc::W_OK | libc::X_OK) } == 0);
        if !(meta.mode() & libc::S_ISVTX != 0 && info.uid() == 0
            || meta.mode() & 0o022 == 0 && !writable)
        {
            return false;
        }
        let now = Instant::now();
        if self
            .notice_at
            .is_none_or(|prev| now.duration_since(prev) >= Duration::from_secs(15))
        {
            self.notice_at = Some(now);
            let mut cmd = Command::new("/usr/bin/busctl");
            cmd.args([
                "--user",
                "call",
                "org.freedesktop.Notifications",
                "/org/freedesktop/Notifications",
                "org.freedesktop.Notifications",
                "Notify",
                "susssasa{sv}i",
                "MyFm",
                "0",
                "system-file-manager",
                "Linked device requested deletion",
            ])
            .arg(format!(
                "{}\nReview in MyFm on this PC. Nothing was deleted.",
                html(&path.to_string_lossy())
            ))
            .args(["0", "0", "12000"]);
            let _ = command::capture(cmd, 2, 1024, None);
        }
        true
    }
    fn trash_parent(&self, path: &Path, grants: &Grants) -> Result<(String, bool)> {
        require(
            path.is_absolute()
                && !path
                    .components()
                    .any(|c| matches!(c, std::path::Component::ParentDir))
                && !self.boundaries.iter().any(|p| p.starts_with(path)),
        )?;
        let parent = path.parent().ok_or_else(denied)?;
        let root = parent
            .ancestors()
            .find(|p| self.boundaries.contains(*p))
            .ok_or_else(denied)?;
        let root = as_path(root)?;
        let grant = grants.get(root).ok_or_else(denied)?;
        require(bool_field(grant, "writable"))?;
        if root == "/" {
            let parts: Vec<_> = path.components().collect();
            require(
                parts.len() > 2
                    && !path.starts_with("/tmp")
                    && !path.starts_with("/run")
                    && access::allowed_system_path(path)
                    && (!path.starts_with("/home") || path.starts_with(&self.home)),
            )?;
        }
        let volume = grant.get("volume").is_some();
        access::confined_name(
            path.file_name()
                .and_then(|n| n.to_str())
                .ok_or_else(denied)?,
            volume,
        )?;
        let parts = parent
            .strip_prefix(root)?
            .components()
            .map(|p| p.as_os_str().to_str().ok_or_else(denied).map(str::to_owned))
            .collect::<Result<Vec<_>>>()?;
        let opened = access::opened(&self.home, root, &parts, false, volume)?;
        require(opened.info.is_dir() && opened.binding == text(grant, "binding")?)?;
        require(
            unsafe {
                libc::faccessat(
                    opened.file.as_raw_fd(),
                    c".".as_ptr(),
                    libc::W_OK | libc::X_OK,
                    0,
                )
            } == 0,
        )?;
        Ok((opened.binding, volume))
    }
    fn trash_entry(&self, row: &Value, grants: &Grants, wanted: &str) -> Result<Option<Value>> {
        let path = Path::new(text(row, "original")?);
        let (binding, volume) = self.trash_parent(path, grants)?;
        require(
            path.components().collect::<std::path::PathBuf>().to_str()
                == Some(text(row, "original")?)
                && !bool_field(row, "symlink"),
        )?;
        let key = format!(
            "trash_{}",
            hash(serde_json::to_vec(&json!([binding, row]))?)
        );
        if wanted != "trash" && key != wanted {
            return Ok(None);
        }
        let stored = Path::new(text(row, "file")?);
        let name = stored
            .file_name()
            .and_then(|n| n.to_str())
            .ok_or_else(denied)?;
        access::confined_name(name, volume)?;
        let file = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_PATH | libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK)
            .open(stored)?;
        let meta = file.metadata()?;
        require(stored_identity(&meta) == text(row, "identity")?)?;
        if meta.is_dir() {
            access::check_tree(
                &access::reopen(&file, libc::O_RDONLY | libc::O_DIRECTORY)?,
                volume,
                access::mount(&file)?,
                0,
            )?;
        } else {
            require(meta.is_file() && meta.nlink() == 1)?;
        }
        let original = path
            .file_name()
            .and_then(|n| n.to_str())
            .ok_or_else(denied)?;
        Ok(Some(
            json!({"id":key,"name":name,"originalName":original,"trashed":true,"trashedAt":timestamp(text(row,"date")?)?,"size":row["size"],"mime":if bool_field(row,"dir"){DIR.to_owned()}else{mime(original)},"writable":true,"delete":true,"rename":false,"move":false}),
        ))
    }
    pub(super) fn trash_query(&mut self, op: &str, key: &str, grants: &Grants) -> Result<Value> {
        if op == "trash" {
            let s = self.resolve(key, grants, true, false)?;
            let path = subpath(&s.node.root, &s.node.parts);
            require(
                !s.node.parts.is_empty() && !self.boundaries.iter().any(|p| p.starts_with(&path)),
            )?;
            if self.desktop_review(&path, &s.info) {
                return Ok(json!({"ok":false,"error":"desktop_review"}));
            }
            let (binding, volume) = self.trash_parent(&path, grants)?;
            require(binding == text(&s.grant, "binding")?)?;
            if s.info.is_dir() {
                access::check_tree(&s.file, volume, access::mount(&s.file)?, 0)?;
            }
            require(access::identity(&path.symlink_metadata()?) == access::identity(&s.info))?;
            // The current checked worker accepts the original full receipt;
            // avoid the legacy pathname-only race instead of reimplementing Trash.
            command::capture(
                command::core(&[
                    "device-trash-checked",
                    as_path(&path)?,
                    &stored_identity(&s.info),
                ])?,
                30,
                1024,
                None,
            )?;
            return Ok(json!({"ok":true}));
        }
        if key == "trash" && op == "stat" {
            return Ok(trash_root());
        }
        require(
            key == "trash" && op == "list"
                || key != "trash" && matches!(op, "restore" | "delete" | "stat"),
        )?;
        let raw = command::json(command::core(&["trash-list"])?, 15)?;
        let mut out = Vec::new();
        for row in raw.as_array().ok_or_else(denied)? {
            let Ok(Some(item)) = self.trash_entry(row, grants, key) else {
                continue;
            };
            if op == "list" {
                out.push(item);
                require(out.len() <= 1024)?;
                continue;
            }
            if op == "stat" {
                return Ok(item);
            }
            if op == "restore" {
                command::capture(
                    command::core(&[
                        "undo-trash",
                        text(row, "file")?,
                        text(row, "identity")?,
                        text(row, "info_identity")?,
                        text(row, "original")?,
                    ])?,
                    30,
                    1024,
                    None,
                )?;
            } else {
                let mut input = serde_json::to_vec(
                    &json!([{"stored":row["file"],"file":row["identity"],"info":row["info_identity"]}]),
                )?;
                input.push(b'\n');
                command::capture(
                    command::core(&["trash-delete-task"])?,
                    60,
                    512 * 1024,
                    Some(&input),
                )?;
            }
            return Ok(json!({"ok":true}));
        }
        require(op == "list")?;
        Ok(json!(out))
    }
}
