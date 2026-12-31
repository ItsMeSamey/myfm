mod trash_guard;
use jni::{
    JNIEnv,
    objects::{JClass, JString},
    sys::jstring,
};
use myfm_usage::{Event, Request, Session, Status};
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{
        Mutex,
        atomic::{AtomicU64, Ordering},
    },
    time::{Duration, Instant},
};

const MAX_AGE: Duration = Duration::from_secs(30);
const VIEW: u64 = 1;

// One usage-core arena and one receiver across all panes. Replacing the
// subscription preserves previously measured descendants for child/back.
struct Scanner {
    session: Session,
    request: u64,
    generation: u64,
    // Initially the creation timestamp; the first complete reusable result
    // may anchor it once at completion, not on later cached navigation.
    freshness: Instant,
    retry: Vec<PathBuf>,
}

#[derive(Default)]
struct Cache {
    generation: AtomicU64,
    scanner: Mutex<Option<Scanner>>,
}

impl Cache {
    fn invalidate(&self) {
        self.generation.fetch_add(1, Ordering::AcqRel);
        // Called from the UI thread. A busy reader checks the generation itself.
        if let Ok(mut idle) = self.scanner.try_lock() {
            *idle = None;
        }
    }

    fn scan(&self, path: &Path, cancelled: impl FnMut() -> bool) -> Result<String, String> {
        self.scan_with_clock(path, cancelled, Instant::now)
    }

    fn scan_with_clock(
        &self, path: &Path, mut cancelled: impl FnMut() -> bool, now: impl Fn() -> Instant,
    ) -> Result<String, String> {
        let mut slot = self.scanner.lock().map_err(|_| "Scanner unavailable")?;
        loop {
            if cancelled() {
                return Err("Cancelled".into());
            }
            let generation = self.generation.load(Ordering::Acquire);
            if slot
                .as_ref()
                .is_none_or(|s| s.generation != generation || now().saturating_duration_since(s.freshness) >= MAX_AGE)
            {
                *slot = None;
                *slot = Some(Scanner {
                    session: Session::with_threads(3).map_err(|e| e.to_string())?,
                    request: 0,
                    generation,
                    freshness: now(),
                    retry: Vec::new(),
                });
            }
            let stale = || self.generation.load(Ordering::Acquire) != generation;
            let result = slot.as_mut().unwrap().read(path, || stale() || cancelled());
            if stale() {
                *slot = None;
                continue;
            }
            if matches!(result, Ok((_, true, true))) && slot.as_ref().unwrap().request == 1 {
                // A long initial whole-drive scan must not age out its own
                // freshly completed arena before immediate child/back reuse.
                // A partial/error observation or later cached child does not
                // extend freshness of previously observed siblings.
                slot.as_mut().unwrap().freshness = now();
            }
            if !matches!(result, Ok((_, true, _))) {
                // A canceled request can still have queued events. Failed and
                // unattributed errors must never become reusable totals.
                *slot = None;
            }
            return result.map(|(json, _, _)| json);
        }
    }
}

// Keep the JNI wire format without materializing a second tree of JSON
// values (including a heap allocation for each three-element row).
type Sizes = HashMap<u64, (String, u64, u32)>;

#[derive(serde::Serialize)]
struct ScanResult<'a> {
    errors: u32,
    status: &'static str,
    message: Option<String>,
    diagnostics: HashMap<&'a str, String>,
    #[serde(serialize_with = "serialize_rows")]
    rows: &'a Sizes,
}

fn serialize_rows<S: serde::Serializer>(rows: &Sizes, serializer: S) -> Result<S::Ok, S::Error> {
    serializer.collect_seq(rows.values())
}

impl Scanner {
    fn read(
        &mut self,
        path: &Path,
        mut cancelled: impl FnMut() -> bool,
    ) -> Result<(String, bool, bool), String> {
        // Android commonly denies Android/data. Retry just the failed branches
        // before subscribing, keeping completed siblings available for navigation.
        for branch in self.retry.drain(..) {
            self.session
                .try_send(Request::Invalidate {
                    path: branch,
                    recursive: true,
                })
                .map_err(|e| e.to_string())?;
        }
        self.request += 1;
        let request = self.request;
        self.session
            .try_send(Request::Subscribe {
                view: VIEW,
                request,
                path: path.to_owned(),
                cross_mounts: false,
                force: false,
            })
            .map_err(|e| e.to_string())?;
        let mut sizes = HashMap::new();
        let mut active = None;
        loop {
            if cancelled() {
                return Err("Cancelled".into());
            }
            match self.session.recv_timeout(Duration::from_millis(100)) {
                Ok(Event::Begin {
                    view: VIEW,
                    request: id,
                    epoch,
                    ..
                }) if id == request => {
                    active = Some((id, epoch));
                    sizes.clear();
                }
                Ok(Event::Rows {
                    view: VIEW,
                    request: id,
                    epoch,
                    rows,
                }) if active == Some((id, epoch)) => {
                    for row in rows {
                        sizes.insert(
                            row.node,
                            (
                                row.name.into_string().unwrap_or_else(|raw| raw.to_string_lossy().into_owned()),
                                row.apparent,
                                row.errors,
                            ),
                        );
                    }
                }
                Ok(Event::Remove {
                    view: VIEW,
                    request: id,
                    epoch,
                    node,
                }) if active == Some((id, epoch)) => {
                    sizes.remove(&node);
                }
                Ok(Event::State {
                    view: VIEW,
                    request: id,
                    epoch,
                    status,
                    errors,
                    message,
                    diagnostics,
                }) if active == Some((id, epoch)) => {
                    if matches!(status, Status::Complete | Status::Partial)
                        || status == Status::Error && errors > 0 && !sizes.is_empty()
                    {
                        let mut attributed = 0u64;
                        for (name, _, count) in sizes.values().filter(|r| r.2 > 0).take(16) {
                            if name.contains(char::REPLACEMENT_CHARACTER) {
                                break;
                            }
                            self.retry.push(path.join(name));
                            attributed += u64::from(*count);
                        }
                        let result = ScanResult {
                            errors,
                            status: match status {
                                Status::Complete => "complete",
                                Status::Partial => "partial",
                                _ => "error",
                            },
                            message,
                            diagnostics: diagnostics.into_iter().filter_map(|d| {
                                sizes.get(&d.node).map(|row| (row.0.as_str(), d.message))
                            }).collect(),
                            rows: &sizes,
                        };
                        let json = serde_json::to_string(&result).map_err(|e| e.to_string())?;
                        return Ok((json, attributed == u64::from(errors),
                            status == Status::Complete));
                    }
                    if matches!(status, Status::Error | Status::Stopped) {
                        return Err(message.unwrap_or_else(|| "Scan stopped".into()));
                    }
                }
                Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => {
                    return Err("Scanner closed".into());
                }
                _ => {}
            }
        }
    }
}

static CACHE: std::sync::LazyLock<Cache> = std::sync::LazyLock::new(Cache::default);

#[unsafe(no_mangle)]
pub extern "system" fn Java_dev_myfm_Scanner_invalidate(_: JNIEnv, _: JClass) {
    CACHE.invalidate();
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
            CACHE.scan(Path::new(&s), || {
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
    fn scan_wire_preserves_names_counts_and_diagnostics() {
        let name = "文📂\n\"\\";
        let sizes = Sizes::from([(7, (name.to_owned(), u64::MAX, 3))]);
        let result = ScanResult {
            errors: 3,
            status: "partial",
            message: None,
            diagnostics: HashMap::from([(name, "unreadable".to_owned())]),
            rows: &sizes,
        };
        let text = serde_json::to_string(&result).unwrap();
        assert_eq!(
            serde_json::from_str::<serde_json::Value>(&text).unwrap(),
            serde_json::json!({
                "errors": 3, "status": "partial", "message": null,
                "diagnostics": {(name): "unreadable"},
                "rows": [[name, u64::MAX, 3]]
            })
        );
    }

    #[test]
    fn nested_size_and_cancel() {
        let cache = Cache::default();
        let root = std::env::temp_dir().join(format!("myfm-{}", std::process::id()));
        std::fs::create_dir_all(root.join("dir")).unwrap();
        std::fs::write(root.join("dir/file"), [1u8; 7777]).unwrap();
        let result = cache.scan(&root, || false).unwrap();
        let row = &serde_json::from_str::<serde_json::Value>(&result).unwrap()["rows"][0];
        assert_eq!(row[0], "dir");
        assert_eq!(row[1], 7777 + root.join("dir").metadata().unwrap().len());
        assert_eq!(cache.scan(&root, || true).unwrap_err(), "Cancelled");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn navigation_reuses_session_but_refresh_and_age_recheck_deep_edits() {
        use std::fs;
        let cache = Cache::default();
        let root = std::env::temp_dir().join(format!("myfm-cache-{}", std::process::id()));
        let child = root.join("folder");
        fs::create_dir_all(&child).unwrap();
        let file = child.join("file");
        fs::write(&file, b"a").unwrap();
        let read = |path: &Path| -> u64 {
            let text = cache.scan(path, || false).unwrap();
            serde_json::from_str::<serde_json::Value>(&text).unwrap()["rows"][0][1]
                .as_u64()
                .unwrap()
        };
        let dir_size = child.metadata().unwrap().len();
        assert_eq!(read(&root), dir_size + 1);
        assert_eq!(read(&child), 1);
        assert_eq!(read(&root), dir_size + 1);
        assert_eq!(cache.scanner.lock().unwrap().as_ref().unwrap().request, 3);
        fs::write(&file, b"edited").unwrap();
        cache.invalidate();
        assert_eq!(read(&root), dir_size + 6);
        fs::write(&file, b"newer").unwrap();
        cache.scanner.lock().unwrap().as_mut().unwrap().freshness -= MAX_AGE;
        assert_eq!(read(&child), 5);

        // Simulate invalidation during a JNI callback with the receiver locked.
        let mut polls = 0;
        let result = cache
            .scan(&child, || {
                polls += 1;
                if polls == 2 {
                    fs::write(&file, b"changed").unwrap();
                    cache.invalidate();
                }
                false
            })
            .unwrap();
        assert_eq!(
            serde_json::from_str::<serde_json::Value>(&result).unwrap()["rows"][0][1],
            7
        );
        let mut polls = 0;
        assert!(
            cache
                .scan(&child, || {
                    polls += 1;
                    polls > 1
                })
                .is_err()
        );
        assert!(cache.scanner.lock().unwrap().is_none());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn first_complete_scan_anchors_freshness_but_cached_navigation_does_not_extend_it() {
        use std::{cell::Cell, fs};
        let cache = Cache::default();
        let root = std::env::temp_dir().join(format!("myfm-long-first-{}", std::process::id()));
        let child = root.join("child");
        fs::create_dir_all(&child).unwrap();
        let file = child.join("file");
        fs::write(&file, b"one").unwrap();
        let started = Instant::now();
        let clock = Cell::new(started);
        let mut checks = 0;
        let parent = cache.scan_with_clock(&root, || {
            checks += 1;
            // First check precedes creation. Subsequent check is inside
            // the actual native Session read, with a simulated long elapsed
            // interval (no artificial sleep or large test files).
            if checks == 2 { clock.set(started + MAX_AGE + Duration::from_secs(1)); }
            false
        }, || clock.get()).unwrap();
        assert!(checks >= 2);
        let completed = clock.get();
        assert_eq!(serde_json::from_str::<serde_json::Value>(&parent).unwrap()["status"], "complete");
        {
            let slot = cache.scanner.lock().unwrap();
            let s = slot.as_ref().unwrap();
            assert_eq!(s.freshness, completed);
            assert_eq!(s.request, 1);
        }
        let value = |path: &Path| -> u64 {
            let text = cache.scan_with_clock(path, || false, || clock.get()).unwrap();
            serde_json::from_str::<serde_json::Value>(&text).unwrap()["rows"][0][1].as_u64().unwrap()
        };
        assert_eq!(value(&child), 3);
        clock.set(completed + MAX_AGE - Duration::from_secs(1));
        assert_eq!(value(&root), child.metadata().unwrap().len() + 3);
        {
            let slot = cache.scanner.lock().unwrap();
            let s = slot.as_ref().unwrap();
            assert_eq!(s.request, 3); // same actual arena parent/child/back
            assert_eq!(s.freshness, completed); // not sliding
        }
        fs::write(&file, b"newer").unwrap();
        clock.set(completed + MAX_AGE);
        assert_eq!(value(&child), 5);
        assert_eq!(cache.scanner.lock().unwrap().as_ref().unwrap().request, 1);
        fs::remove_dir_all(root).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn unreadable_subtree_preserves_readable_sizes() {
        use std::fs;
        use std::os::unix::fs::PermissionsExt;
        let cache = Cache::default();
        let root = std::env::temp_dir().join(format!("myfm-partial-{}", std::process::id()));
        let denied = root.join("denied");
        fs::create_dir_all(&denied).unwrap();
        fs::write(root.join("visible"), [1u8; 4096]).unwrap();
        fs::set_permissions(&denied, fs::Permissions::from_mode(0)).unwrap();
        let restricted = fs::read_dir(&denied).is_err();
        let result = cache.scan(&root, || false);
        fs::set_permissions(&denied, fs::Permissions::from_mode(0o700)).unwrap();
        fs::write(denied.join("restored"), b"ok").unwrap();
        let fresh = cache.scan(&root, || false).unwrap();
        let restored: serde_json::Value = serde_json::from_str(&fresh).unwrap();
        assert_eq!(restored["errors"], 0);
        assert!(
            restored["rows"]
                .as_array()
                .unwrap()
                .iter()
                .any(|r| r[0] == "denied" && r[1] == denied.metadata().unwrap().len() + 2)
        );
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
        assert!(cache.scan(&root, || false).is_err());
    }
}
