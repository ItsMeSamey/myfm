use serde_json::{Value, json};
use std::{
    collections::{HashSet, VecDeque},
    fs,
    io::{self, Write},
    os::unix::fs::MetadataExt,
    path::{Path, PathBuf},
    sync::{Mutex, mpsc},
    time::{Duration, Instant},
};
#[derive(Default)]
struct Usage {
    allocated: u64,
    apparent: u64,
    items: u64,
    errors: u64,
}
fn event(id: usize, name: &str, dir: bool, u: &Usage, done: bool) -> Value {
    json!({"id":id,"name":name,"dir":dir,"allocated":u.allocated,"apparent":u.apparent,"items":u.items,"errors":u.errors,"done":done})
}
fn walk(
    path: PathBuf,
    device: u64,
    seen: &Mutex<HashSet<(u64, u64)>>,
    mut report: impl FnMut(&Usage, bool),
) {
    let mut u = Usage::default();
    let mut last = Instant::now();
    // Iterator stack bounds memory by directory depth rather than number of files.
    let mut stack = Vec::new();
    let mut next = Some(path);
    loop {
        if let Some(p) = next.take() {
            match fs::symlink_metadata(&p) {
                Ok(m) if m.dev() == device => {
                    u.items += 1;
                    if m.is_dir()
                        || m.nlink() <= 1
                        || seen.lock().unwrap().insert((m.dev(), m.ino()))
                    {
                        u.allocated += m.blocks() * 512;
                        u.apparent += m.len();
                    }
                    if m.is_dir() {
                        match fs::read_dir(p) {
                            Ok(it) => stack.push(it),
                            Err(_) => u.errors += 1,
                        }
                    }
                }
                Ok(_) => {}
                Err(_) => u.errors += 1,
            }
        }
        if last.elapsed() >= Duration::from_millis(100) {
            report(&u, false);
            last = Instant::now();
        }
        loop {
            let Some(it) = stack.last_mut() else {
                report(&u, true);
                return;
            };
            match it.next() {
                Some(Ok(e)) => {
                    next = Some(e.path());
                    break;
                }
                Some(Err(_)) => u.errors += 1,
                None => {
                    stack.pop();
                }
            }
        }
    }
}
pub fn scan(root: &Path) -> io::Result<()> {
    let device = fs::metadata(root)?.dev();
    let seen = Mutex::new(HashSet::new());
    let mut queue = VecDeque::new();
    for (id, e) in fs::read_dir(root)?.enumerate() {
        let e = e?;
        queue.push_back((
            id,
            e.file_name().to_string_lossy().into_owned(),
            e.file_type()?.is_dir(),
            e.path(),
        ));
    }
    let queue = Mutex::new(queue);
    let (tx, rx) = mpsc::sync_channel::<Value>(128);
    let mut out = io::BufWriter::new(io::stdout().lock());
    std::thread::scope(|scope| {
        for _ in 0..std::thread::available_parallelism()
            .map(|n| n.get())
            .unwrap_or(1)
            .clamp(1, 8)
        {
            let tx = tx.clone();
            let q = &queue;
            let seen = &seen;
            scope.spawn(move || {
                loop {
                    let Some((id, name, dir, path)) = q.lock().unwrap().pop_front() else {
                        break;
                    };
                    if tx
                        .send(event(id, &name, dir, &Usage::default(), false))
                        .is_err()
                    {
                        break;
                    }
                    walk(path, device, seen, |u, done| {
                        let _ = tx.send(event(id, &name, dir, u, done));
                    });
                }
            });
        }
        drop(tx);
        for v in rx {
            writeln!(out, "{v}")?;
            out.flush()?;
        }
        Ok(())
    })
}
