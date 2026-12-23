use crate::fuzzy::Ranker;
use serde_json::{Value, json};
use std::{
    cmp::Reverse,
    collections::BinaryHeap,
    fs,
    io::{self, BufRead, Write},
    path::Path,
    sync::{
        Arc, Condvar, Mutex,
        atomic::{AtomicU64, Ordering},
    },
};

const MAX_RESULTS: usize = 500;
const MAX_QUERY: usize = 128;
const MAX_DEPTH: usize = 128;

fn glob_match(pattern: &[char], candidate: &str) -> bool {
    // One bounded candidate at a time; no resident filename index.
    let text: Vec<char> = candidate.to_lowercase().chars().collect();
    let (mut p, mut t, mut star, mut retry) = (0, 0, None, 0);
    while t < text.len() {
        if p < pattern.len() && (pattern[p] == '?' || pattern[p] == text[t]) {
            p += 1;
            t += 1;
        } else if p < pattern.len() && pattern[p] == '*' {
            star = Some(p);
            p += 1;
            retry = t;
        } else if let Some(last) = star {
            p = last + 1;
            retry += 1;
            t = retry;
        } else {
            return false;
        }
    }
    while p < pattern.len() && pattern[p] == '*' {
        p += 1;
    }
    p == pattern.len()
}

#[derive(Default)]
struct Results {
    scanned: usize,
    errors: usize,
    truncated: bool,
    rows: Vec<(String, bool)>,
}
fn scan(root: &Path, query: &str, cancelled: impl Fn() -> bool) -> Option<Results> {
    let mut result = Results::default();
    if query.is_empty() {
        return Some(result);
    }
    if query.chars().take(MAX_QUERY + 1).count() > MAX_QUERY {
        result.truncated = true;
        return Some(result);
    }
    let is_glob = query.contains('*') || query.contains('?');
    let glob: Vec<char> = if is_glob {
        query.to_lowercase().chars().collect()
    } else {
        Vec::new()
    };
    let mut ranker = Ranker::new(query);
    type Ranked = Reverse<((i32, i64), Reverse<usize>, String, bool)>;
    let mut best: BinaryHeap<Ranked> = BinaryHeap::with_capacity(MAX_RESULTS + 1);
    let mut stack = match fs::read_dir(root) {
        Ok(it) => vec![it],
        Err(_) => {
            result.errors = 1;
            return Some(result);
        }
    };
    // Reuse one joined path buffer, rather than allocating entry.path() for
    // every rejected filename. Directory iterators own their opened paths.
    let mut path = root.to_path_buf();
    while !stack.is_empty() {
        if cancelled() {
            return None;
        }
        let Some(entry) = stack.last_mut().unwrap().next() else {
            stack.pop();
            if stack.len() == 1 {
                path.clear();
                path.push(root);
            } else if !stack.is_empty() {
                path.pop();
            }
            continue;
        };
        let Ok(entry) = entry else {
            result.errors += 1;
            continue;
        };
        result.scanned += 1;
        let Ok(kind) = entry.file_type() else {
            result.errors += 1;
            continue;
        };
        let name = entry.file_name();
        path.push(&name);
        let mut descend = false;
        if kind.is_dir() {
            // Never follow symlink directories. Keep only a depth-bounded
            // iterator stack instead of a directory/path list.
            if stack.len() < MAX_DEPTH {
                match fs::read_dir(&path) {
                    Ok(it) => {
                        stack.push(it);
                        descend = true;
                    }
                    Err(_) => result.errors += 1,
                }
            } else {
                result.truncated = true;
            }
        }
        let (Some(name), Some(full)) = (name.to_str(), path.to_str()) else {
            result.errors += 1;
            if !descend {
                if stack.len() == 1 {
                    path.clear();
                    path.push(root);
                } else {
                    path.pop();
                }
            }
            continue;
        };
        let rank = if is_glob {
            if glob_match(&glob, name) {
                Some((2, 0))
            } else if query.contains('/') && glob_match(&glob, full) {
                Some((1, 0))
            } else {
                None
            }
        } else {
            ranker.rank(name, full)
        };
        if let Some(rank) = rank {
            // Allocate an owned path only when this entry can reach top K.
            let key = (rank, Reverse(result.scanned));
            if best.len() < MAX_RESULTS {
                best.push(Reverse((rank, key.1, full.to_owned(), kind.is_dir())));
            } else if best.peek().is_some_and(|v| key > (v.0.0, v.0.1)) {
                *best.peek_mut().unwrap() = Reverse((rank, key.1, full.to_owned(), kind.is_dir()));
            }
        }
        if !descend {
            if stack.len() == 1 {
                path.clear();
                path.push(root);
            } else {
                path.pop();
            }
        }
    }
    // The matcher stops scoring when the DP budget is exhausted. Traversal
    // still counts all entries and reports that ranking was truncated.
    if ranker.truncated() {
        result.truncated = true;
    }
    if cancelled() {
        return None;
    }
    result.rows = best
        .into_sorted_vec()
        .into_iter()
        .map(|Reverse((_, _, p, d))| (p, d))
        .collect();
    Some(result)
}

pub fn once(root: &Path, query: &str) -> Result<(), String> {
    let result = scan(root, query, || false).unwrap();
    let mut out = io::BufWriter::new(io::stdout().lock());
    for (path, dir) in result.rows {
        writeln!(out, "{}", json!({"path":path,"dir":dir})).map_err(|e| e.to_string())?;
    }
    out.flush().map_err(|e| e.to_string())
}

#[derive(Default)]
struct Mailbox {
    latest: Option<(u64, u64, String)>,
    closed: bool,
}

pub fn session(root: &Path) -> Result<(), String> {
    let mailbox = Arc::new((Mutex::new(Mailbox::default()), Condvar::new()));
    let generation = Arc::new(AtomicU64::new(0));
    let read_box = mailbox.clone();
    let read_generation = generation.clone();
    std::thread::spawn(move || {
        for line in io::stdin().lock().lines() {
            let Ok(line) = line else {
                break;
            };
            let Ok(msg) = serde_json::from_str::<Value>(&line) else {
                continue;
            };
            let (Some(id), Some(query)) = (msg["id"].as_u64(), msg["q"].as_str()) else {
                continue;
            };
            // Internal generation distinct from caller's ID. Repeated IDs
            // cannot accidentally allow stale work to publish.
            let stamp = read_generation
                .fetch_add(1, Ordering::AcqRel)
                .wrapping_add(1);
            let mut state = read_box.0.lock().unwrap();
            state.latest = Some((stamp, id, query.chars().take(MAX_QUERY + 1).collect()));
            read_box.1.notify_one();
        }
        read_generation.fetch_add(1, Ordering::AcqRel);
        let mut state = read_box.0.lock().unwrap();
        state.closed = true;
        state.latest = None;
        read_box.1.notify_one();
    });
    let mut out = io::BufWriter::new(io::stdout().lock());
    loop {
        let (stamp, id, query) = {
            let state = mailbox.0.lock().unwrap();
            let mut state = mailbox
                .1
                .wait_while(state, |s| !s.closed && s.latest.is_none())
                .unwrap();
            if state.closed {
                return Ok(());
            }
            state.latest.take().unwrap()
        };
        let cancelled = || generation.load(Ordering::Acquire) != stamp;
        let Some(result) = scan(root, &query, cancelled) else {
            continue;
        };
        // Hold the mailbox while verifying publication eligibility. There is
        // only one writer, no unbounded query queue or background scan.
        let state = mailbox.0.lock().unwrap();
        if state.closed || cancelled() {
            continue;
        }
        let rows: Vec<_> = result
            .rows
            .into_iter()
            .map(|(path, dir)| json!({"path":path,"dir":dir}))
            .collect();
        // `indexed` is retained for existing IPC clients, but now means
        // entries visited by this query only, not a retained global index.
        writeln!(out,"{}",json!({"id":id,"indexed":result.scanned,"scanned":result.scanned,"errors":result.errors,"truncated":result.truncated,"results":rows})).map_err(|e|e.to_string())?;
        out.flush().map_err(|e| e.to_string())?;
    }
}
