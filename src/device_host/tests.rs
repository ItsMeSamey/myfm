use super::*;
use std::{
    fs as disk,
    os::unix::fs::{PermissionsExt, symlink},
};
struct Fixture {
    _temp: tempfile::TempDir,
    host: DeviceHost,
    root: PathBuf,
}
impl Fixture {
    fn new() -> Self {
        // A real device grant refuses hidden absolute path components.
        // A checkout/build root may intentionally live under .tmp, so the
        // synthetic shared root must not inherit the caller's build path.
        let parent = Path::new("/tmp");
        let parent_meta = disk::symlink_metadata(parent).unwrap();
        assert!(parent_meta.is_dir() && parent_meta.permissions().mode() & 0o1000 != 0);
        let temp = tempfile::Builder::new()
            .prefix("myfm-device-native-")
            .permissions(disk::Permissions::from_mode(0o700))
            .tempdir_in(parent)
            .unwrap();
        let meta = disk::symlink_metadata(temp.path()).unwrap();
        assert!(meta.is_dir() && meta.uid() == unsafe { libc::getuid() }
            && meta.permissions().mode() & 0o077 == 0);
        let home = temp.path().join("home");
        let root = home.join("Shared");
        disk::create_dir_all(&root).unwrap();
        let mut host = DeviceHost::new(home, &"a".repeat(64), false, false).unwrap();
        host.update("grant-write", root.to_str().unwrap(), None)
            .unwrap();
        Self {
            _temp: temp,
            host,
            root,
        }
    }
    fn query(&mut self, op: &str, id: &str, fields: Value) -> Result<Value> {
        let mut q = json!({"op":op,"id":id});
        for (k, v) in fields.as_object().unwrap() {
            q[k] = v.clone();
        }
        // Existing fixture calls supply old hex shorthand for assertions.
        // Only test code converts it; production host takes raw bytes.
        let input = if op == "write" {
            let encoded = text(&q, "hex")?.as_bytes();
            require(
                !encoded.is_empty()
                    && encoded.len() % 2 == 0
                    && encoded.iter().all(u8::is_ascii_hexdigit),
            )?;
            let decoded = encoded
                .chunks_exact(2)
                .map(|p| {
                    u8::from_str_radix(std::str::from_utf8(p).expect("ASCII"), 16).expect("hex")
                })
                .collect::<Vec<_>>();
            q.as_object_mut().unwrap().remove("hex");
            decoded
        } else {
            Vec::new()
        };
        let (mut result, raw) = self.host.query(&q, &input)?;
        if op == "read" {
            result = json!({"hex":hex(&raw)});
        }
        Ok(result)
    }
    fn root(&mut self) -> String {
        let (roots, raw) = self.host.query(&json!({"op":"roots"}), &[]).unwrap();
        assert!(raw.is_empty());
        text(&roots[0], "id").unwrap().to_owned()
    }
    fn child(&mut self, parent: &str, name: &str) -> String {
        let rows = self.query("list", parent, json!({})).unwrap();
        text(
            rows.as_array()
                .unwrap()
                .iter()
                .find(|r| r["name"] == name)
                .unwrap(),
            "id",
        )
        .unwrap()
        .to_owned()
    }
}
#[test]
fn actual_native_read_write_create_rename_and_delete() {
    let mut f = Fixture::new();
    let root = f.root();
    let a = f
        .query(
            "create",
            &root,
            json!({"name":"owned.txt","mime":"text/plain"}),
        )
        .unwrap();
    let id = text(&a, "id").unwrap();
    assert_eq!(
        f.query("write", id, json!({"offset":0,"hex":"616263"}))
            .unwrap()["written"],
        3
    );
    assert_eq!(
        f.query("read", id, json!({"offset":1,"length":2})).unwrap()["hex"],
        "6263"
    );
    f.query("truncate", id, json!({"size":2})).unwrap();
    assert_eq!(disk::read(f.root.join("owned.txt")).unwrap(), b"ab");
    let folder = f
        .query("create", &root, json!({"name":"folder","mime":DIR}))
        .unwrap();
    let renamed = f
        .query(
            "rename",
            id,
            json!({"name":"new.txt","parent":folder["id"]}),
        )
        .unwrap();
    let moved = text(&renamed, "id").unwrap();
    assert_eq!(disk::read(f.root.join("folder/new.txt")).unwrap(), b"ab");
    assert!(f.query("stat", id, json!({})).is_err());
    assert!(f.query("delete", &root, json!({})).is_err());
    assert!(
        f.query("delete", text(&folder, "id").unwrap(), json!({}))
            .is_err()
    );
    f.query("delete", moved, json!({})).unwrap();
    f.query("delete", text(&folder, "id").unwrap(), json!({}))
        .unwrap();
    assert!(!f.root.join("folder").exists());
}
#[test]
fn exact_grant_revoke_and_read_only() {
    let mut f = Fixture::new();
    disk::write(f.root.join("file.txt"), b"owned").unwrap();
    let root = f.root();
    let id = f.child(&root, "file.txt");
    f.host
        .update("grant-read", f.root.to_str().unwrap(), None)
        .unwrap();
    assert_eq!(f.query("stat", &id, json!({})).unwrap()["writable"], false);
    assert!(
        f.query("write", &id, json!({"offset":0,"hex":"78"}))
            .is_err()
    );
    assert!(f.query("delete", &id, json!({})).is_err());
    assert_eq!(
        f.query("read", &id, json!({"offset":0,"length":5}))
            .unwrap()["hex"],
        "6f776e6564"
    );
    f.host
        .update("revoke", f.root.to_str().unwrap(), None)
        .unwrap();
    assert!(f.query("stat", &id, json!({})).is_err());
    assert!(f.host.grants().unwrap().is_empty());
}
#[test]
fn no_symlink_hardlink_fifo_or_denied_components() {
    let mut f = Fixture::new();
    let outside = f.host.home.join("outside.txt");
    disk::write(&outside, b"outside").unwrap();
    symlink(&outside, f.root.join("link.txt")).unwrap();
    disk::hard_link(&outside, f.root.join("hard.txt")).unwrap();
    disk::write(f.root.join("allowed.txt"), b"owned").unwrap();
    disk::write(f.root.join(".env"), b"never").unwrap();
    disk::write(f.root.join("paßwords"), b"never").unwrap();
    let fifo = f.root.join("fifo");
    let c =
        std::ffi::CString::new(std::os::unix::ffi::OsStrExt::as_bytes(fifo.as_os_str())).unwrap();
    assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
    let root = f.root();
    let rows = f.query("list", &root, json!({})).unwrap();
    assert_eq!(
        rows.as_array()
            .unwrap()
            .iter()
            .map(|r| r["name"].as_str().unwrap())
            .collect::<Vec<_>>(),
        vec!["allowed.txt"]
    );
    for name in [
        "../outside.txt",
        ".env",
        "paßwords",
        "id_rsa",
        "x.pem",
        "a/b",
        "a\\b",
    ] {
        assert!(
            f.query("create", &root, json!({"name":name,"mime":"text/plain"}))
                .is_err(),
            "{name}"
        );
    }
    assert_eq!(disk::read(outside).unwrap(), b"outside");
}
#[test]
fn replacements_and_no_overwrite() {
    let mut f = Fixture::new();
    disk::write(f.root.join("old"), b"original").unwrap();
    disk::write(f.root.join("existing"), b"existing").unwrap();
    let root = f.root();
    let id = f.child(&root, "old");
    assert!(f.query("rename", &id, json!({"name":"existing"})).is_err());
    assert_eq!(disk::read(f.root.join("existing")).unwrap(), b"existing");
    disk::rename(f.root.join("old"), f.root.join("retired")).unwrap();
    disk::write(f.root.join("old"), b"replacement").unwrap();
    assert!(f.query("delete", &id, json!({})).is_err());
    assert!(
        f.query("read", &id, json!({"offset":0,"length":5}))
            .is_err()
    );
    assert_eq!(disk::read(f.root.join("old")).unwrap(), b"replacement");
    assert_eq!(disk::read(f.root.join("retired")).unwrap(), b"original");
}
#[test]
fn nested_grant_boundary_and_off_mode() {
    let mut f = Fixture::new();
    let nested = f.root.join("nested");
    disk::create_dir(&nested).unwrap();
    disk::write(nested.join("file"), b"owned").unwrap();
    let root = f.root();
    let old = f.child(&root, "nested");
    f.host
        .update("grant-read", nested.to_str().unwrap(), None)
        .unwrap();
    assert!(f.query("list", &old, json!({})).is_err());
    let alias = f.child(&root, "nested");
    let child = f.child(&alias, "file");
    assert_eq!(
        f.query("stat", &child, json!({})).unwrap()["writable"],
        false
    );
    assert!(f.query("delete", &child, json!({})).is_err());
    f.host
        .update("revoke", nested.to_str().unwrap(), None)
        .unwrap();
    assert!(f.query("list", &alias, json!({})).is_err());
    let current = f.child(&root, "nested");
    assert_eq!(
        f.query("stat", &current, json!({})).unwrap()["writable"],
        true
    );
}
#[test]
fn binding_rejects_replaced_root_and_config_permissions() {
    let mut f = Fixture::new();
    let root = f.root();
    let original = f.root.with_file_name("retired");
    disk::rename(&f.root, &original).unwrap();
    disk::create_dir(&f.root).unwrap();
    assert!(f.query("list", &root, json!({})).is_err());
    let (roots, raw) = f.host.query(&json!({"op":"roots"}), &[]).unwrap();
    assert!(raw.is_empty() && roots.as_array().unwrap().iter().all(|r| r["id"] == "trash"));
    let cfg = f.host.config.clone();
    disk::set_permissions(&cfg, disk::Permissions::from_mode(0o644)).unwrap();
    assert!(f.host.grants().is_err());
}
#[test]
fn metadata_versions_and_limits_are_truthful() {
    let mut f = Fixture::new();
    disk::write(f.root.join("pic.png"), b"original").unwrap();
    let root = f.root();
    let id = f.child(&root, "pic.png");
    let first = f.query("stat", &id, json!({})).unwrap();
    assert_eq!(first["mime"], "image/png");
    assert_eq!(first["thumbnailVersion"], first["digestVersion"]);
    assert!(hex64(first["digestVersion"].as_str().unwrap()));
    disk::write(f.root.join("pic.png"), b"changed!").unwrap();
    let next = f.query("stat", &id, json!({})).unwrap();
    assert_ne!(first["thumbnailVersion"], next["thumbnailVersion"]);
    assert!(
        f.query("read", &id, json!({"offset":0,"length":262145}))
            .is_err()
    );
    assert!(
        f.query("write", &id, json!({"offset":0,"hex":"a"}))
            .is_err()
    );
    assert!(f.query("truncate", &id, json!({"size":-1})).is_err());
    assert!(
        f.query(
            "thumbnail",
            &id,
            json!({"edge":128,"version":first["thumbnailVersion"]})
        )
        .is_err()
    );
}
#[test]
fn protected_names_and_unknown_queries_never_mutate() {
    assert!(!fs::allowed_system_path(Path::new("/etc/passwd")));
    assert!(fs::confined_name("Safe Name", true).is_ok());
    assert!(fs::confined_name(".secret", false).is_err());
    assert!(fs::confined_name(".secret", true).is_ok());
    assert!(fs::confined_name(".git", true).is_err());
    assert!(fs::confined_name("PAẞWORDS", true).is_err());
    let mut f = Fixture::new();
    // Explicitly prove the policy that denied fixtures placed in a hidden
    // checkout ancestor: changing fixture custody never relaxes real grants.
    let hidden_home = f._temp.path().join(".hidden-grant").join("home");
    let hidden_root = hidden_home.join("Shared");
    disk::create_dir_all(&hidden_root).unwrap();
    let mut hidden_host = DeviceHost::new(hidden_home, &"b".repeat(64), false, false).unwrap();
    assert!(hidden_host.update("grant-write", hidden_root.to_str().unwrap(), None).is_err());
    assert!(hidden_host.grants().unwrap().is_empty());
    let root = f.root();
    assert!(f.query("unknown", &root, json!({})).is_err());
    assert!(f.query("mount", &root, json!({})).unwrap()["ok"] == false);
    assert!(f.query("unmount", &root, json!({})).unwrap()["ok"] == false);
    assert!(f.query("trash", &root, json!({})).unwrap()["ok"] == false);
}

#[test]
fn actual_native_raw_folder_blocks_do_not_use_legacy_hex() {
    let mut f = Fixture::new();
    disk::write(f.root.join("raw.bin"), b"old").unwrap();
    let root = f.root();
    let id = f.child(&root, "raw.bin");
    let q = json!({"op":"write","id":id,"offset":0});
    let (meta, raw) = f.host.query(&q, &[0, 255, 3]).unwrap();
    assert_eq!(meta, json!({"written":3}));
    assert!(raw.is_empty());
    assert!(
        f.host
            .query(
                &json!({"op":"write","id":id,"offset":0,"hex":"abcd"}),
                &[1, 2]
            )
            .is_err()
    );
    let (meta, raw) = f
        .host
        .query(&json!({"op":"read","id":id,"offset":0,"length":3}), &[])
        .unwrap();
    assert_eq!(meta, json!({"length":3}));
    assert_eq!(raw, [0, 255, 3]);
    assert!(f.host.query(&json!({"op":"stat","id":id}), &[1]).is_err());
}

#[test]
fn linked_list_rejects_nested_parent_substitution_after_opening_original() {
    let mut f = Fixture::new();
    let parent = f.root.join("owned-nested");
    let retired = f.root.join("owned-retired");
    disk::create_dir(&parent).unwrap();
    disk::write(parent.join("same-name.txt"), b"old").unwrap();
    let root = f.root();
    let original = f.child(&root, "owned-nested");
    let original_row = f.child(&original, "same-name.txt");
    assert_eq!(f.query("stat", &original_row, json!({})).unwrap()["size"], 3);
    let old_parent = parent.clone();
    let old_retired = retired.clone();
    f.host.list_before_child = Some(Box::new(move || {
        disk::rename(&old_parent, &old_retired).unwrap();
        disk::create_dir(&old_parent).unwrap();
        disk::write(old_parent.join("same-name.txt"), b"replacement").unwrap();
    }));
    let stale = f.query("list", &original, json!({}));
    assert_eq!(disk::read(retired.join("same-name.txt")).unwrap(), b"old");
    assert_eq!(disk::read(parent.join("same-name.txt")).unwrap(), b"replacement");
    // A stale original directory must not publish successor metadata.
    // Baseline returns Ok(row size=11), exposing the defect.
    assert!(stale.is_err(), "original listing published replacement: {stale:?}");
    assert!(f.query("stat", &original, json!({})).is_err());
    let successor = f.child(&root, "owned-nested");
    assert_ne!(successor, original);
    let successor_row = f.child(&successor, "same-name.txt");
    assert_ne!(successor_row, original_row);
    assert_eq!(f.query("stat", &successor_row, json!({})).unwrap()["size"], 11);
}


#[test]
fn thumbnail_decoder_availability_is_lazy_per_actual_listing() {
    use std::sync::{
        Arc,
        atomic::{AtomicBool, AtomicUsize, Ordering},
    };
    let mut f = Fixture::new();
    let video = Arc::new(AtomicBool::new(true));
    let pdf = Arc::new(AtomicBool::new(false));
    let video_calls = Arc::new(AtomicUsize::new(0));
    let pdf_calls = Arc::new(AtomicUsize::new(0));
    f.host.thumbnail_probe = Some(Arc::new({
        let (video, pdf, video_calls, pdf_calls) =
            (video.clone(), pdf.clone(), video_calls.clone(), pdf_calls.clone());
        move |path| match path {
            "/usr/bin/ffmpeg" => {
                video_calls.fetch_add(1, Ordering::Relaxed);
                video.load(Ordering::Relaxed)
            }
            "/usr/bin/pdftoppm" => {
                pdf_calls.fetch_add(1, Ordering::Relaxed);
                pdf.load(Ordering::Relaxed)
            }
            _ => panic!("unexpected decoder probe: {path}"),
        }
    }));
    let root = f.root();
    // Exactly the existing maximum listing batch, not an invented pagination
    // route. Owned zero-byte files only; never invoke a decoder.
    for i in 0..1024 {
        disk::write(f.root.join(format!("video-{i:04}.MP4")), b"").unwrap();
    }
    let first = f.query("list", &root, json!({})).unwrap();
    assert_eq!(first.as_array().unwrap().len(), 1024);
    assert_eq!(video_calls.load(Ordering::Relaxed), 1);
    assert_eq!(pdf_calls.load(Ordering::Relaxed), 0);
    for row in first.as_array().unwrap() {
        let name = text(row, "name").unwrap();
        let expected = thumbnail::version(&disk::metadata(f.root.join(name)).unwrap());
        assert_eq!(row["thumbnailVersion"], expected);
    }
    video.store(false, Ordering::Relaxed);
    let second = f.query("list", &root, json!({})).unwrap();
    assert_eq!(second.as_array().unwrap().len(), 1024);
    assert_eq!(video_calls.load(Ordering::Relaxed), 2);
    assert_eq!(pdf_calls.load(Ordering::Relaxed), 0);
    for old in first.as_array().unwrap() {
        let same = second.as_array().unwrap().iter().find(|r| r["id"] == old["id"]).unwrap();
        let mut expected = old.clone();
        expected.as_object_mut().unwrap().remove("thumbnailVersion");
        assert_eq!(same, &expected);
    }
    // Separate mixed listing on the same host; a new request observes
    // current video and PDF availability, built-in image and unknown kinds
    // never invoke either executable probe.
    for row in second.as_array().unwrap() {
        disk::remove_file(f.root.join(text(row, "name").unwrap())).unwrap();
    }
    for name in ["one.mp4", "two.WEBM", "one.pdf", "two.PDF", "image.png", "plain.txt"] {
        disk::write(f.root.join(name), b"owned").unwrap();
    }
    pdf.store(true, Ordering::Relaxed);
    let mixed = f.query("list", &root, json!({})).unwrap();
    assert_eq!(mixed.as_array().unwrap().len(), 6);
    assert_eq!(video_calls.load(Ordering::Relaxed), 3);
    assert_eq!(pdf_calls.load(Ordering::Relaxed), 1);
    for row in mixed.as_array().unwrap() {
        let name = text(row, "name").unwrap();
        let expected = matches!(name, "one.pdf" | "two.PDF" | "image.png");
        assert_eq!(row.get("thumbnailVersion").is_some(), expected);
        if expected {
            let version = thumbnail::version(&disk::metadata(f.root.join(name)).unwrap());
            assert_eq!(row["thumbnailVersion"], version);
        }
    }
    // STAT shares the exact version for an admitted thumbnail and digest.
    // An unsupported file still independently advertises the digest.
    for row in mixed.as_array().unwrap() {
        let name = text(row, "name").unwrap();
        let stat = f.query("stat", text(row, "id").unwrap(), json!({})).unwrap();
        assert_eq!(stat.get("thumbnailVersion"), row.get("thumbnailVersion"));
        let version = thumbnail::version(&disk::metadata(f.root.join(name)).unwrap());
        assert_eq!(stat["digestVersion"], version);
        if let Some(v) = stat.get("thumbnailVersion") {
            assert_eq!(v, &stat["digestVersion"]);
        }
    }
}
