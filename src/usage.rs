use std::{
    collections::HashSet,
    fs::{self, DirEntry},
    io::{self, Write},
    os::unix::fs::MetadataExt,
    path::Path,
    sync::{Arc, Mutex, mpsc},
    time::{Duration, Instant},
};
#[derive(Clone, Copy, Default)]
struct Usage {
    allocated: u64,
    apparent: u64,
    items: u64,
    errors: u64,
}
struct Event {
    id: usize,
    name: Arc<str>,
    dir: bool,
    usage: Usage,
    done: bool,
}
impl Event {
    fn write(&self, out: &mut impl Write) -> io::Result<()> {
        let u = self.usage;
        write!(out, "{{\"id\":{},\"name\":", self.id)?;
        serde_json::to_writer(&mut *out, &*self.name)?;
        writeln!(
            out,
            ",\"dir\":{},\"allocated\":{},\"apparent\":{},\"items\":{},\"errors\":{},\"done\":{}}}",
            self.dir, u.allocated, u.apparent, u.items, u.errors, self.done
        )
    }
}
fn walk(
    entry: DirEntry,
    device: u64,
    seen: &Mutex<HashSet<(u64, u64)>>,
    mut report: impl FnMut(&Usage, bool) -> bool,
) {
    let mut u = Usage::default();
    let mut last = Instant::now();
    let mut since_check = 0;
    // On Unix DirEntry::metadata stats the directory-relative name without a
    // fresh path allocation. Only directories need a joined PathBuf to descend.
    let mut stack = Vec::new();
    let mut next = Some(entry);
    loop {
        if let Some(e) = next.take() {
            match e.metadata() {
                Ok(m) if m.dev() == device => {
                    u.items += 1;
                    if m.is_dir()
                        || m.nlink() <= 1
                        || seen.lock().unwrap().insert((m.dev(), m.ino()))
                    {
                        u.allocated = u.allocated.saturating_add(m.blocks().saturating_mul(512));
                        u.apparent = u.apparent.saturating_add(m.len());
                    }
                    if m.is_dir() {
                        match fs::read_dir(e.path()) {
                            Ok(it) => stack.push(it),
                            Err(_) => u.errors += 1,
                        }
                    }
                }
                Ok(_) => {}
                Err(_) => u.errors += 1,
            }
        }
        since_check += 1;
        // Avoid a clock syscall (or vDSO read) on every hot metadata result.
        if since_check >= 64 {
            since_check = 0;
            if last.elapsed() >= Duration::from_millis(100) {
                if !report(&u, false) {
                    return;
                }
                last = Instant::now();
            }
        }
        loop {
            let Some(it) = stack.last_mut() else {
                report(&u, true);
                return;
            };
            match it.next() {
                Some(Ok(e)) => {
                    next = Some(e);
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
    let entries = fs::read_dir(root)?;
    // Bounded task and typed-result queues; no per-event JSON maps or path
    // allocations for ordinary leaves. A failed output drops the receivers
    // before joining workers, ensuring blocked senders are released.
    let (tasks, task_rx) = mpsc::sync_channel::<(usize, DirEntry)>(64);
    let queue = Arc::new(Mutex::new(task_rx));
    let (tx, rx) = mpsc::sync_channel::<Event>(128);
    let mut out = io::BufWriter::new(io::stdout().lock());
    std::thread::scope(|scope| {
        scope.spawn(move || {
            for (id, e) in entries.enumerate() {
                let Ok(e) = e else { continue };
                if tasks.send((id, e)).is_err() {
                    break;
                }
            }
        });
        for _ in 0..std::thread::available_parallelism()
            .map(|n| n.get())
            .unwrap_or(1)
            .clamp(1, 8)
        {
            let tx = tx.clone();
            let q = queue.clone();
            let seen = &seen;
            scope.spawn(move || {
                loop {
                    let Ok((id, entry)) = q.lock().unwrap().recv() else {
                        break;
                    };
                    let Ok(kind) = entry.file_type() else {
                        continue;
                    };
                    let dir = kind.is_dir();
                    let name: Arc<str> = Arc::from(entry.file_name().to_string_lossy().as_ref());
                    let mut alive = true;
                    let mut report = |u: &Usage, done| {
                        alive = tx
                            .send(Event {
                                id,
                                name: name.clone(),
                                dir,
                                usage: *u,
                                done,
                            })
                            .is_ok();
                        alive
                    };
                    if dir && !report(&Usage::default(), false) {
                        break;
                    }
                    walk(entry, device, seen, report);
                    if !alive {
                        break;
                    }
                }
            });
        }
        drop(tx);
        drop(queue);
        // Flush an initial row immediately and coalesce subsequent small
        // updates, with a 40ms timeout for sparse streams.
        let result = (|| {
            let mut pending = 0;
            let mut last = Instant::now();
            loop {
                match rx.recv_timeout(Duration::from_millis(40)) {
                    Ok(e) => {
                        e.write(&mut out)?;
                        pending += 1;
                        if pending >= 32
                            || last.elapsed() >= Duration::from_millis(40)
                            || (pending == 1 && e.dir && !e.done)
                        {
                            out.flush()?;
                            pending = 0;
                            last = Instant::now();
                        }
                    }
                    Err(mpsc::RecvTimeoutError::Timeout) => {
                        if pending > 0 {
                            out.flush()?;
                            pending = 0;
                            last = Instant::now();
                        }
                    }
                    Err(mpsc::RecvTimeoutError::Disconnected) => {
                        return out.flush();
                    }
                }
            }
        })();
        drop(rx);
        result
    })
}
