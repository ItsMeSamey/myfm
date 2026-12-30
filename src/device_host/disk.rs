//! Preserve exact disk identity, existing UDisks authorization, and only
//! unmount disks this service itself mounted with the current binding.
use super::{DeviceHost, Grants, Result, bool_field, command, denied, grants, hash, require, text};
use serde_json::{Value, json};
use std::{collections::BTreeMap, path::Path, process::Command};
pub(super) type Disks = BTreeMap<String, Value>;
pub(super) fn partitions() -> Result<Disks> {
    // Retain both independent bounded observations. The first is the same
    // validated tree topology used by the GUI, without launching ourselves
    // or reading filesystem space data that this host never consumes.
    let mut tree_cmd = Command::new("/usr/bin/lsblk");
    tree_cmd.args(crate::DEVICE_TREE_ARGS);
    let tree = command::json(tree_cmd, 5)?;
    let home = std::path::PathBuf::from(std::env::var_os("HOME").unwrap_or_default());
    let devices = crate::device_rows_without_usage(&tree, &home)?;
    let mut cmd = Command::new("/usr/bin/lsblk");
    cmd.args([
        "-blJ",
        "-o",
        "PATH,TYPE,UUID,PARTUUID,MAJ:MIN,SIZE,RO,MOUNTPOINTS",
    ]);
    let raw = command::json(cmd, 5)?;
    partitions_from_rows(&devices, &raw)
}
fn partitions_from_rows(devices:&[Value],raw:&Value)->Result<Disks>{
    let by_path:BTreeMap<&str,&Value>=devices.iter()
        .filter_map(|d| d.get("path").and_then(Value::as_str).map(|p|(p,d)))
        .collect();
    let rows = raw["blockdevices"].as_array().ok_or_else(denied)?;
    let mut out = Disks::new();
    for row in rows {
        let dev = text(row, "path")?;
        let Some(d) = by_path.get(dev) else { continue };
        let Some(uuid) = row["uuid"].as_str().filter(|x| !x.is_empty()) else {
            continue;
        };
        let Some(filesystem) = d["filesystem"].as_str().filter(|x| !x.is_empty()) else {
            continue;
        };
        if !matches!(text(row, "type")?, "part" | "disk" | "crypt" | "lvm")
            || !dev.strip_prefix("/dev/").is_some_and(|n| {
                !n.is_empty()
                    && n.bytes()
                        .all(|c| c.is_ascii_alphanumeric() || b"._+-".contains(&c))
            })
        {
            continue;
        }
        let path = d["mount"].as_str().unwrap_or("");
        let mounts = row["mountpoints"].as_array().ok_or_else(denied)?;
        if path.is_empty()
            && (bool_field(d, "protected")
                || mounts
                    .iter()
                    .any(|m| m.as_str().is_some_and(|s| !s.is_empty())))
            || !path.is_empty() && !mounts.iter().any(|m| m.as_str() == Some(path))
        {
            continue;
        }
        let key = hash(serde_json::to_vec(&json!([
            dev,
            row["maj:min"],
            uuid,
            row["partuuid"]
        ]))?);
        let ro = path == "/boot" || !(row["ro"] == false || row["ro"] == 0 || row["ro"] == "0");
        let protected = matches!(path, "/" | "/boot" | "/boot/efi" | "/home")
            || d["protected"].as_bool().unwrap_or(true);
        let size = row["size"]
            .as_u64()
            .or_else(|| row["size"].as_str().and_then(|s| s.parse().ok()))
            .ok_or_else(denied)?;
        out.insert(key,json!({"path":path,"dev":dev,"uuid":uuid,"label":grants::label(d["label"].as_str(),Path::new(dev).file_name().and_then(|n|n.to_str()).unwrap_or("")),"ro":ro,"protected":protected,"filesystem":filesystem,"size":size}));
    }
    Ok(out)
}
fn info(d: &Value, managed: bool) -> Result<Value> {
    Ok(
        json!({"device":Path::new(text(d,"dev")?).file_name().and_then(|s|s.to_str()).ok_or_else(denied)?,"filesystem":d["filesystem"],"bytes":d["size"],"mounted":!text(d,"path")?.is_empty(),"canUnmount":managed&&!bool_field(d,"protected")}),
    )
}
impl DeviceHost {
    pub(super) fn roots(&mut self, grants: &Grants, disks: &Disks) -> Result<Value> {
        self.offline.clear();
        self.mounted.clear();
        let mut out = Vec::new();
        let by_path: BTreeMap<&str, (&str, &Value)> = disks
            .iter()
            .filter_map(|(key, d)| {
                d["path"]
                    .as_str()
                    .filter(|p| !p.is_empty())
                    .map(|p| (p, (key.as_str(), d)))
            })
            .collect();
        for (root, grant) in grants {
            let Ok(mut row) = self.volume_entry(root, grant, None) else {
                continue;
            };
            if let Some((key, disk)) = by_path.get(root.as_str()) {
                if disk["uuid"] != grant["volume"][0] {
                    continue;
                }
                row["name"] = disk["label"].clone();
                if let Some(v) = self.inventory.get_mut(root) {
                    v["name"] = disk["label"].clone();
                    v["ro"] = json!(bool_field(grant, "ro") || bool_field(disk, "ro"));
                }
                row["partition"] = info(
                    disk,
                    self.managed.get(*key).map(String::as_str) == Some(text(grant, "binding")?),
                )?;
                row["writable"] = json!(bool_field(&row, "writable") && !bool_field(disk, "ro"));
                self.mounted
                    .insert(text(&row, "id")?.to_owned(), (*key).to_owned());
            }
            out.push(row);
        }
        for (key, disk) in disks {
            if !text(disk, "path")?.is_empty() || bool_field(disk, "protected") {
                continue;
            }
            let handle = format!("disk_{key}");
            let row = json!({"name":disk["label"],"id":handle,"mime":super::DIR,"size":0,"writable":false,"rename":false,"delete":false,"move":false,"partition":info(disk,false)?});
            self.offline.insert(handle, row.clone());
            out.push(row);
        }
        if !grants.is_empty() {
            out.push(super::trash::trash_root());
        }
        Ok(json!(out))
    }
    pub(super) fn disk_action(&mut self, op: &str, handle: &str, grants: &Grants) -> Result<Value> {
        require(self.automatic && self.hardware)?;
        let key = if op == "mount" {
            require(self.offline.contains_key(handle))?;
            handle.strip_prefix("disk_").ok_or_else(denied)?.to_owned()
        } else {
            self.mounted.get(handle).ok_or_else(denied)?.clone()
        };
        let disk = partitions()?.remove(&key).ok_or_else(denied)?;
        require(
            !bool_field(&disk, "protected")
                && (!text(&disk, "path")?.is_empty()) == (op == "unmount"),
        )?;
        if op == "unmount" {
            let s = self.resolve(handle, grants, false, false)?;
            require(
                s.node.parts.is_empty()
                    && s.node.root == text(&disk, "path")?
                    && self.managed.get(&key).map(String::as_str)
                        == Some(text(&s.grant, "binding")?),
            )?;
        }
        if command::capture(command::core(&[op, text(&disk, "dev")?])?, 11, 1024, None).is_err() {
            return Ok(json!({"ok":false,"error":"Check disk authorization on the PC"}));
        }
        let current = partitions()?;
        let updated = current.get(&key).ok_or_else(denied)?;
        require((!text(updated, "path")?.is_empty()) == (op == "mount"))?;
        self.inventory = grants::volumes(&self.home)?;
        let grants = self.active()?;
        if op == "mount" {
            let mount = grants.get(text(updated, "path")?).ok_or_else(denied)?;
            self.managed
                .insert(key.clone(), text(mount, "binding")?.to_owned());
        } else {
            self.managed.remove(&key);
        }
        let rows = self.roots(&grants, &current)?;
        let device = Path::new(text(&disk, "dev")?)
            .file_name()
            .and_then(|s| s.to_str())
            .ok_or_else(denied)?;
        let it = rows
            .as_array()
            .ok_or_else(denied)?
            .iter()
            .find(|r| r["partition"]["device"].as_str() == Some(device))
            .ok_or_else(denied)?;
        Ok(json!({"ok":true,"id":it["id"]}))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tree_row(path:&str,label:&str,mount:&str)->Value{
        json!({"path":path,"type":"part","fstype":"ext4","label":label,"size":"1G",
            "mountpoints":if mount.is_empty(){json!([])}else{json!([mount])},"rm":false,"tran":null,"rota":false})
    }
    fn flat_row(path:&str,uuid:&str,mount:&str,ro:bool)->Value{
        json!({"path":path,"type":"part","uuid":uuid,"partuuid":uuid,
            "maj:min":"8:0","size":1073741824u64,"ro":ro,
            "mountpoints":if mount.is_empty(){json!([])}else{json!([mount])}})
    }
    #[test]
    fn host_without_usage_matches_normal_topology_and_exact_independent_disk_observation(){
        // Only synthetic in-memory metadata; no actual disks or paths opened.
        let shared=tree_row("/dev/dm-1","Shared","/mnt/shared");
        let root=tree_row("/dev/root","Root","/");
        let home=tree_row("/dev/home","Home","/mnt/home");
        let offline=tree_row("/dev/offline","Offline","");
        let moved=tree_row("/dev/moved","Moved","/mnt/old");
        let changed=tree_row("/dev/appeared","Appeared","");
        let tree=json!({"blockdevices":[
            {"path":"/dev/a","type":"disk","mountpoints":[],"children":[root,shared.clone(),home]},
            {"path":"/dev/b","type":"disk","mountpoints":[],"children":[shared,offline,moved,changed]}
        ]});
        let mut measured=Vec::new();
        let home_path=Path::new("/mnt/home/owned");
        let gui=crate::device_rows(&tree,home_path,|m|{
            measured.push(m.to_string());(100,20,80)
        }).unwrap();
        assert_eq!(measured,["/","/mnt/shared","/mnt/home","/mnt/shared","/mnt/old"]);
        let host=crate::device_rows_without_usage(&tree,home_path).unwrap();
        assert_eq!(gui.len(),6);
        let mut baseline=gui.clone();
        for row in &mut baseline {
            for k in ["total","used","available"]{row[k]=json!(0);}
        }
        assert_eq!(host,baseline);
        let flat=json!({"blockdevices":[
            flat_row("/dev/root","root","/",false),
            flat_row("/dev/home","home","/mnt/home",false),
            flat_row("/dev/dm-1","shared","/mnt/shared",true),
            flat_row("/dev/offline","offline","",false),
            flat_row("/dev/moved","moved","/mnt/new",false),
            flat_row("/dev/appeared","appeared","/mnt/new",false),
            flat_row("/dev/other","other","",false)
        ]});
        let old=partitions_from_rows(&gui,&flat).unwrap();
        let new=partitions_from_rows(&host,&flat).unwrap();
        assert_eq!(old,new);
        assert_eq!(new.len(),4);
        let by_path:BTreeMap<_,_>=new.values().map(|v|(v["dev"].as_str().unwrap(),v)).collect();
        assert_eq!(by_path["/dev/dm-1"]["label"],"Shared");
        assert_eq!(by_path["/dev/dm-1"]["ro"],true);
        assert_eq!(by_path["/dev/root"]["protected"],true);
        assert_eq!(by_path["/dev/home"]["protected"],true);
        assert_eq!(by_path["/dev/offline"]["path"],"");
        assert_eq!(by_path["/dev/offline"]["protected"],false);
        assert!(!by_path.contains_key("/dev/moved")&&!by_path.contains_key("/dev/appeared")&&!by_path.contains_key("/dev/other"));
        // The old normalized tree gate must still refuse contradictory
        // duplicate identity before examining any later flat observation.
        let mut conflict=tree.clone();
        conflict["blockdevices"][1]["children"][0]["label"]=json!("Contradictory");
        assert!(crate::device_rows_without_usage(&conflict,home_path).is_err());
    }
}
