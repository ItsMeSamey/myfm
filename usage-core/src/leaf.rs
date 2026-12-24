//! Compatibility for standalone LDU's non-directory roots. The final path
//! component is inspected relative to a held parent directory; symlinks
//! never turn into inadvertent recursive scans. No second scanner.
use super::{Meta, open_directory};
use std::{
    ffi::OsString,
    fs,
    io::{self, Write},
    path::{Path, PathBuf},
};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LeafRoot {
    /// Absolute user-visible path, without dereferencing the final component.
    pub path: PathBuf,
    pub name: OsString,
    pub dev: u64,
    pub ino: u64,
    pub allocated: u64,
    pub apparent: u64,
    /// Symlink, device or other non-regular filesystem entry.
    pub notreg: bool,
}

/// Snapshot the root's actual kind and identity before admitting work. A
/// directory uses its canonical parent plus the original no-follow final
/// component, so the caller can request identity-checked traversal.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RootInspection {
    Directory { path: PathBuf, dev: u64, ino: u64 },
    Leaf(LeafRoot),
}

pub fn inspect_root(path: &Path) -> io::Result<RootInspection> {
    let path = if path.is_absolute() {
        path.to_owned()
    } else {
        std::env::current_dir()?.join(path)
    };
    let (Some(name), Some(parent)) = (path.file_name(), path.parent()) else {
        // Root and terminal ".."/"." have directory semantics.
        let canonical = fs::canonicalize(&path)?;
        let meta = Meta::from(open_directory(&canonical)?.metadata()?);
        return Ok(RootInspection::Directory {
            path: canonical,
            dev: meta.key.dev,
            ino: meta.key.ino,
        });
    };
    let canonical_parent = fs::canonicalize(parent)?;
    let anchored_parent = open_directory(&canonical_parent)?;
    #[cfg(target_os = "linux")]
    let meta = {
        use std::os::fd::AsRawFd;
        let child =
            PathBuf::from(format!("/proc/self/fd/{}", anchored_parent.as_raw_fd())).join(name);
        Meta::from(fs::symlink_metadata(child)?)
    };
    #[cfg(not(target_os = "linux"))]
    let meta = super::portable::stat_child(&anchored_parent, name)?;
    if meta.dir {
        return Ok(RootInspection::Directory {
            path: canonical_parent.join(name),
            dev: meta.key.dev,
            ino: meta.key.ino,
        });
    }
    Ok(RootInspection::Leaf(LeafRoot {
        name: name.to_owned(),
        path,
        dev: meta.key.dev,
        ino: meta.key.ino,
        allocated: meta.bytes,
        apparent: meta.apparent,
        notreg: meta.notreg,
    }))
}

/// Compatibility helper for checking a previously captured leaf before
/// export publication. A symlink, even to a directory, remains a leaf.
pub fn inspect_leaf_root(path: &Path) -> io::Result<Option<LeafRoot>> {
    match inspect_root(path)? {
        RootInspection::Directory { .. } => Ok(None),
        RootInspection::Leaf(leaf) => Ok(Some(leaf)),
    }
}

impl LeafRoot {
    /// Original LDU's ncdu format wraps a non-directory root in its parent,
    /// whose own sizes are zero. The leaf's inode is accounted exactly once.
    pub fn write_ncdu(&self, mut out: impl Write) -> io::Result<()> {
        use serde_json::json;
        let timestamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_secs();
        let parent = self.path.parent().unwrap_or(&self.path).to_string_lossy();
        let name = self.name.to_string_lossy();
        let mut leaf = json!({"name":name,"dsize":self.allocated,"asize":self.apparent});
        if self.notreg {
            leaf["notreg"] = json!(true);
        }
        serde_json::to_writer(
            &mut out,
            &json!([1,2,{"progname":"ldu","progver":env!("CARGO_PKG_VERSION"),"timestamp":timestamp},[{"name":parent,"asize":0,"dsize":0},leaf]]),
        )?;
        out.write_all(b"\n")?;
        out.flush()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::{
        ffi::OsStringExt,
        fs::{MetadataExt, symlink},
    };
    #[test]
    fn leaves_preserve_nofollow_identity_and_ncdu_wrapper() {
        struct Fixture(PathBuf);
        impl Drop for Fixture {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../.tmp");
        fs::create_dir_all(&root).unwrap();
        let nonce = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let fixture = Fixture(root.join(format!("ldu-leaf-{}-{nonce}", std::process::id())));
        fs::create_dir(&fixture.0).unwrap();
        let dir = fixture.0.join("directory");
        fs::create_dir(&dir).unwrap();
        assert!(inspect_leaf_root(&dir).unwrap().is_none());
        let md = fs::symlink_metadata(&dir).unwrap();
        let RootInspection::Directory { path, dev, ino } = inspect_root(&dir).unwrap() else {
            panic!("directory misclassified")
        };
        assert_eq!(path, fs::canonicalize(&dir).unwrap());
        assert_eq!((dev, ino), (md.dev(), md.ino()));
        let file = fixture
            .0
            .join(std::ffi::OsString::from_vec(b"raw-\xff".to_vec()));
        fs::write(&file, b"five!").unwrap();
        let link = fixture.0.join("link-to-directory");
        symlink(&dir, &link).unwrap();
        for (path, notreg) in [(&file, false), (&link, true)] {
            let md = fs::symlink_metadata(path).unwrap();
            let leaf = inspect_leaf_root(path).unwrap().unwrap();
            assert_eq!(
                (
                    leaf.dev,
                    leaf.ino,
                    leaf.allocated,
                    leaf.apparent,
                    leaf.notreg
                ),
                (md.dev(), md.ino(), md.blocks() * 512, md.len(), notreg)
            );
            let mut bytes = Vec::new();
            leaf.write_ncdu(&mut bytes).unwrap();
            let json: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
            assert_eq!(json[3][0]["asize"], 0);
            assert_eq!(json[3][0]["dsize"], 0);
            assert_eq!(json[3][1]["dsize"], leaf.allocated);
            assert_eq!(json[3][1]["asize"], leaf.apparent);
            assert_eq!(json[3][1]["notreg"].as_bool().unwrap_or(false), notreg);
            assert_eq!(json[3].as_array().unwrap().len(), 2);
        }
    }
}
