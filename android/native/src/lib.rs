use jni::{
    JNIEnv,
    objects::{JClass, JString},
    sys::jstring,
};
use myfm_usage::{Event, Request, Session, Status};
use std::{collections::HashMap, path::Path, time::Duration};

fn scan(path: &Path, mut cancelled: impl FnMut() -> bool) -> Result<String, String> {
    let session = Session::with_threads(3).map_err(|e| e.to_string())?;
    session
        .try_send(Request::Subscribe {
            view: 1,
            request: 1,
            path: path.to_owned(),
            cross_mounts: false,
            force: false,
        })
        .map_err(|e| e.to_string())?;
    let mut sizes = HashMap::new();
    loop {
        if cancelled() {
            return Err("Cancelled".into());
        }
        match session.recv_timeout(Duration::from_millis(200)) {
            Ok(Event::Rows { rows, .. }) => {
                for row in rows {
                    sizes.insert(
                        row.node,
                        (
                            row.name.to_string_lossy().into_owned(),
                            row.apparent,
                            row.errors,
                        ),
                    );
                }
            }
            Ok(Event::Remove { node, .. }) => {
                sizes.remove(&node);
            }
            Ok(Event::State { status, errors, .. })
                if status == Status::Complete
                    || (status == Status::Error && errors > 0 && !sizes.is_empty()) =>
            {
                // Android can list shared storage while denying individual subtrees.
                // Keep measured rows and propagate the count of incomplete entries.
                return Ok(serde_json::json!({"errors": errors,"rows":sizes.into_values().collect::<Vec<_>>()}).to_string());
            }
            Ok(Event::State {
                status: Status::Error | Status::Stopped,
                message,
                ..
            }) => return Err(message.unwrap_or_else(|| "Scan stopped".into())),
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => {
                return Err("Scanner closed".into());
            }
            _ => {}
        }
    }
}

#[unsafe(no_mangle)]
pub extern "system" fn Java_dev_myfm_Scanner_scan(
    mut env: JNIEnv,
    _: JClass,
    path: JString,
    flag: jni::objects::JObject,
) -> jstring {
    let result = env
        .get_string(&path)
        .map(String::from)
        .map_err(|e| e.to_string())
        .and_then(|s| {
            scan(Path::new(&s), || {
                env.call_method(&flag, "get", "()Z", &[])
                    .and_then(|v| v.z())
                    .unwrap_or(true)
            })
        });
    match result {
        Ok(json) => env
            .new_string(json)
            .map(|s| s.into_raw())
            .unwrap_or_default(),
        Err(message) => {
            let _ = env.throw_new("java/io/IOException", message);
            std::ptr::null_mut()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn nested_size_and_cancel() {
        let root = std::env::temp_dir().join(format!("myfm-{}", std::process::id()));
        std::fs::create_dir_all(root.join("dir")).unwrap();
        std::fs::write(root.join("dir/file"), [1u8; 7777]).unwrap();
        let result = scan(&root, || false).unwrap();
        let row = &serde_json::from_str::<serde_json::Value>(&result).unwrap()["rows"][0];
        assert_eq!(row[0], "dir");
        assert_eq!(row[1], 7777 + root.join("dir").metadata().unwrap().len());
        assert_eq!(scan(&root, || true).unwrap_err(), "Cancelled");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn unreadable_subtree_preserves_readable_sizes() {
        use std::fs;
        use std::os::unix::fs::PermissionsExt;
        let root = std::env::temp_dir().join(format!("myfm-partial-{}", std::process::id()));
        let denied = root.join("denied");
        fs::create_dir_all(&denied).unwrap();
        fs::write(root.join("visible"), [1u8; 4096]).unwrap();
        fs::set_permissions(&denied, fs::Permissions::from_mode(0)).unwrap();
        let restricted = fs::read_dir(&denied).is_err();
        let result = scan(&root, || false);
        fs::set_permissions(&denied, fs::Permissions::from_mode(0o700)).unwrap();
        fs::remove_dir_all(&root).unwrap();
        let report: serde_json::Value = serde_json::from_str(&result.unwrap()).unwrap();
        if restricted {
            assert!(report["errors"].as_u64().unwrap() > 0);
        }
        assert!(
            report["rows"]
                .as_array()
                .unwrap()
                .iter()
                .any(|row| row[0] == "visible" && row[1] == 4096)
        );
        assert!(scan(&root, || false).is_err());
    }
}
