use fuzzy_matcher::{FuzzyMatcher, skim::SkimMatcherV2};
use serde_json::{Value, json};
use std::{
    cmp::Reverse,
    collections::BinaryHeap,
    fs,
    io::{self, BufRead, Write},
    path::Path,
    sync::{Arc, Mutex, atomic::{AtomicU64, Ordering}, mpsc},
    thread,
};

const MAX_INDEX: usize = 1_000_000;
const MAX_RESULTS: usize = 500;

// Greedy glob matcher: linear in the candidate length, including Unicode names.
fn glob_match(pattern: &[char], text: &str) -> bool {
    let candidate: Vec<char> = text.to_lowercase().chars().collect();
    let (mut p, mut t, mut star, mut retry) = (0, 0, None, 0);
    while t < candidate.len() {
        if p < pattern.len() && (pattern[p] == '?' || pattern[p] == candidate[t]) {
            p += 1;
            t += 1;
        } else if p < pattern.len() && pattern[p] == '*' {
            star = Some(p);
            p += 1;
            retry = t;
        } else if let Some(last_star) = star {
            p = last_star + 1;
            retry += 1;
            t = retry;
        } else {
            return false;
        }
    }
    while p < pattern.len() && pattern[p] == '*' { p += 1; }
    p == pattern.len()
}

enum Event {
    Indexed(Arc<Vec<(String, bool)>>, bool),
    Query(u64, String),
}

fn index(root: &Path) -> (Arc<Vec<(String, bool)>>, bool) {
    let mut rows = Vec::new();
    let mut stack = vec![root.to_path_buf()];
    let mut truncated = false;
    'walk: while let Some(dir) = stack.pop() {
        let Ok(iter) = fs::read_dir(dir) else { continue };
        for entry in iter.flatten() {
            if rows.len() == MAX_INDEX {
                truncated = true;
                break 'walk;
            }
            let Ok(kind) = entry.file_type() else { continue };
            let path = entry.path();
            if kind.is_dir() { stack.push(path.clone()); }
            rows.push((path.to_string_lossy().into_owned(), kind.is_dir()));
        }
    }
    (Arc::new(rows), truncated)
}

fn send_results(
    rows: Arc<Vec<(String, bool)>>, id: u64, query: String,
    generation: Arc<AtomicU64>, output: Arc<Mutex<io::Stdout>>,
    truncated: bool,
) {
    {
        let matcher = SkimMatcherV2::default().smart_case();
        let is_glob = query.contains('*') || query.contains('?');
        let glob: Vec<char> = if is_glob { query.to_lowercase().chars().collect() } else { Vec::new() };
        let chars: Vec<char> = query.chars().collect();
        let sensitive = query.bytes().any(|b| b.is_ascii_uppercase());
        let score = |text: &str| {
            let mut i = 0;
            for c in text.chars() {
                if i == chars.len() { break }
                if if sensitive { c == chars[i] } else { c.eq_ignore_ascii_case(&chars[i]) } { i += 1; }
            }
            if i == chars.len() { matcher.fuzzy_match(text, &query) } else { None }
        };
        let mut best = BinaryHeap::with_capacity(MAX_RESULTS + 1);
        for (i, (path, _dir)) in rows.iter().enumerate() {
            if i % 1024 == 0 && generation.load(Ordering::Relaxed) != id { return }
            let name = path.rsplit('/').next().unwrap_or(path);
            let rank = if is_glob {
                if glob_match(&glob,name) { Some((2,0)) }
                else if query.contains('/') && glob_match(&glob,path) { Some((1,0)) }
                else { None }
            } else {
                score(name).map(|s| (2,s)).or_else(|| score(path).map(|s| (1,s)))
            };
            if let Some(rank) = rank {
                best.push(Reverse((rank, Reverse(i))));
                if best.len() > MAX_RESULTS { best.pop(); }
            }
        }
        if generation.load(Ordering::Acquire) != id { return }
        let results: Vec<Value> = best.into_sorted_vec().into_iter().map(|Reverse((_, Reverse(i)))| {
            json!({"path":rows[i].0,"dir":rows[i].1})
        }).collect();
        let result = json!({"id":id,"indexed":rows.len(),"truncated":truncated,"results":results});
        if generation.load(Ordering::Acquire) != id { return }
        if let Ok(mut out) = output.lock() {
            if generation.load(Ordering::Acquire) == id {
                let _ = writeln!(out, "{result}");
                let _ = out.flush();
            }
        }
    }
}

pub fn session(root: &Path) -> Result<(), String> {
    let (tx, rx) = mpsc::channel();
    let reader_tx = tx.clone();
    thread::spawn(move || {
        for line in io::stdin().lock().lines() {
            let Ok(line) = line else { break };
            let Ok(msg) = serde_json::from_str::<Value>(&line) else { continue };
            let (Some(id), Some(query)) = (msg["id"].as_u64(), msg["q"].as_str()) else { continue };
            if reader_tx.send(Event::Query(id, query.to_owned())).is_err() { break }
        }
    });
    let path = root.to_path_buf();
    thread::spawn(move || {
        let (rows, truncated) = index(&path);
        let _ = tx.send(Event::Indexed(rows, truncated));
    });
    let generation = Arc::new(AtomicU64::new(0));
    let output = Arc::new(Mutex::new(io::stdout()));
    let (work_tx, work_rx) = mpsc::channel::<(Arc<Vec<(String, bool)>>,u64,String,bool)>();
    let work_generation = generation.clone();
    let work_output = output.clone();
    thread::spawn(move || {
        while let Ok(mut work) = work_rx.recv() {
            // Keep only the newest query when a user types faster than matching completes.
            while let Ok(next) = work_rx.try_recv() { work = next; }
            send_results(work.0, work.1, work.2, work_generation.clone(), work_output.clone(), work.3);
        }
    });
    let mut index = None;
    let mut current = None;
    let mut truncated = false;
    while let Ok(event) = rx.recv() {
        match event {
            Event::Indexed(rows, was_truncated) => {
                truncated = was_truncated;
                if let Ok(mut out) = output.lock() {
                    let _ = writeln!(out, "{}",json!({"indexed":rows.len(),"truncated":truncated}));
                    let _ = out.flush();
                }
                index = Some(rows);
            }
            Event::Query(id, query) => {
                generation.store(id, Ordering::Release);
                current = Some((id, query));
            }
        }
        if let (Some(rows), Some((id, query))) = (&index, &current) {
            if !query.is_empty() {
                let _ = work_tx.send((rows.clone(), *id, query.clone(), truncated));
            }
            current = None;
        }
    }
    Ok(())
}
