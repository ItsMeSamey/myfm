//! Native linked-device service. The Qt interface is not loaded here.
mod command;
mod disk;
mod fs;
mod grants;
mod mysync;
mod thumbnail;
mod trash;
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::{
    collections::{BTreeMap, HashMap, HashSet},
    fs::{File, Metadata},
    io,
    os::unix::fs::{FileExt, MetadataExt},
    path::{Path, PathBuf},
    process::Command,
    time::Instant,
};
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;
const DIR: &str = "vnd.android.document/directory";
const LIMIT: u64 = 262144;
const DIGEST_MAX: u64 = 256 * 1024 * 1024;
fn denied() -> Box<dyn std::error::Error> {
    io::Error::new(
        io::ErrorKind::PermissionDenied,
        "linked device operation denied",
    )
    .into()
}
fn require(ok: bool) -> Result<()> {
    if ok { Ok(()) } else { Err(denied()) }
}
fn string(v: &Value) -> Result<&str> {
    v.as_str().ok_or_else(denied)
}
fn number(v: &Value) -> Result<u64> {
    v.as_u64()
        .filter(|n| *n < i64::MAX as u64 + 1)
        .ok_or_else(denied)
}
fn hex(data: &[u8]) -> String {
    use std::fmt::Write;
    let mut out = String::with_capacity(data.len() * 2);
    for b in data {
        let _ = write!(out, "{b:02x}");
    }
    out
}
fn hash(data: impl AsRef<[u8]>) -> String {
    hex(&Sha256::digest(data))
}
fn hex64(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|c| matches!(c,b'0'..=b'9'|b'a'..=b'f'))
}
fn field<'a>(v: &'a Value, k: &str) -> Result<&'a Value> {
    v.get(k).ok_or_else(denied)
}
fn text<'a>(v: &'a Value, k: &str) -> Result<&'a str> {
    string(field(v, k)?)
}
fn exact(v: &Value, keys: &[&str]) -> bool {
    v.as_object()
        .is_some_and(|m| m.len() == keys.len() && keys.iter().all(|k| m.contains_key(*k)))
}
fn bool_field(v: &Value, k: &str) -> bool {
    v.get(k).and_then(Value::as_bool) == Some(true)
}
fn subpath(root: &str, parts: &[String]) -> PathBuf {
    let mut p = PathBuf::from(root);
    p.extend(parts);
    p
}
fn as_path(path: &Path) -> Result<&str> {
    path.to_str().ok_or_else(denied)
}
fn mime(name: &str) -> String {
    mime_guess::from_path(name)
        .first_raw()
        .unwrap_or("application/octet-stream")
        .to_owned()
}
#[derive(Clone, Debug)]
struct Node {
    root: String,
    parts: Vec<String>,
    identity: (u64, u64),
    binding: String,
    alias: Option<String>,
}
type Grants = BTreeMap<String, Value>;
struct Resolved {
    file: File,
    info: Metadata,
    node: Node,
    grant: Value,
}
struct DeviceHost {
    home: PathBuf,
    config: PathBuf,
    automatic: bool,
    hardware: bool,
    nodes: HashMap<String, Node>,
    boundaries: HashSet<PathBuf>,
    inventory: Grants,
    watch: Option<File>,
    managed: HashMap<String, String>,
    offline: HashMap<String, Value>,
    mounted: HashMap<String, String>,
    notice_at: Option<Instant>,
    #[cfg(test)]
    list_before_child: Option<Box<dyn FnOnce()>>,
    #[cfg(test)]
    thumbnail_probe: Option<std::sync::Arc<dyn Fn(&str) -> bool + Send + Sync>>,
}
impl DeviceHost {
    fn new(home: PathBuf, account: &str, automatic: bool, hardware: bool) -> Result<Self> {
        require(hex64(account))?;
        let config = home
            .join(".config/myfm/devices")
            .join(format!("{account}.json"));
        Ok(Self {
            home,
            config,
            automatic,
            hardware,
            nodes: HashMap::new(),
            boundaries: HashSet::new(),
            inventory: BTreeMap::new(),
            watch: None,
            managed: HashMap::new(),
            offline: HashMap::new(),
            mounted: HashMap::new(),
            notice_at: None,
            #[cfg(test)]
            list_before_child: None,
            #[cfg(test)]
            thumbnail_probe: None,
        })
    }
    fn decoder_availability(&self) -> thumbnail::Availability {
        #[cfg(not(test))]
        let availability = thumbnail::Availability::default();
        #[cfg(test)]
        let availability = {
            let mut value = thumbnail::Availability::default();
            value.probe = self.thumbnail_probe.clone();
            value
        };
        availability
    }
    fn entry(
        &mut self,
        root: &str,
        parts: &[String],
        info: &Metadata,
        grant: &Value,
        alias: Option<&str>,
    ) -> Result<Value> {
        let mut availability = self.decoder_availability();
        self.entry_with_availability(root, parts, info, grant, alias, &mut availability)
    }
    fn entry_with_availability(
        &mut self,
        root: &str,
        parts: &[String],
        info: &Metadata,
        grant: &Value,
        alias: Option<&str>,
        availability: &mut thumbnail::Availability,
    ) -> Result<Value> {
        require(info.is_dir() || info.is_file() && info.nlink() == 1)?;
        let name = parts
            .last()
            .map(String::as_str)
            .or(alias)
            .or(grant.get("name").and_then(Value::as_str))
            .or_else(|| Path::new(root).file_name().and_then(|n| n.to_str()))
            .unwrap_or("");
        let binding = text(grant, "binding")?;
        let id = fs::identity(info);
        let key = hash(serde_json::to_vec(&json!([
            root, parts, id, binding, alias
        ]))?);
        require(self.nodes.len() < 65536 || self.nodes.contains_key(&key))?;
        self.nodes.insert(
            key.clone(),
            Node {
                root: root.to_owned(),
                parts: parts.to_vec(),
                identity: id,
                binding: binding.to_owned(),
                alias: alias.map(str::to_owned),
            },
        );
        let writable = bool_field(grant, "writable");
        let mutable = writable && !parts.is_empty();
        let mut out = json!({"name":name,"id":key,"mime":if info.is_dir(){DIR.to_owned()}else{mime(name)},"size":info.size(),"writable":writable,"rename":mutable,"delete":mutable,"move":mutable,"trash":mutable});
        if !info.is_dir() && availability.supported(name) {
            out["thumbnailVersion"] = json!(thumbnail::version(info));
        }
        Ok(out)
    }
    fn volume_entry(&mut self, root: &str, g: &Value, alias: Option<&str>) -> Result<Value> {
        let opened = fs::opened(&self.home, root, &[], false, g.get("volume").is_some())?;
        require(text(g, "binding")? == opened.binding)?;
        self.entry(root, &[], &opened.info, g, alias)
    }
    fn resolve(&self, key: &str, grants: &Grants, mutate: bool, write: bool) -> Result<Resolved> {
        let node = self.nodes.get(key).ok_or_else(denied)?.clone();
        let grant = grants.get(&node.root).ok_or_else(denied)?;
        for depth in 1..=node.parts.len() {
            require(
                !self
                    .boundaries
                    .contains(&subpath(&node.root, &node.parts[..depth])),
            )?;
        }
        require(
            text(grant, "binding")? == node.binding && (!mutate || bool_field(grant, "writable")),
        )?;
        let opened = fs::opened(
            &self.home,
            &node.root,
            &node.parts,
            write,
            grant.get("volume").is_some(),
        )?;
        require(opened.binding == node.binding && fs::identity(&opened.info) == node.identity)?;
        Ok(Resolved {
            file: opened.file,
            info: opened.info,
            node,
            grant: grant.clone(),
        })
    }
    fn query(&mut self, q: &Value, raw_input: &[u8]) -> Result<(Value, Vec<u8>)> {
        let mut raw_output = Vec::new();
        let result = self.query_inner(q, raw_input, &mut raw_output)?;
        Ok((result, raw_output))
    }
    fn query_inner(
        &mut self,
        q: &Value,
        raw_input: &[u8],
        raw_output: &mut Vec<u8>,
    ) -> Result<Value> {
        let grants = self.active()?;
        let op = text(q, "op")?;
        require((op == "write") == (!raw_input.is_empty()))?;
        // The typed local API accepts raw write bytes only, never the old
        // process/peer hex field, and no data on unrelated operations.
        require(q.get("hex").is_none())?;
        if op == "roots" {
            let disks = if self.hardware {
                disk::partitions()?
            } else {
                BTreeMap::new()
            };
            return self.roots(&grants, &disks);
        }
        let key = text(q, "id")?;
        if matches!(op, "mount" | "unmount") {
            return Ok(self.disk_action(op, key, &grants).unwrap_or_else(
                |_| json!({"ok":false,"error":"Disk unavailable. Refresh devices."}),
            ));
        }
        if op == "trash" || key.starts_with("trash") {
            return Ok(self.trash_query(op,key,&grants).unwrap_or_else(|_|json!({"ok":false,"error":"Trash operation denied or item changed. Refresh and retry."})));
        }
        if op == "stat" {
            if let Some(row) = self.offline.get(key) {
                return Ok(row.clone());
            }
        }
        let modify = matches!(op, "create" | "rename" | "delete" | "write" | "truncate");
        let s = self.resolve(key, &grants, modify, matches!(op, "write" | "truncate"))?;
        let directory = s.info.is_dir();
        let root = &s.node.root;
        let parts = &s.node.parts;
        let volume = s.grant.get("volume").is_some();
        let grant = &s.grant;
        match op {
            "stat" => {
                let mut row = self.entry(root, parts, &s.info, grant, s.node.alias.as_deref())?;
                if !directory && s.info.size() <= DIGEST_MAX {
                    // Both capabilities attest exactly this same metadata.
                    let version = row
                        .get("thumbnailVersion")
                        .cloned()
                        .unwrap_or_else(|| json!(thumbnail::version(&s.info)));
                    row["digestVersion"] = version;
                }
                Ok(row)
            }
            "list" if directory => {
                let mut out = Vec::new();
                let mut availability = self.decoder_availability();
                for entry in fs::names(&s.file)? {
                    let row = (|| -> Result<Value> {
                        let name = entry?;
                        fs::confined_name(&name, volume)?;
                        #[cfg(test)]
                        if let Some(before_child) = self.list_before_child.take() {
                            before_child();
                        }
                        let mut child = parts.clone();
                        child.push(name.clone());
                        let target = subpath(root, &child);
                        if self.boundaries.contains(&target) {
                            // A separately granted mounted root retains its
                            // own exact binding, but the enumerated parent
                            // must still be the original admitted directory.
                            self.resolve(key, &grants, false, false)
                                .map_err(|_| fs::ListingParentChanged)?;
                            let target = as_path(&target)?;
                            return self.volume_entry(
                                target,
                                grants.get(target).ok_or_else(denied)?,
                                Some(&name),
                            );
                        }
                        let opened = fs::opened_listing_child(
                            &self.home, root, &child, volume, s.node.identity,
                        )?;
                        require(text(grant, "binding")? == opened.binding)?;
                        self.entry_with_availability(root, &child, &opened.info, grant, None, &mut availability)
                    })();
                    match row {
                        Ok(row) => {
                            out.push(row);
                            require(out.len() <= 1024)?;
                        }
                        Err(error) if error.is::<fs::ListingParentChanged>() => return Err(error),
                        Err(_) => {} // retain existing per-entry inaccessible filtering
                    }
                }
                // Also retire an empty/partially inaccessible listing if
                // the admitted directory is no longer at its original path.
                self.resolve(key, &grants, false, false)
                    .map_err(|_| fs::ListingParentChanged)?;
                Ok(json!(out))
            }
            "digest" if !directory => {
                require(exact(q, &["op", "id", "size", "version"]))?;
                let size = number(field(q, "size")?)?;
                let version = text(q, "version")?;
                require(
                    size <= DIGEST_MAX
                        && size == s.info.size()
                        && version == thumbnail::version(&s.info),
                )?;
                let digest = thumbnail::digest(&s.file, size)?;
                require(version == thumbnail::version(&s.file.metadata()?))?;
                let current = self.active()?;
                require(
                    version == thumbnail::version(&self.resolve(key, &current, false, false)?.info),
                )?;
                Ok(json!({"id":key,"size":size,"version":version,"sha256":digest}))
            }
            "thumbnail" if !directory => {
                require(
                    exact(q, &["op", "id", "edge", "version"]) && number(field(q, "edge")?)? == 128,
                )?;
                let version = text(q, "version")?;
                require(hex64(version))?;
                let png = thumbnail::thumbnail(
                    &s.file,
                    &s.info,
                    parts.last().ok_or_else(denied)?,
                    version,
                )?;
                let current = self.active()?;
                require(
                    version == thumbnail::version(&self.resolve(key, &current, false, false)?.info),
                )?;
                let len = png.len();
                *raw_output = png;
                Ok(json!({"version":version,"length":len}))
            }
            "read" if !directory => {
                let len = number(field(q, "length")?)?;
                require(len > 0 && len <= LIMIT)?;
                let mut bytes = vec![0; len as usize];
                let n = s.file.read_at(&mut bytes, number(field(q, "offset")?)?)?;
                bytes.truncate(n);
                *raw_output = bytes;
                Ok(json!({"length":n}))
            }
            "write" if !directory => {
                require(raw_input.len() <= LIMIT as usize)?;
                let n = s.file.write_at(raw_input, number(field(q, "offset")?)?)?;
                s.file.sync_all()?;
                Ok(json!({"written":n}))
            }
            "truncate" if !directory => {
                s.file.set_len(number(field(q, "size")?)?)?;
                s.file.sync_all()?;
                Ok(json!({"ok":true}))
            }
            "create" if directory => {
                let name = fs::confined_name(text(q, "name")?, volume)?;
                let mut child = parts.clone();
                child.push(name.to_owned());
                require(!self.boundaries.contains(&subpath(root, &child)))?;
                let info = fs::create(&s.file, name, text(q, "mime")? == DIR)?;
                self.entry(root, &child, &info, grant, None)
            }
            "rename" | "delete" if !parts.is_empty() => {
                let prefix = &parts[..parts.len() - 1];
                let parent = fs::opened(&self.home, root, prefix, false, volume)?;
                let old = parts.last().unwrap();
                require(
                    parent.binding == s.node.binding
                        && fs::identity(&fs::child_meta(&parent.file, old)?)
                            == fs::identity(&s.info),
                )?;
                if op == "delete" {
                    if self.desktop_review(&subpath(root, parts), &s.info) {
                        return Ok(json!({"ok":false,"error":"desktop_review"}));
                    }
                    fs::unlink(&parent.file, old, directory)?;
                    return Ok(json!({"ok":true}));
                }
                let name = fs::confined_name(text(q, "name")?, volume)?;
                let target = if let Some(id) = q.get("parent") {
                    let target = self.resolve(string(id)?, &grants, true, false)?;
                    require(target.node.root == *root && target.info.is_dir())?;
                    Some(target)
                } else {
                    None
                };
                let (dir, mut child) = target
                    .as_ref()
                    .map(|t| (&t.file, t.node.parts.clone()))
                    .unwrap_or_else(|| (&parent.file, prefix.to_vec()));
                child.push(name.to_owned());
                require(!self.boundaries.contains(&subpath(root, &child)))?;
                fs::rename(&parent.file, old, dir, name)?;
                self.entry(root, &child, &s.info, grant, None)
            }
            _ => Err(denied()),
        }
    }
}
/// The old installed helpers are not aliases. This dispatcher is the only
/// entry after the coherent package transition; existing service unit ID and
/// account-scoped configuration stay unchanged.
pub(crate) fn run(args: &[String]) -> Result<()> {
    unsafe { libc::umask(0o077) };
    if args == ["--help"] || args == ["-h"] {
        println!(
            "myfm devices start | volumes | access (off|read|write) PATH | serve | list | grant-read PATH | grant-write PATH | revoke PATH"
        );
        return Ok(());
    }
    let action = args.first().map(String::as_str).ok_or_else(denied)?;
    let count = match action {
        "start" | "volumes" | "serve" | "list" => 1,
        "access" => 3,
        "grant-read" | "grant-write" | "revoke" => 2,
        _ => return Err(denied()),
    };
    require(args.len() == count)?;
    let home = std::env::home_dir().ok_or_else(denied)?;
    require(home.is_absolute())?;
    // Native shared library only. Not needed by any local file operation.
    let api = mysync::Api::load()?;
    let client = api.client()?;
    let account = client.account()?;
    let mut host = DeviceHost::new(home, account, true, true)?;
    fn service(action: &[&str]) -> Result<()> {
        let mut cmd = Command::new("/usr/bin/systemctl");
        cmd.arg("--user").args(action);
        command::capture(cmd, 10, 1024, None)?;
        Ok(())
    }
    match action {
        "start" => {
            if service(&["is-active", "--quiet", "myfm-devices.service"]).is_err() {
                service(&["enable", "--now", "myfm-devices.service"])?;
            }
        }
        "volumes" => {
            let active = host.active()?;
            let rows: Vec<Value> = grants::volumes(&host.home)?
                .into_iter()
                .map(|(path, v)| {
                    let mode = match active.get(&path) {
                        None => "off",
                        Some(g) if bool_field(g, "writable") => "write",
                        Some(_) => "read",
                    };
                    json!({"path":path,"name":v["name"],"mode":mode})
                })
                .collect();
            println!("{}", serde_json::to_string(&rows)?);
        }
        "access" => {
            let mode = args[1].as_str();
            let path = args[2].as_str();
            require(matches!(mode, "off" | "read" | "write"))?;
            if mode == "off" {
                host.update("revoke", path, None)?;
            } else {
                let volume = grants::volumes(&host.home)?
                    .remove(path)
                    .ok_or_else(denied)?;
                host.update(&format!("grant-{mode}"), path, Some(volume))?;
                service(&["enable", "--now", "myfm-devices.service"])?;
            }
            println!("ok");
        }
        "list" => {
            let rows: Vec<Value> = host
                .active()?
                .into_iter()
                .map(|(path, g)| json!({"path":path,"writable":bool_field(&g,"writable")}))
                .collect();
            println!("{}", serde_json::to_string(&rows)?);
        }
        "grant-read" | "grant-write" | "revoke" => host.update(action, &args[1], None)?,
        "serve" => {
            let retained = client.host()?;
            loop {
                let frame = retained.next()?;
                let invalid_request = |reason: &str| -> Box<dyn std::error::Error> {
                    io::Error::new(io::ErrorKind::InvalidData, format!("Receive original linked-device request: {reason}")).into()
                };
                let header = frame.metadata().map_err(|error| invalid_request(&error.to_string()))?;
                if header["kind"] != "request" {
                    return Err(invalid_request("incorrect request frame kind"));
                }
                let id = header["request_id"].as_u64().filter(|id| *id != 0 && *id < i64::MAX as u64 + 1)
                    .ok_or_else(|| invalid_request("missing or invalid request sequence"))?;
                let operation = field(&header, "operation").map_err(|_| invalid_request("missing request operation"))?;
                let (metadata, raw) = match host.query(operation, frame.raw().map_err(|error| invalid_request(&error.to_string()))?) {
                    Ok(result) => result,
                    Err(error) => {
                        let reason = error.to_string();
                        let reason = if !reason.is_empty()
                            && reason.len() <= 512
                            && !reason.chars().any(char::is_control)
                        {
                            reason
                        } else {
                            "Original linked device operation denied".into()
                        };
                        (json!({"error":reason}), Vec::new())
                    }
                };
                // One original reply. A confirmed Unknown settlement may
                // mean the local file already changed. Continue only with
                // a subsequent independent original request, never replay.
                let body = serde_json::to_vec(&metadata)?;
                let _ = retained.reply(id, &body, &raw)?;
            }
        }
        _ => return Err(denied()),
    }
    Ok(())
}
pub(crate) fn digest_worker(size: u64) -> Result<()> {
    thumbnail::digest_worker(size)
}

#[cfg(test)]
mod tests;
