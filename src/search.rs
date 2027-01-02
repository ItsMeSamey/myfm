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

// Match against a cloneable scalar cursor. Only the most recent '*' needs a
// retry point. Keeping it before the next scalar avoids an allocated array
// of every filename's characters, and '*' must take precedence over a
// literal '*' in the candidate (which is a legal Unix filename character).
fn glob_match_units<I: Iterator<Item = char> + Clone>(pattern: &[char], mut text: I) -> bool {
    let mut p = 0;
    let mut star: Option<(usize, I)> = None;
    loop {
        // Collapse consecutive wildcards. A star can consume zero or more
        // scalars, including an actual '*' in a filename.
        while pattern.get(p) == Some(&'*') {
            p += 1;
            if p == pattern.len() {
                return true; // trailing star absorbs the remaining text
            }
            star = Some((p, text.clone()));
        }
        let Some(c) = text.next() else {
            return p == pattern.len();
        };
        if pattern.get(p).is_some_and(|&pat| pat == '?' || pat == c) {
            p += 1;
        } else if let Some((after, retry)) = star.as_mut() {
            if retry.next().is_none() {
                return false;
            }
            p = *after;
            text = retry.clone();
        } else {
            return false;
        }
    }
}

fn glob_match(pattern: &[char], candidate: &str) -> bool {
    if candidate.is_ascii() {
        // Normal filenames need no per-candidate allocation or UTF-8
        // decoding; '?' still matches exactly one scalar.
        glob_match_units(
            pattern,
            candidate
                .bytes()
                .map(|b| char::from(b.to_ascii_lowercase())),
        )
    } else {
        // Preserve string-wide Unicode lowercasing (e.g. final Greek sigma
        // and expanding dotted I), rather than folding individual chars.
        let lowered = candidate.to_lowercase();
        glob_match_units(pattern, lowered.chars())
    }
}

#[derive(Default)]
struct Results {
    scanned: usize,
    read_errors: usize,
    name_errors: usize,
    matched: usize,
    depth_skipped: usize,
    query_limited: bool,
    ranking_limited: bool,
    rows: Vec<(String, bool)>,
}
impl Results {
    fn incomplete(&self) -> bool {
        self.query_limited || self.ranking_limited || self.depth_skipped != 0 ||
            self.read_errors != 0 || self.name_errors != 0
    }
    fn results_limited(&self) -> bool {
        self.matched > self.rows.len()
    }
    fn truncated(&self) -> bool {
        self.query_limited || self.ranking_limited || self.depth_skipped != 0 ||
            self.results_limited()
    }
    fn errors(&self) -> usize {
        self.read_errors + self.name_errors
    }
}
fn scan(root: &Path, query: &str, cancelled: impl Fn() -> bool) -> Option<Results> {
    scan_with_ranker(root, query, cancelled, Ranker::new)
}
fn scan_with_ranker<'q>(
    root: &Path, query: &'q str, cancelled: impl Fn() -> bool,
    make_ranker: impl FnOnce(&'q str) -> Ranker<'q>,
) -> Option<Results> {
    let mut result = Results::default();
    if query.is_empty() {
        return Some(result);
    }
    if query.chars().take(MAX_QUERY + 1).count() > MAX_QUERY {
        result.query_limited = true;
        return Some(result);
    }
    let is_glob = query.contains('*') || query.contains('?');
    let glob: Vec<char> = if is_glob {
        query.to_lowercase().chars().collect()
    } else {
        Vec::new()
    };
    let mut ranker = (!is_glob).then(|| make_ranker(query));
    type Ranked = Reverse<((i32, i64), Reverse<usize>, String, bool)>;
    let mut best: BinaryHeap<Ranked> = BinaryHeap::with_capacity(MAX_RESULTS + 1);
    let mut stack = match fs::read_dir(root) {
        Ok(it) => vec![it],
        Err(_) => {
            result.read_errors = 1;
            return Some(result);
        }
    };
    // Reuse one joined path buffer, rather than allocating entry.path() for
    // every rejected filename. Directory iterators own their opened paths.
    let mut path = root.to_path_buf();
    let match_full_glob = is_glob && query.contains('/');
    // Only an explicitly absolute fuzzy query may inspect the fixed
    // search-root prefix. Ordinary search ranks the path within the root,
    // otherwise an ancestor matching the query makes every child a hit.
    let match_absolute_fuzzy = !is_glob && Path::new(query).is_absolute();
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
            result.read_errors += 1;
            continue;
        };
        result.scanned += 1;
        let Ok(kind) = entry.file_type() else {
            result.read_errors += 1;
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
                    Err(_) => result.read_errors += 1,
                }
            } else {
                result.depth_skipped += 1;
            }
        }
        let (Some(name), Some(full)) = (name.to_str(), path.to_str()) else {
            result.name_errors += 1;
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
            } else if match_full_glob && glob_match(&glob, full) {
                Some((1, 0))
            } else {
                None
            }
        } else if match_absolute_fuzzy {
            ranker.as_mut().unwrap().rank(name, full)
        } else {
            // Borrow the actual path suffix; do not allocate or normalize
            // the result path, and never guess by scoring the root prefix.
            match path.strip_prefix(root).ok().and_then(Path::to_str) {
                Some(relative) => ranker.as_mut().unwrap().rank(name, relative),
                None => {
                    result.name_errors += 1;
                    None
                }
            }
        };
        if let Some(rank) = rank {
            // Count observed matches independently of bounded top-K storage.
            // With an incomplete scan this is only a known lower bound.
            result.matched += 1;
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
    result.ranking_limited = ranker.as_ref().is_some_and(Ranker::truncated);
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
        let results_limited = result.results_limited();
        let incomplete = result.incomplete();
        let truncated = result.truncated();
        let errors = result.errors();
        let rows: Vec<_> = result
            .rows
            .into_iter()
            .map(|(path, dir)| json!({"path":path,"dir":dir}))
            .collect();
        // `indexed` is retained for existing IPC clients, but now means
        // entries visited by this query only, not a retained global index.
        writeln!(out,"{}",json!({
            "id":id,"indexed":result.scanned,"scanned":result.scanned,
            "matched":result.matched,"errors":errors,
            "read_errors":result.read_errors,"name_errors":result.name_errors,
            "depth_skipped":result.depth_skipped,"query_limited":result.query_limited,
            "ranking_limited":result.ranking_limited,"results_limited":results_limited,
            "incomplete":incomplete,"truncated":truncated,"results":rows
        })).map_err(|e|e.to_string())?;
        out.flush().map_err(|e| e.to_string())?;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fuzzy_search_excludes_fixed_root_ancestor_but_keeps_path_queries() {
        let root = tempfile::Builder::new().prefix("needle-root-").tempdir().unwrap();
        let sub = root.path().join("sub");
        let other = root.path().join("other");
        fs::create_dir(&sub).unwrap();
        fs::create_dir(&other).unwrap();
        fs::write(sub.join("needle.txt"), b"").unwrap();
        fs::write(other.join("other.txt"), b"").unwrap();
        std::os::unix::fs::symlink("sub", root.path().join("alias")).unwrap();
        let input = root.path().join(".");
        let only = |query: &str, expected: &Path| {
            let actual = scan(&input, query, || false).unwrap();
            assert_eq!(actual.scanned, 5);
            assert_eq!(actual.matched, 1, "{query}: {:?}", actual.rows);
            assert_eq!(actual.rows.len(), 1);
            assert_eq!(Path::new(&actual.rows[0].0), expected);
            assert!(!actual.rows[0].1 && !actual.incomplete());
        };
        only("needle", &sub.join("needle.txt"));
        only("sub/needle", &sub.join("needle.txt"));
        only(other.join("other.txt").to_str().unwrap(), &other.join("other.txt"));
        // Explicit slash globs retain the original absolute-path fallback.
        only("*sub/needle.txt", &sub.join("needle.txt"));
    }

    #[test]
    fn ranking_budget_reports_only_observed_matches() {
        let root = tempfile::tempdir().unwrap();
        fs::write(root.path().join("a"), b"").unwrap();
        let result = scan_with_ranker(root.path(), "a", || false,
            |query| Ranker::new(query).with_test_budget(1)).unwrap();
        assert_eq!(result.matched, 1);
        assert!(!result.incomplete() && !result.results_limited());
        let result = scan_with_ranker(root.path(), "a", || false,
            |query| Ranker::new(query).with_test_budget(0)).unwrap();
        assert_eq!(result.scanned, 1);
        assert_eq!(result.matched, 0);
        assert!(result.ranking_limited && result.incomplete() && result.truncated());
        assert!(!result.query_limited && result.depth_skipped == 0 && !result.results_limited());
    }

    // Independent dynamic programming oracle. The production implementation
    // keeps a single retry cursor; this intentionally uses the full matrix
    // recurrence so shared implementation mistakes are unlikely.
    fn reference(pattern: &str, text: &str) -> bool {
        let chars: Vec<_> = text.to_lowercase().chars().collect();
        let mut prev = vec![false; chars.len() + 1];
        prev[0] = true;
        for p in pattern.to_lowercase().chars() {
            let mut next = vec![false; chars.len() + 1];
            if p == '*' {
                next[0] = prev[0];
            }
            for j in 1..=chars.len() {
                next[j] = if p == '*' {
                    prev[j] || next[j - 1]
                } else {
                    prev[j - 1] && (p == '?' || p == chars[j - 1])
                };
            }
            prev = next;
        }
        prev[chars.len()]
    }

    fn words(alphabet: &[char], depth: usize) -> Vec<String> {
        let mut out = vec![String::new()];
        let mut level = vec![String::new()];
        for _ in 0..depth {
            level = level
                .iter()
                .flat_map(|prefix| alphabet.iter().map(move |&ch| format!("{prefix}{ch}")))
                .collect();
            out.extend(level.iter().cloned());
        }
        out
    }

    #[test]
    fn glob_matches_independent_oracle_with_literal_star_and_question_in_filenames() {
        let patterns = words(&['a', 'B', '*', '?'], 4);
        let names = words(&['a', 'b', 'A', '*', '?'], 4);
        for pattern in &patterns {
            let lowered: Vec<char> = pattern.to_lowercase().chars().collect();
            for name in &names {
                assert_eq!(
                    glob_match(&lowered, name),
                    reference(pattern, name),
                    "pattern={pattern:?}, candidate={name:?}"
                );
            }
        }
    }

    #[test]
    fn glob_preserves_unicode_lowercase_and_scalar_semantics() {
        for pattern in [
            "?",
            "??",
            "*a",
            "?.txt",
            "*i\u{307}*",
            "*ς",
            "*σ",
            "*/*.txt",
            "日本*",
            "📷?.txt",
            "*.*",
            "*?*?*",
        ] {
            let lowered: Vec<char> = pattern.to_lowercase().chars().collect();
            for name in [
                "İ",
                "Σ",
                "ΟΣ",
                "ΟΣΑ",
                "É.txt",
                "日本語.txt",
                "📷a.txt",
                "x/日本語.txt",
                "AA",
                "*ba",
                "é*a",
                "",
                "a/x.TXT",
            ] {
                assert_eq!(
                    glob_match(&lowered, name),
                    reference(pattern, name),
                    "pattern={pattern:?}, candidate={name:?}"
                );
            }
        }
    }
}
