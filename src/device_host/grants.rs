//! Same account-specific JSON grant store, atomic fsync/rename under the
//! existing directory lock. Mount inventory refreshes only on kernel change.
use super::{
    DeviceHost, Grants, Result, as_path, bool_field, command, denied, fs as access, require, text,
};
use serde_json::{Value, json};
use std::{
    fs::{self, File, OpenOptions},
    io::{Read, Write},
    os::{
        fd::AsRawFd,
        unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt},
    },
    path::{Path, PathBuf},
    process::Command,
};
const MAX: usize = 1048576;
fn root_label(value: Option<&str>, fallback: &str) -> String {
    value
        .filter(|s| {
            !s.trim().is_empty()
                && s.chars().all(|c| !c.is_control())
                && access::confined_name(s, false).is_ok()
        })
        .unwrap_or(fallback)
        .to_owned()
}
pub(super) fn label(value: Option<&str>, fallback: &str) -> String {
    root_label(value, fallback)
}
pub(super) fn volumes(home: &Path) -> Result<Grants> {
    let mut cmd = Command::new("/usr/bin/findmnt");
    cmd.args([
        "--json",
        "--list",
        "--real",
        "--output",
        "TARGET,UUID,ID,LABEL,OPTIONS",
    ]);
    let data = command::json(cmd, 5)?;
    let rows = data["filesystems"].as_array().ok_or_else(denied)?;
    let mut out = Grants::new();
    for row in rows {
        let base = Path::new(text(row, "target")?);
        let Some(uuid) = row["uuid"].as_str().filter(|s| !s.is_empty()) else {
            continue;
        };
        let id = row["id"]
            .as_str()
            .map(str::to_owned)
            .or_else(|| row["id"].as_u64().map(|n| n.to_string()))
            .ok_or_else(denied)?;
        let ro = row["options"]
            .as_str()
            .unwrap_or("")
            .split(',')
            .any(|x| x == "ro");
        if base == Path::new("/") {
            if let Ok(o) = access::opened(home, "/", &[], false, true) {
                if o.binding.rsplit(':').next() == Some(&id) {
                    out.insert("/".to_owned(),json!({"path":"/","name":root_label(row["label"].as_str(),"Root"),"ro":ro,"volume":[uuid,o.info.ino()],"binding":o.binding}));
                }
            }
        }
        let media = PathBuf::from("/run/media").join(home.file_name().ok_or_else(denied)?);
        let path = if home.starts_with(base) {
            home
        } else if base == Path::new("/boot")
            || base.starts_with(home)
            || base.starts_with(&media)
            || base.starts_with("/mnt")
        {
            base
        } else {
            continue;
        };
        let key = as_path(path)?;
        if let Ok(o) = access::opened(home, key, &[], false, true) {
            if o.binding.rsplit(':').next() == Some(&id) {
                let name = if path == home {
                    "Home".to_owned()
                } else {
                    root_label(
                        row["label"].as_str(),
                        path.file_name().and_then(|n| n.to_str()).unwrap_or(""),
                    )
                };
                out.insert(key.to_owned(),json!({"path":key,"name":name,"ro":path==Path::new("/boot")||ro,"volume":[uuid,o.info.ino()],"binding":o.binding}));
            }
        }
    }
    if !out.contains_key("/boot") {
        if let Some(root) = out.get("/") {
            if let Ok(o) = access::opened(home, "/boot", &[], false, true) {
                if o.binding.rsplit(':').next() == text(root, "binding")?.rsplit(':').next() {
                    let row = json!({"path":"/boot","name":"Boot","ro":true,"volume":[root["volume"][0],o.info.ino()],"binding":o.binding});
                    out.insert("/boot".to_owned(), row);
                }
            }
        }
    }
    Ok(out)
}
impl DeviceHost {
    pub(super) fn grants(&self) -> Result<Grants> {
        let mut file = match OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK)
            .open(&self.config)
        {
            Ok(f) => f,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Grants::new()),
            Err(e) => return Err(e.into()),
        };
        let st = file.metadata()?;
        require(
            st.is_file()
                && st.uid() == unsafe { libc::getuid() }
                && st.nlink() == 1
                && st.mode() & 0o077 == 0
                && st.size() <= MAX as u64,
        )?;
        let mut raw = Vec::new();
        Read::by_ref(&mut file)
            .take(MAX as u64 + 1)
            .read_to_end(&mut raw)?;
        require(raw.len() <= MAX)?;
        let rows: Vec<Value> = serde_json::from_slice(&raw)?;
        require(rows.len() <= 1024)?;
        let mut grants = Grants::new();
        for row in rows {
            let key = text(&row, "path")?.to_owned();
            grants.insert(key, row);
        }
        Ok(grants)
    }
    pub(super) fn active(&mut self) -> Result<Grants> {
        let mut grants = self.grants()?;
        self.boundaries = grants.keys().map(PathBuf::from).collect();
        let selected: Vec<String> = grants
            .iter()
            .filter(|(_, g)| g.get("volume").is_some())
            .map(|(p, _)| p.clone())
            .collect();
        if !selected.is_empty() || self.automatic {
            if self.watch.is_none() {
                self.watch = Some(File::open("/proc/self/mounts")?);
                self.inventory = volumes(&self.home)?;
            }
            let mut p = libc::pollfd {
                fd: self.watch.as_ref().unwrap().as_raw_fd(),
                events: libc::POLLPRI,
                revents: 0,
            };
            if unsafe { libc::poll(&mut p, 1, 0) } > 0
                && p.revents & (libc::POLLPRI | libc::POLLERR) != 0
            {
                self.inventory = volumes(&self.home)?;
            }
            self.boundaries
                .extend(self.inventory.keys().map(PathBuf::from));
            if self.automatic {
                for (path, volume) in &self.inventory {
                    grants.entry(path.clone()).or_insert_with(|| {
                        let mut g = volume.clone();
                        g["writable"] = json!(true);
                        g
                    });
                }
            }
            for path in selected {
                if let Some(current) = self
                    .inventory
                    .get(&path)
                    .filter(|g| g["volume"] == grants[&path]["volume"])
                {
                    let grant = grants.get_mut(&path).unwrap();
                    for (key, value) in current.as_object().ok_or_else(denied)? {
                        grant[key] = value.clone();
                    }
                } else {
                    grants.remove(&path);
                }
            }
        }
        grants.retain(|path, grant| {
            if path == "/boot" || bool_field(grant, "ro") {
                grant["writable"] = json!(false);
            }
            !bool_field(grant, "off")
        });
        Ok(grants)
    }
    pub(super) fn update(&mut self, action: &str, path: &str, volume: Option<Value>) -> Result<()> {
        require(
            matches!(action, "grant-read" | "grant-write" | "revoke")
                && Path::new(path).is_absolute(),
        )?;
        let folder = self.config.parent().ok_or_else(denied)?;
        fs::DirBuilder::new()
            .recursive(true)
            .mode(0o700)
            .create(folder)?;
        let st = folder.metadata()?;
        require(
            folder.canonicalize()? == folder
                && st.uid() == unsafe { libc::getuid() }
                && st.mode() & 0o077 == 0,
        )?;
        let lock = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(folder)?;
        if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX) } < 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        let mut grants = self.grants()?;
        if action == "revoke" {
            if self.automatic {
                grants.insert(path.to_owned(), json!({"path":path,"off":true}));
            } else {
                grants.remove(path);
            }
        } else {
            require(
                !(action == "grant-write" && volume.as_ref().is_some_and(|g| bool_field(g, "ro"))),
            )?;
            let mut grant = if let Some(v) = volume {
                v
            } else {
                let o = access::opened(&self.home, path, &[], false, false)?;
                json!({"path":path,"binding":o.binding,"writable":false})
            };
            grant["writable"] = json!(action == "grant-write");
            grants.insert(path.to_owned(), grant);
        }
        let raw = serde_json::to_vec(&grants.values().collect::<Vec<_>>())?;
        require(grants.len() <= 1024 && raw.len() <= MAX)?;
        // tempfile owns cleanup on all errors; rename is still within the
        // exact previously approved directory and under the existing lock.
        let mut tmp = tempfile::NamedTempFile::new_in(folder)?;
        tmp.write_all(&raw)?;
        tmp.as_file().sync_all()?;
        tmp.persist(&self.config)?;
        lock.sync_all()?;
        Ok(())
    }
}
