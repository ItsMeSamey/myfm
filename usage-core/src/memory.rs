//! Cache growth follows actual host/cgroup headroom, not a fixed entry cap.
//! A separate fixed budget exists for deterministic tests and systems where
//! neither the OS nor the platform can report memory availability.
use std::{
    fs,
    path::{Component, Path, PathBuf},
    time::{Duration, Instant},
};

const MIB: usize = 1024 * 1024;
const UNKNOWN_LIMIT: usize = 64 * MIB;
const SAMPLE_INTERVAL: Duration = Duration::from_millis(250);

#[derive(Clone, Copy, Debug)]
pub(super) struct Memory {
    pub(super) available: usize,
    pub(super) capacity: usize,
}
impl Memory {
    fn headroom(self) -> usize {
        // Leave a proportional reserve (including reclaimable system memory)
        // for other apps and bounded scanner/frontend scratch. Small cgroups
        // reserve proportionally rather than requiring an impossible 256 MiB.
        let reserve = (self.capacity / 8).max((self.capacity / 4).min(256 * MIB));
        self.available.saturating_sub(reserve)
    }
    fn constrained(&mut self, limit: usize, current: usize) {
        self.capacity = self.capacity.min(limit);
        self.available = self.available.min(limit.saturating_sub(current));
    }
}
fn parse_meminfo(text: &str) -> Option<Memory> {
    let get = |name: &str| -> Option<usize> {
        let line = text.lines().find_map(|line| line.strip_prefix(name))?;
        let mut words = line.split_whitespace();
        let kib = words.next()?.parse::<usize>().ok()?;
        (words.next()? == "kB").then(|| kib.saturating_mul(1024))
    };
    let capacity = get("MemTotal:")?;
    let available = get("MemAvailable:").or_else(|| get("MemFree:"))?;
    (capacity != 0).then_some(Memory {
        capacity,
        available: available.min(capacity),
    })
}
#[cfg(any(target_os = "linux", target_os = "android"))]
fn sysconf_memory() -> Option<Memory> {
    let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
    let total = unsafe { libc::sysconf(libc::_SC_PHYS_PAGES) };
    let free = unsafe { libc::sysconf(libc::_SC_AVPHYS_PAGES) };
    (page > 0 && total > 0 && free >= 0).then(|| Memory {
        capacity: (page as usize).saturating_mul(total as usize),
        available: (page as usize).saturating_mul(free as usize),
    })
}
#[cfg(not(any(target_os = "linux", target_os = "android")))]
fn sysconf_memory() -> Option<Memory> {
    None
}
fn read_number(path: &Path) -> Option<usize> {
    fs::read_to_string(path).ok()?.trim().parse::<usize>().ok()
}
fn relative_cgroup(member: &str) -> Option<PathBuf> {
    let path = Path::new(member);
    if !path.is_absolute() {
        return None;
    }
    let mut result = PathBuf::new();
    for component in path.components() {
        match component {
            Component::RootDir => {}
            Component::Normal(name) => result.push(name),
            _ => return None,
        }
    }
    Some(result)
}
fn constrain_cgroup(memory: &mut Memory, root: &Path, member: &str, v2: bool) {
    let Some(member) = relative_cgroup(member) else {
        return;
    };
    let mut path = root.join(member);
    loop {
        let current_name = if v2 {
            "memory.current"
        } else {
            "memory.usage_in_bytes"
        };
        if let Some(current) = read_number(&path.join(current_name)) {
            if v2 {
                // A finite high watermark is also real pressure: don't
                // consume a cgroup's throttled allocation reserve.
                for name in ["memory.max", "memory.high"] {
                    if let Some(limit) = read_number(&path.join(name)) {
                        memory.constrained(limit, current);
                    }
                }
            } else if let Some(limit) = read_number(&path.join("memory.limit_in_bytes")) {
                memory.constrained(limit, current);
            }
        }
        if path == root || !path.pop() {
            break;
        }
    }
}
fn sample() -> Option<Memory> {
    let mut memory = fs::read_to_string("/proc/meminfo")
        .ok()
        .and_then(|text| parse_meminfo(&text))
        .or_else(sysconf_memory)?;
    if let Ok(groups) = fs::read_to_string("/proc/self/cgroup") {
        for line in groups.lines() {
            let mut fields = line.splitn(3, ':');
            let (Some(id), Some(controllers), Some(member)) =
                (fields.next(), fields.next(), fields.next())
            else {
                continue;
            };
            if id == "0" && controllers.is_empty() {
                constrain_cgroup(&mut memory, Path::new("/sys/fs/cgroup"), member, true);
            } else if controllers.split(',').any(|c| c == "memory") {
                for root in ["/sys/fs/cgroup/memory", "/dev/memcg"] {
                    constrain_cgroup(&mut memory, Path::new(root), member, false);
                }
            }
        }
    }
    Some(memory)
}

fn allowance(snapshot: Option<Memory>, current: usize, slack: usize) -> usize {
    snapshot.map_or_else(
        || UNKNOWN_LIMIT.saturating_sub(current),
        |m| m.headroom().saturating_sub(slack),
    )
}

pub(super) struct Budget {
    fixed: Option<usize>,
    remaining: usize,
    sampled: Option<Instant>,
    #[cfg(test)]
    synthetic: Option<Memory>,
}
impl Budget {
    pub(super) fn adaptive() -> Self {
        Self {
            fixed: None,
            remaining: 0,
            sampled: None,
            #[cfg(test)]
            synthetic: None,
        }
    }
    #[cfg(test)]
    pub(super) fn fixed(limit: usize) -> Self {
        Self {
            fixed: Some(limit),
            ..Self::adaptive()
        }
    }
    #[cfg(test)]
    pub(super) fn synthetic(memory: Memory) -> Self {
        Self {
            synthetic: Some(memory),
            ..Self::adaptive()
        }
    }
    pub(super) fn fresh(&self) -> Self {
        Self {
            fixed: self.fixed,
            #[cfg(test)]
            synthetic: self.synthetic,
            ..Self::adaptive()
        }
    }
    pub(super) fn admit(&mut self, current: usize, growth: usize, slack: usize) -> bool {
        if let Some(limit) = self.fixed {
            return current.saturating_add(growth) <= limit;
        }
        if growth == 0 {
            return true;
        }
        if self.sampled.is_none_or(|t| t.elapsed() >= SAMPLE_INTERVAL) || self.remaining < growth {
            #[cfg(test)]
            let snapshot = self.synthetic.or_else(sample);
            #[cfg(not(test))]
            let snapshot = sample();
            self.remaining = allowance(snapshot, current, slack);
            self.sampled = Some(Instant::now());
        }
        if growth > self.remaining {
            return false;
        }
        self.remaining -= growth;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn headroom_follows_os_and_stricter_cgroup_without_entry_limit() {
        let mut m = parse_meminfo("MemTotal: 8192000 kB\nMemAvailable: 4096000 kB\n").unwrap();
        assert!(m.headroom() > 64 * MIB);
        m.constrained(1024 * MIB, 700 * MIB);
        assert_eq!(m.headroom(), 68 * MIB);
        m.constrained(512 * MIB, 500 * MIB);
        assert_eq!(m.headroom(), 0);
    }
    #[test]
    fn unknown_host_fallback_and_resident_slack_are_conservative() {
        assert_eq!(allowance(None, 60 * MIB, 0), 4 * MIB);
        assert_eq!(allowance(None, 65 * MIB, 0), 0);
        assert_eq!(
            allowance(
                Some(Memory {
                    available: 1024 * MIB,
                    capacity: 2048 * MIB
                }),
                65 * MIB,
                128 * MIB
            ),
            640 * MIB
        );
        assert!(parse_meminfo("MemTotal: nonsense kB\nMemAvailable: 10 kB").is_none());
        assert!(relative_cgroup("/a/../b").is_none());
        assert_eq!(relative_cgroup("/a/b"), Some(PathBuf::from("a/b")));
    }
    #[test]
    fn fixed_and_adaptive_admission_are_separate() {
        let mut fixed = Budget::fixed(64 * MIB);
        assert!(!fixed.admit(63 * MIB, 2 * MIB, 0));
        let mut live = Budget::synthetic(Memory {
            available: 1024 * MIB,
            capacity: 2048 * MIB,
        });
        assert!(live.admit(64 * MIB, 256 * MIB, 0));
        let mut low = Budget::synthetic(Memory {
            available: 128 * MIB,
            capacity: 2048 * MIB,
        });
        assert!(!low.admit(64 * MIB, 1024, 0));
    }
}
