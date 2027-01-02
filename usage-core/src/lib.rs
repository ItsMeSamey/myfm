//! One RAM-only usage tree, owned by a single scheduler. Workers enumerate
//! directory chunks; a path has one cursor regardless of subscribers.
//! No global hardlink attribution: bytes are deduplicated within each view.
use serde_json::{Value, json};
use std::{
    collections::{BTreeMap, HashMap, HashSet, VecDeque},
    ffi::{OsStr, OsString},
    fs::{self, Metadata},
    io::{self, BufRead, Write},
    os::{
        fd::{AsFd, BorrowedFd},
        unix::{
            ffi::{OsStrExt, OsStringExt},
            fs::MetadataExt,
        },
    },
    path::{Component, Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
        mpsc,
    },
    time::{Duration, Instant},
};

#[cfg(target_os = "linux")]
use std::{
    ffi::CString,
    fs::{File, ReadDir},
    os::fd::{AsRawFd, FromRawFd, OwnedFd},
};
#[cfg(target_os = "linux")]
type DirectoryCursor = ReadDir;
#[cfg(target_os = "linux")]
type Wake = OwnedFd;
#[cfg(not(target_os = "linux"))]
mod portable;
#[cfg(not(target_os = "linux"))]
use portable::{DirectoryCursor, Wake, create_wake, drain_wake, open_directory, signal_wake};

mod memory;
use memory::Budget;

mod leaf;
pub use leaf::{LeafRoot, RootInspection, inspect_leaf_root, inspect_root};

type Id = u32;
const NONE: Id = u32::MAX;
#[cfg(test)]
const MAX_CACHE: usize = 64 * 1024 * 1024;
const MAX_SUBS: usize = 64;
const CHUNK: usize = 256;
const PROTOCOL: u64 = 1;
const ROW_BATCH: usize = 256;
const MAX_CURSORS: usize = 32;
// Pressure reclamation needs only a bounded oldest-work batch; allocating
// a candidate for every cached directory when room() has already failed
// can exhaust the very RAM that reclamation is trying to free.
const RECLAIM_BATCH: usize = 64;
struct ReclaimCandidates {
    rows: [(u64, Id); RECLAIM_BATCH],
    len: usize,
}
impl ReclaimCandidates {
    fn new() -> Self { Self { rows: [(0, NONE); RECLAIM_BATCH], len: 0 } }
    fn insert(&mut self, candidate: (u64, Id)) {
        let pos = self.rows[..self.len].partition_point(|row| *row < candidate);
        if pos == RECLAIM_BATCH { return; }
        let end = self.len.min(RECLAIM_BATCH - 1);
        self.rows.copy_within(pos..end, pos + 1);
        self.rows[pos] = candidate;
        self.len = (self.len + 1).min(RECLAIM_BATCH);
    }
    fn iter(&self) -> impl Iterator<Item = (u64, Id)> + '_ {
        self.rows[..self.len].iter().copied()
    }
}

const DIR: u16 = 1;
const LINK: u16 = 2;
const FULL_KEY: u16 = 4;
const WIDE_INODE: u16 = 256;
// A retained cache identity not observed in this incomplete parent listing.
// The edge contributes no totals until observed again; explicit views of
// that node remain independent. No extra bytes in the packed 36-byte Node.
const UNOBSERVED: u16 = 512;
const DEAD: u16 = 8;
const SEEN: u16 = 16;
const CYCLE: u16 = 32;
const CHANGED: u16 = 64;
const NOTREG: u16 = 128;
const EXPORT_CHUNK: usize = 32 * 1024;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
struct Key {
    dev: u64,
    ino: u64,
}
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Totals {
    allocated: u64,
    apparent: u64,
    items: u32,
    errors: u32,
    pending: u32,
    links: u32,
}
impl Totals {
    fn replace(&mut self, old: Self, new: Self) {
        macro_rules! f { ($($field:ident),+) => { $(self.$field=self.$field.saturating_sub(old.$field).saturating_add(new.$field);)+ }; }
        f!(allocated, apparent, items, errors, pending, links);
    }
}
#[derive(Clone,Copy,Debug,PartialEq,Eq)]
enum HardlinkAllocation{Seen,Depth}
struct HardlinkFrame{id:Id,next:usize}
struct HardlinkScratch{
    seen:HashSet<Key>,
    frames:Vec<HardlinkFrame>,
    sealed:bool,
    #[cfg(test)] fail:Option<HardlinkAllocation>,
}
impl HardlinkScratch{
    fn new()->Self{Self{seen:HashSet::new(),frames:Vec::new(),sealed:false,#[cfg(test)]fail:None}}
    fn growth(&self,_kind:HardlinkAllocation)->io::Result<usize>{
        if self.sealed{return Err(io::Error::other("Usage hardlink projection changed after preflight"))}
        #[cfg(test)] if self.fail==Some(_kind){return Ok(usize::MAX)}
        Ok(1)
    }
    fn insert(&mut self,key:Key)->io::Result<bool>{
        if self.seen.len()==self.seen.capacity(){
            if self.seen.contains(&key){return Ok(false)}
            let extra=self.growth(HardlinkAllocation::Seen)?;
            self.seen.try_reserve(extra).map_err(|_|io::Error::other("Usage hardlink identity allocation failed; scanner retired"))?;
        }
        Ok(self.seen.insert(key))
    }
    fn push(&mut self,id:Id,next:usize)->io::Result<()>{
        if self.frames.len()==self.frames.capacity(){
            let extra=self.growth(HardlinkAllocation::Depth)?;
            self.frames.try_reserve(extra).or_else(|_|self.frames.try_reserve_exact(extra))
                .map_err(|_|io::Error::other("Usage hardlink depth allocation failed; scanner retired"))?;
        }
        self.frames.push(HardlinkFrame{id,next});
        Ok(())
    }
    fn seal(&mut self){
        // Both containers retain proved sufficient capacity. The exact
        // immutable same-view traversal can now run with no growth.
        self.seen.clear();self.frames.clear();self.sealed=true;
    }
}
// Membership changes can leave a directory's blocks/length unchanged.
// Keep exact seconds and subsecond values, including ctime so restoring the
// mtime does not fool a future explicit subscription.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Membership {
    mtime: i64,
    ctime: i64,
    mtime_ns: u32,
    ctime_ns: u32,
}
#[derive(Clone, Copy, Debug, Default)]
struct Meta {
    key: Key,
    bytes: u64,
    apparent: u64,
    dir: bool,
    link: bool,
    notreg: bool,
    membership: Membership,
}
impl Meta {
    fn from(m: Metadata) -> Self {
        Self {
            key: Key {
                dev: m.dev(),
                ino: m.ino(),
            },
            bytes: m.blocks().saturating_mul(512),
            apparent: m.len(),
            dir: m.is_dir(),
            link: !m.is_dir() && m.nlink() > 1,
            notreg: !m.is_dir() && !m.is_file(),
            membership: if m.is_dir() {
                Membership {
                    mtime: m.mtime(),
                    ctime: m.ctime(),
                    mtime_ns: m.mtime_nsec() as u32,
                    ctime_ns: m.ctime_nsec() as u32,
                }
            } else {
                Membership::default()
            },
        }
    }
}
// Exact u64 storage at four-byte alignment, with ordinary safe loads.
// The arena's 32-bit indices and flags no longer leave four unused bytes
// at the end of every file node. No packed or unaligned references.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
struct SizeParts {
    lo: u32,
    hi: u32,
}
impl SizeParts {
    const fn new(value: u64) -> Self {
        Self { lo: value as u32, hi: (value >> 32) as u32 }
    }
    const fn get(self) -> u64 {
        (self.hi as u64) << 32 | self.lo as u64
    }
}
#[derive(Clone, Copy, Debug)]
#[repr(C)]
struct Node {
    parent: Id,
    name: u32,
    name_len: u16,
    flags: u16,
    aux: Id,
    serial: u32,
    allocated: SizeParts,
    apparent: SizeParts,
}
// The representation is deliberately exact on Linux and Android, no
// architecture-specific packing or truncation of filesystem sizes.
const _: () = assert!(std::mem::size_of::<Node>() == 36);
impl Node {
    fn dir(self) -> bool {
        self.flags & DIR != 0
    }
    fn link(self) -> bool {
        self.flags & LINK != 0
    }
    fn live(self) -> bool {
        self.flags & DEAD == 0
    }
    fn own(self) -> Totals {
        Totals {
            allocated: if self.link() { 0 } else { self.allocated.get() },
            apparent: if self.link() { 0 } else { self.apparent.get() },
            items: 1,
            links: u32::from(self.link()),
            ..Totals::default()
        }
    }
    fn token(self, id: Id) -> u64 {
        (u64::from(self.serial) << 32) | u64::from(id)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Listing {
    Unknown,
    Reading,
    Done,
    Error,
}
// Only a reading directory needs a cursor, sorted-prefix bookkeeping,
// mutation overrides and extras. Completed/cold directories retain just
// their metadata, child IDs and aggregate totals, not empty Vec/HashSet headers.
#[derive(Default)]
struct ListingWork {
    cursor: Option<DirectoryCursor>,
    prior: usize,
    extras: Vec<Id>,
    overrides: Option<HashSet<Vec<u8>>>,
    override_bytes: usize,
}
impl ListingWork {
    fn heap_bytes(&self) -> usize {
        // HashSet's reported capacity is usable buckets, not raw backing
        // slots; 32 bytes per Vec<u8> key slot conservatively includes its
        // control bytes/load factor. Name storage is counted separately.
        std::mem::size_of::<Self>()
            .saturating_add(self.extras.capacity() * std::mem::size_of::<Id>())
            .saturating_add(self.overrides.as_ref().map_or(0, |s| s.capacity() * 32))
            .saturating_add(self.override_bytes)
            // A libc directory stream has its own bounded read buffer.
            .saturating_add(usize::from(self.cursor.is_some()) * 32 * 1024)
    }
    fn slack_bytes(&self) -> usize {
        (self.extras.capacity() - self.extras.len()) * std::mem::size_of::<Id>()
    }
}
struct Directory {
    key: Key,
    children: Vec<Id>,
    same: Totals,
    // Ordinary directories need only one summary. A second one exists
    // only along paths with a cross-device child.
    all: Option<Box<Totals>>,
    rev: u64,
    state: Listing,
    // Stamp from opening the most recent listing, never guessed from an
    // unrelated metadata observation or from a targeted mutation.
    listed_membership: Membership,
    errors: u32,
    generation: u64,
    last_used: u64,
    queued: bool,
    inflight: bool,
    work: Option<Box<ListingWork>>,
}
impl Directory {
    fn new(key: Key, own: Totals, cycle: bool, rev: u64) -> Self {
        let mut total = own;
        total.pending = u32::from(!cycle);
        total.errors = u32::from(cycle);
        Self {
            key,
            children: Vec::new(),
            same: total,
            all: None,
            rev,
            state: if cycle {
                Listing::Error
            } else {
                Listing::Unknown
            },
            listed_membership: Membership::default(),
            errors: u32::from(cycle),
            generation: 1,
            last_used: 0,
            queued: false,
            inflight: false,
            work: None,
        }
    }
    fn heap_bytes(&self) -> usize {
        (self.children.capacity() * std::mem::size_of::<Id>())
            .saturating_add(usize::from(self.all.is_some()) * std::mem::size_of::<Totals>())
            .saturating_add(self.work.as_deref().map_or(0, ListingWork::heap_bytes))
    }
    fn slack_bytes(&self) -> usize {
        ((self.children.capacity() - self.children.len()) * std::mem::size_of::<Id>())
            .saturating_add(self.work.as_deref().map_or(0, ListingWork::slack_bytes))
    }
    fn all(&self) -> Totals {
        self.all.as_deref().copied().unwrap_or(self.same)
    }
    fn pair(&self) -> (Totals, Totals) {
        (self.same, self.all())
    }
    fn set_pair(&mut self, same: Totals, all: Totals) {
        self.same = same;
        if same == all {
            self.all = None;
        } else if let Some(existing) = self.all.as_mut() {
            **existing = all;
        } else {
            self.all = Some(Box::new(all));
        }
    }
    fn listing_totals(&self) -> Totals {
        Totals {
            pending: u32::from(matches!(self.state, Listing::Unknown | Listing::Reading)),
            errors: self.errors,
            ..Totals::default()
        }
    }
}
#[derive(Clone,Copy,Debug,PartialEq,Eq)]
enum RetirementIndex { Node, Name, Directory, Key, WideInode }
fn reserve_retirement_index<T>(entries:&mut Vec<T>, additional:usize)->bool {
    // Geometric growth normally, exact single-slot growth if headroom is
    // genuinely too tight. Both are fallible; no artificial entry ceiling.
    if additional==1 && entries.len()<entries.capacity(){return true;}
    entries.try_reserve(additional).or_else(|_|entries.try_reserve_exact(additional)).is_ok()
}
struct Arena {
    nodes: Vec<Node>,
    free: Vec<Id>,
    dirs: Vec<Option<Directory>>,
    free_dirs: Vec<Id>,
    keys: Vec<Key>,
    free_keys: Vec<Id>,
    wide_inodes: Vec<u64>,
    free_wide_inodes: Vec<Id>,
    names: Vec<u8>,
    free_names: [Vec<u32>; 256],
    rev: u64,
    serial: u32,
    root: Option<Id>,
    budget: Budget,
    directory_bytes: usize,
    directory_slack: usize,
    changed: Vec<u64>,
    batch: Option<Id>,
    retirement_failed: bool,
    change_fault: Option<&'static str>,
    #[cfg(test)]
    fail_change_reserve: bool,
    #[cfg(test)]
    hardlink_fail_allocation:Option<HardlinkAllocation>,
    #[cfg(test)]
    retirement_fail_index: Option<RetirementIndex>,
}
impl Arena {
    fn new(budget: Budget) -> Self {
        Self {
            nodes: Vec::new(),
            free: Vec::new(),
            dirs: Vec::new(),
            free_dirs: Vec::new(),
            keys: Vec::new(),
            free_keys: Vec::new(),
            wide_inodes: Vec::new(),
            free_wide_inodes: Vec::new(),
            names: Vec::new(),
            free_names: std::array::from_fn(|_| Vec::new()),
            rev: 0,
            serial: 0,
            root: None,
            budget,
            directory_bytes: 0,
            directory_slack: 0,
            changed: Vec::new(),
            batch: None,
            retirement_failed: false,
            change_fault: None,
            #[cfg(test)]
            fail_change_reserve: false,
            #[cfg(test)]
            hardlink_fail_allocation:None,
            #[cfg(test)]
            retirement_fail_index: None,
        }
    }
    fn check_retirement(&self) -> io::Result<()> {
        if let Some(cause) = self.change_fault { return Err(io::Error::other(cause)); }
        if self.retirement_failed { Err(io::Error::other("Invalid usage subtree; scanner cache retired")) } else { Ok(()) }
    }
    fn failed_retirement(&mut self) -> io::Error {
        self.retirement_failed = true;
        io::Error::other("Invalid usage subtree; scanner cache retired")
    }
    fn tick(&mut self) -> u64 {
        self.rev = self.rev.wrapping_add(1).max(1);
        self.rev
    }
    fn node(&self, id: Id) -> Node {
        self.nodes[id as usize]
    }
    fn live(&self, token: u64) -> Option<Id> {
        let id = token as Id;
        self.nodes
            .get(id as usize)
            .filter(|n| n.live() && n.token(id) == token)
            .map(|_| id)
    }
    fn token(&self, id: Id) -> u64 {
        self.node(id).token(id)
    }
    fn directory(&self, id: Id) -> &Directory {
        self.dirs[self.node(id).aux as usize].as_ref().unwrap()
    }
    fn directory_mut(&mut self, id: Id) -> &mut Directory {
        let aux = self.node(id).aux;
        self.dirs[aux as usize].as_mut().unwrap()
    }
    // Maintain the actual nested allocation accounting incrementally. Only
    // allocation-changing operations use this helper; no whole-tree scan per file.
    fn edit_directory<R>(&mut self, id: Id, edit: impl FnOnce(&mut Directory) -> R) -> R {
        let aux = self.node(id).aux as usize;
        let directory = self.dirs[aux].as_mut().unwrap();
        let before = directory.heap_bytes();
        let slack = directory.slack_bytes();
        let result = edit(directory);
        self.directory_bytes = self.directory_bytes.saturating_sub(before).saturating_add(directory.heap_bytes());
        self.directory_slack = self.directory_slack.saturating_sub(slack).saturating_add(directory.slack_bytes());
        result
    }
    fn take_children(&mut self, id: Id) -> Vec<Id> {
        self.edit_directory(id, |d| std::mem::take(&mut d.children))
    }
    fn put_children(&mut self, id: Id, children: Vec<Id>) {
        self.edit_directory(id, |d| d.children = children);
    }
    fn touch(&mut self, id: Id) {
        let now = self.tick();
        self.directory_mut(id).last_used = now;
    }
    fn name(&self, id: Id) -> &[u8] {
        let n = self.node(id);
        &self.names[n.name as usize..n.name as usize + n.name_len as usize]
    }
    fn key(&self, id: Id) -> Key {
        let n = self.node(id);
        if n.dir() {
            self.directory(id).key
        } else if n.flags & FULL_KEY != 0 {
            self.keys[n.aux as usize]
        } else {
            Key {
                dev: self.directory(n.parent).key.dev,
                ino: if n.flags & WIDE_INODE != 0 { self.wide_inodes[n.aux as usize] }
                     else { u64::from(n.aux) },
            }
        }
    }
    fn totals(&self, id: Id) -> (Totals, Totals) {
        let n = self.node(id);
        if n.dir() {
            let d = self.directory(id);
            d.pair()
        } else {
            let t = n.own();
            (t, t)
        }
    }
    // Capacity bytes, not an arbitrary multiplier on every entry. The
    // nested directory counters include actual vectors, optional boxes,
    // mutation names and conservative allocator/control/cursor overhead.
    fn estimate(&self) -> usize {
        fn cap<T>(v: &Vec<T>) -> usize { v.capacity().saturating_mul(std::mem::size_of::<T>()) }
        std::mem::size_of::<Self>()
            .saturating_add(cap(&self.nodes)).saturating_add(cap(&self.free))
            .saturating_add(cap(&self.dirs)).saturating_add(cap(&self.free_dirs))
            .saturating_add(cap(&self.keys)).saturating_add(cap(&self.free_keys))
            .saturating_add(cap(&self.wide_inodes)).saturating_add(cap(&self.free_wide_inodes))
            .saturating_add(cap(&self.names)).saturating_add(cap(&self.changed))
            .saturating_add(self.free_names.iter().map(cap).sum::<usize>())
            .saturating_add(self.directory_bytes)
    }
    fn slack(&self) -> usize {
        fn spare<T>(v: &Vec<T>) -> usize {
            (v.capacity() - v.len()).saturating_mul(std::mem::size_of::<T>())
        }
        spare(&self.nodes).saturating_add(spare(&self.free))
            .saturating_add(spare(&self.dirs)).saturating_add(spare(&self.free_dirs))
            .saturating_add(spare(&self.keys)).saturating_add(spare(&self.free_keys))
            .saturating_add(spare(&self.wide_inodes)).saturating_add(spare(&self.free_wide_inodes))
            .saturating_add(spare(&self.names)).saturating_add(spare(&self.changed))
            .saturating_add(self.free_names.iter().map(spare).sum::<usize>())
            .saturating_add(self.directory_slack)
    }
    // Walk exactly the ancestors that change() can notify. The current
    // listing batch stops before its parent, so ordinary file insertion
    // in a scan needs only a single token, independent of path depth.
    // The bound is the live arena's actual slots, not an arbitrary depth.
    fn dirty_slots(&self, mut id: Id) -> Result<usize, &'static str> {
        const INVALID: &str = "Invalid usage notification ancestor chain; scanner cache retired";
        let mut slots=0usize;
        let mut remaining=self.nodes.len();
        loop {
            remaining=remaining.checked_sub(1).ok_or(INVALID)?;
            let n=self.nodes.get(id as usize).filter(|n| n.live()).ok_or(INVALID)?;
            if n.flags & CHANGED == 0 { slots=slots.checked_add(1).ok_or(INVALID)?; }
            let parent=n.parent;
            if parent==NONE || n.flags & UNOBSERVED != 0 || self.batch==Some(parent) { return Ok(slots); }
            if !self.nodes.get(parent as usize).is_some_and(|p| p.live() && p.dir()) { return Err(INVALID); }
            id=parent;
        }
    }
    fn new_dirty_slots(&self, parent: Id, replaced: Option<Id>) -> Result<usize, &'static str> {
        // A new token always needs a slot. A replacement's old token
        // needs one only if it has not already been recorded this cycle.
        // The ancestor chain is shared, not two full chains.
        let retired=match replaced{
            None=>0usize,
            Some(id)=>{
                let old=self.nodes.get(id as usize).filter(|n|n.live()&&n.parent==parent)
                    .ok_or("Invalid usage replacement notification owner; scanner cache retired")?;
                usize::from(old.flags&CHANGED==0)
            }
        };
        let own=1usize.checked_add(retired).ok_or("Usage notification address space exhausted")?;
        let ancestors=if parent==NONE || self.batch==Some(parent) {0}else{self.dirty_slots(parent)?};
        own.checked_add(ancestors).ok_or("Usage notification address space exhausted")
    }
    fn reserve_dirty(&mut self, id: Id) -> bool {
        if self.change_fault.is_some() || self.retirement_failed { return false; }
        let need=match self.dirty_slots(id) {
            Ok(n)=>n,
            Err(cause)=>{self.change_fault=Some(cause);return false;}
        };
        let shortfall=need.saturating_sub(self.changed.capacity()-self.changed.len());
        if shortfall==0 {return true}
        let bytes=match shortfall.checked_mul(std::mem::size_of::<u64>()){
            Some(n)=>n,None=>{self.change_fault=Some("Usage notification address space exhausted; scanner cache retired");return false;}
        };
        let current=self.estimate();let slack=self.slack();
        if !self.budget.admit(current,bytes,slack) {
            self.change_fault=Some("Usage notification cache cannot grow with available memory; scanner cache retired");return false;
        }
        // Only actual additional capacity is reserved; no fixed 257-token
        // minimum. Inject a real checked capacity overflow in tests only.
        let additional=need;
        #[cfg(test)] let additional=if self.fail_change_reserve {usize::MAX}else{additional};
        if self.changed.try_reserve_exact(additional).is_err(){
            self.change_fault=Some("Usage notification allocation failed; scanner cache retired");return false;
        }
        true
    }
    fn room(&mut self, parent: Id, name: &[u8], dir: bool, full_key: bool, wide: bool, replaced: Option<Id>) -> io::Result<()> {
        let add_child=replaced.is_none();
        if name.len() > 255 {
            return Err(io::Error::other("directory entry name too long"));
        }
        let new_name = self.free_names[name.len()].is_empty();
        if (new_name && self.names.len().checked_add(name.len()).is_none_or(|end| end > u32::MAX as usize))
            || (self.free.is_empty() && self.nodes.len() >= NONE as usize)
            || (dir && self.free_dirs.is_empty() && self.dirs.len() >= NONE as usize)
            || (full_key && self.free_keys.is_empty() && self.keys.len() >= NONE as usize)
            || (wide && self.free_wide_inodes.is_empty() && self.wide_inodes.len() >= NONE as usize) {
            return Err(io::Error::other("usage cache address space exhausted"));
        }
        let grow_n = self.free.is_empty() && self.nodes.len() == self.nodes.capacity();
        let grow_d = dir && self.free_dirs.is_empty() && self.dirs.len() == self.dirs.capacity();
        let grow_k = full_key && self.free_keys.is_empty() && self.keys.len() == self.keys.capacity();
        let grow_w = wide && self.free_wide_inodes.is_empty() && self.wide_inodes.len() == self.wide_inodes.capacity();
        let grow_s = new_name && self.names.capacity() - self.names.len() < name.len();
        let child_cap = (parent != NONE).then(|| self.directory(parent).children.capacity()).unwrap_or(0);
        let grow_c = add_child && parent != NONE && self.directory(parent).children.len() == child_cap;
        let needed = match self.new_dirty_slots(parent,replaced) {
            Ok(n)=>n,
            Err(cause)=>{self.change_fault=Some(cause);return Err(io::Error::other(cause));}
        };
        let changed_shortfall=needed.saturating_sub(self.changed.capacity()-self.changed.len());
        let grow_ch=changed_shortfall!=0;
        let growth = |cap: usize, minimum: usize, need: bool| if need { (cap / 2).max(minimum) } else { 0 };
        let planned = |small: bool| {
            let amount = |cap, minimum, need| if small { minimum * usize::from(need) } else { growth(cap, minimum, need) };
            [amount(self.nodes.capacity(),64,grow_n), amount(self.dirs.capacity(),64,grow_d),
             amount(self.keys.capacity(),64,grow_k), amount(self.wide_inodes.capacity(),64,grow_w),
             amount(self.names.capacity(),4096,grow_s), amount(child_cap,4,grow_c),
             amount(self.changed.capacity(),changed_shortfall,grow_ch)]
        };
        let cost = |v: [usize;7]| {
            v[0].saturating_mul(std::mem::size_of::<Node>())
                .saturating_add(v[1].saturating_mul(std::mem::size_of::<Option<Directory>>()))
                .saturating_add(v[2].saturating_mul(std::mem::size_of::<Key>()))
                .saturating_add(v[3].saturating_mul(std::mem::size_of::<u64>()))
                .saturating_add(v[4]).saturating_add(v[5].saturating_mul(std::mem::size_of::<Id>()))
                .saturating_add(v[6].saturating_mul(std::mem::size_of::<u64>()))
        };
        let mut plan = planned(false);
        if plan.iter().all(|&n| n == 0) { return Ok(()); }
        let small_plan = planned(true);
        let current = self.estimate();
        let slack = self.slack();
        if !self.budget.admit(current, cost(plan), slack) {
            plan = small_plan;
            if !self.budget.admit(current, cost(plan), slack) {
                // Block/geometric reserves are throughput optimizations, not
                // a minimum cache budget. Under genuine pressure, admit the
                // exact shortfall of each actual vector if that alone fits.
                // Existing spare spans and notification slots remain usable.
                plan = [
                    usize::from(grow_n), usize::from(grow_d),
                    usize::from(grow_k), usize::from(grow_w),
                    if new_name { name.len().saturating_sub(self.names.capacity()-self.names.len()) } else { 0 },
                    usize::from(grow_c),
                    changed_shortfall,
                ];
                if !self.budget.admit(current, cost(plan), slack) {
                    return Err(io::Error::other("usage scan could not safely grow its cache with available memory"));
                }
            }
        }
        // Fallible reserve each actual vector, including the parent's child
        // list and change notifications. Smaller growth near genuine pressure.
        let err = |_| io::Error::other("usage cache allocation failed");
        let [n,d,k,w,text,children,changed] = plan;
        if n > 0 { self.nodes.try_reserve_exact(n).map_err(err)?; }
        if d > 0 { self.dirs.try_reserve_exact(d).map_err(err)?; }
        if k > 0 { self.keys.try_reserve_exact(k).map_err(err)?; }
        if w > 0 { self.wide_inodes.try_reserve_exact(w).map_err(err)?; }
        if text > 0 { self.names.try_reserve_exact((self.names.capacity()-self.names.len())+text).map_err(err)?; }
        if children > 0 {
            self.edit_directory(parent, |d| d.children.try_reserve_exact(children)).map_err(err)?;
        }
        if changed > 0 {
            let spare=self.changed.capacity()-self.changed.len();
            self.changed.try_reserve_exact(spare.saturating_add(changed)).map_err(err)?;
        }
        Ok(())
    }
    fn find(&self, parent: Id, name: &[u8]) -> Option<Id> {
        self.find_with_linear_prefix::<16>(parent, name)
    }
    #[inline]
    fn find_with_linear_prefix<const LINEAR_PREFIX: usize>(&self, parent: Id, name: &[u8]) -> Option<Id> {
        let d = self.directory(parent);
        if d.state == Listing::Done {
            d.children
                .binary_search_by(|&id| self.name(id).cmp(name))
                .ok()
                .map(|i| d.children[i])
        } else {
            // Reading keeps the sorted old prefix established by prepare().
            // Detach adjusts work.prior; replacement retains the same name
            // slot; newly observed/external children append after it. Find
            // the first equal prefix entry, preserving old linear order
            // even in synthetic duplicate-name states, then scan only the
            // appended suffix. For small sorted prefixes, preserve the old
            // linear route; no new index, allocation, or mutation.
            if d.children.len() > LINEAR_PREFIX && d.state == Listing::Reading {
                if let Some(work) = d.work.as_ref().filter(|w| w.prior > LINEAR_PREFIX && w.prior <= d.children.len()) {
                    let (prior, appended) = d.children.split_at(work.prior);
                    let first = prior.partition_point(|&id| self.name(id) < name);
                    if let Some(&id) = prior.get(first).filter(|&&id| self.name(id) == name) {
                        return Some(id);
                    }
                    return appended.iter().copied().find(|&id| self.name(id) == name);
                }
            }
            d.children.iter().copied().find(|&id| self.name(id) == name)
        }
    }
    fn sort_children(&mut self, id: Id) {
        let mut children = self.take_children(id);
        children.sort_unstable_by(|&a, &b| self.name(a).cmp(self.name(b)));
        self.put_children(id, children);
    }
    fn path(&self, mut id: Id) -> PathBuf {
        let mut chain = Vec::new();
        loop {
            let n = self.node(id);
            if n.parent == NONE {
                break;
            }
            chain.push(id);
            id = n.parent;
        }
        let mut p = PathBuf::from("/");
        for id in chain.into_iter().rev() {
            p.push(OsStr::from_bytes(self.name(id)));
        }
        p
    }
    fn lookup(&self, p: &Path) -> Option<Id> {
        let mut id = self.root?;
        for c in p.components() {
            match c {
                Component::RootDir => {}
                Component::Normal(name) => {
                    if !self.node(id).dir() {
                        return None;
                    }
                    id = self.find(id, name.as_bytes())?;
                }
                _ => return None,
            }
        }
        Some(id)
    }
    fn cycle(&self, mut parent: Id, key: Key) -> bool {
        while parent != NONE {
            if self.key(parent) == key {
                return true;
            }
            parent = self.node(parent).parent;
        }
        false
    }
    fn allocate(&mut self, parent: Id, name: &[u8], meta: Meta) -> io::Result<Id> {
        self.allocate_slot(parent, name, meta, None)
    }
    fn allocate_slot(&mut self, parent: Id, name: &[u8], meta: Meta, replaced: Option<Id>) -> io::Result<Id> {
        self.check_retirement()?;
        // Same-device links and ordinary files share the parent's device.
        // Only wider inodes need a single u64 side entry; a full Key is
        // reserved for the uncommon cross-device leaf. Hardlink dedup still
        // uses the exact original (device,inode) pair.
        let full_key = !meta.dir && self.directory(parent).key.dev != meta.key.dev;
        let wide = !meta.dir && !full_key && meta.key.ino > u32::MAX as u64;
        self.room(parent, name, meta.dir, full_key, wide, replaced)?;
        let cycle = meta.dir && self.cycle(parent, meta.key);
        let mut flags = SEEN
            | if meta.dir { DIR } else { 0 }
            | if meta.link { LINK } else { 0 }
            | if full_key { FULL_KEY } else { 0 }
            | if wide { WIDE_INODE } else { 0 }
            | if cycle { CYCLE } else { 0 }
            | if meta.notreg { NOTREG } else { 0 };
        if parent == NONE {
            flags = DIR | SEEN;
        }
        let off = if let Some(off) = self.free_names[name.len()].pop() {
            self.names[off as usize..off as usize + name.len()].copy_from_slice(name);
            off
        } else {
            let off = self.names.len() as u32;
            self.names.extend_from_slice(name);
            off
        };
        let serial = self.serial.wrapping_add(1).max(1);
        self.serial = serial;
        let rev = self.tick();
        let mut n = Node {
            parent,
            name: off,
            name_len: name.len() as u16,
            flags,
            aux: NONE,
            serial,
            allocated: SizeParts::new(meta.bytes),
            apparent: SizeParts::new(meta.apparent),
        };
        if meta.dir {
            let d = Directory::new(meta.key, n.own(), cycle, rev);
            n.aux = if let Some(i) = self.free_dirs.pop() {
                self.dirs[i as usize] = Some(d);
                i
            } else {
                let i = self.dirs.len() as Id;
                self.dirs.push(Some(d));
                i
            };
        } else if full_key {
            n.aux = if let Some(i) = self.free_keys.pop() {
                self.keys[i as usize] = meta.key;
                i
            } else {
                let i = self.keys.len() as Id;
                self.keys.push(meta.key);
                i
            };
        } else if wide {
            n.aux = if let Some(i) = self.free_wide_inodes.pop() {
                self.wide_inodes[i as usize] = meta.key.ino;
                i
            } else {
                let i = self.wide_inodes.len() as Id;
                self.wide_inodes.push(meta.key.ino);
                i
            };
        } else {
            n.aux = meta.key.ino as u32;
        }
        let id = if let Some(i) = self.free.pop() {
            self.nodes[i as usize] = n;
            i
        } else {
            let i = self.nodes.len() as Id;
            self.nodes.push(n);
            i
        };
        Ok(id)
    }
    fn change(&mut self, mut id: Id, mut old: (Totals, Totals), mut new: (Totals, Totals)) {
        // Update ancestors by deltas, never walk whole sibling lists.
        // Reserve the entire live chain before changing flags/totals; a
        // failure retires the worker before any incomplete publication.
        if !self.reserve_dirty(id) { return; }
        let rev = self.tick();
        loop {
            if self.node(id).dir() {
                self.directory_mut(id).rev = rev;
            }
            if self.node(id).flags & CHANGED == 0 {
                let token=self.token(id);
                if self.changed.len()==self.changed.capacity(){
                    self.change_fault=Some("Usage notification reservation mismatch; scanner cache retired");return;
                }
                self.changed.push(token); // no growth after exact preflight
                self.nodes[id as usize].flags |= CHANGED;
            }
            let parent = self.node(id).parent;
            if parent == NONE || self.node(id).flags & UNOBSERVED != 0 {
                return;
            }
            let same = self.key(id).dev == self.key(parent).dev;
            let in_batch = self.batch == Some(parent);
            let (before, after) = self.edit_directory(parent, |d| {
                let before = d.pair();
                let mut after = before;
                if same { after.0.replace(old.0, new.0); }
                after.1.replace(old.1, new.1);
                d.set_pair(after.0, after.1);
                (before, d.pair())
            });
            if in_batch { return; }
            old = before;
            new = after;
            id = parent;
        }
    }
    fn take_changes(&mut self, roots: &HashSet<Id>) -> HashMap<Id, Vec<Id>> {
        let mut result: HashMap<Id, Vec<Id>> = HashMap::new();
        let mut changed = std::mem::take(&mut self.changed);
        for token in changed.drain(..) {
            if let Some(id) = self.live(token) {
                self.nodes[id as usize].flags &= !CHANGED;
                let parent = self.node(id).parent;
                if roots.contains(&parent) {
                    result.entry(parent).or_default().push(id);
                }
            }
        }
        self.changed = changed;
        for ids in result.values_mut() {
            ids.sort_unstable();
        }
        result
    }
    fn add_child(&mut self, parent: Id, id: Id, external: bool) {
        let pos = if self.directory(parent).state == Listing::Done {
            Some(
                self.directory(parent)
                    .children
                    .binary_search_by(|&c| self.name(c).cmp(self.name(id)))
                    .unwrap_or_else(|i| i),
            )
        } else {
            None
        };
        self.edit_directory(parent, |d| {
            if let Some(pos) = pos { d.children.insert(pos, id); }
            else { d.children.push(id); }
            if external && d.state == Listing::Reading {
                d.work.as_mut().unwrap().extras.push(id);
            }
        });
        self.change(id, (Totals::default(), Totals::default()), self.totals(id));
    }
    fn set_state(&mut self, id: Id, state: Listing, errors: u32) {
        let before = self.totals(id);
        self.edit_directory(id, |d| {
            let old = d.listing_totals();
            d.state = state;
            d.errors = errors;
            let new = d.listing_totals();
            let mut pair = d.pair();
            pair.0.replace(old, new);
            pair.1.replace(old, new);
            d.set_pair(pair.0, pair.1);
        });
        self.change(id, before, self.totals(id));
    }
    fn reset_listing(&mut self, id: Id) {
        if self.node(id).flags & CYCLE != 0 {
            return;
        }
        self.edit_directory(id, |d| {
            d.generation = d.generation.wrapping_add(1).max(1);
            d.inflight = false;
            // The frontier owns an exact live node token, not the old
            // listing generation. If already queued, that token remains
            // the single pending claim for the new generation. Only claim
            // may clear it; otherwise repeated invalidation duplicates the
            // same directory and grows scheduler memory without bound.
            d.work = None;
        });
        self.set_state(id, Listing::Unknown, 0);
    }
    fn prepare(&mut self, id: Id) {
        if self.directory(id).state != Listing::Unknown {
            return;
        }
        let mut children = self.take_children(id);
        children.sort_unstable_by(|&a, &b| self.name(a).cmp(self.name(b)));
        for &c in &children { self.nodes[c as usize].flags &= !SEEN; }
        self.edit_directory(id, |d| {
            d.work = Some(Box::new(ListingWork { prior: children.len(), ..ListingWork::default() }));
            d.children = children;
        });
        self.set_state(id, Listing::Reading, 0);
    }
    fn find_listed(&self, parent: Id, name: &[u8]) -> Option<(Id, Option<usize>)> {
        let d = self.directory(parent);
        let work = d.work.as_ref().unwrap();
        d.children[..work.prior]
            .binary_search_by(|&id| self.name(id).cmp(name))
            .ok()
            .map(|i| (d.children[i], Some(i)))
            .or_else(|| work.extras.iter().copied().find(|&id| self.name(id) == name)
                .map(|id| (id, None)))
    }
    fn matches(&self, id: Id, meta: Meta) -> bool {
        let n = self.node(id);
        n.dir() == meta.dir
            && n.link() == meta.link
            && (n.flags & NOTREG != 0) == meta.notreg
            && self.key(id).dev == meta.key.dev
            && self.key(id).ino == meta.key.ino
    }
    fn update_meta(&mut self, id: Id, meta: Meta) {
        let n = self.node(id);
        self.nodes[id as usize].flags |= SEEN;
        if n.flags & UNOBSERVED != 0 {
            self.nodes[id as usize].flags &= !UNOBSERVED;
            self.change(id, (Totals::default(), Totals::default()), self.totals(id));
        }
        if n.allocated.get() == meta.bytes && n.apparent.get() == meta.apparent {
            return;
        }
        let before = self.totals(id);
        self.nodes[id as usize].allocated = SizeParts::new(meta.bytes);
        self.nodes[id as usize].apparent = SizeParts::new(meta.apparent);
        if n.dir() {
            let own = self.node(id).own();
            self.edit_directory(id, |d| {
                let mut pair = d.pair();
                pair.0.replace(n.own(), own);
                pair.1.replace(n.own(), own);
                d.set_pair(pair.0, pair.1);
            });
        }
        self.change(id, before, self.totals(id));
    }
    fn contains(&self, root: Id, mut id: Id, cross: bool) -> bool {
        let dev = self.key(root).dev;
        loop {
            if !cross && self.key(id).dev != dev {
                return false;
            }
            if id == root {
                return true;
            }
            let p = self.node(id).parent;
            if p == NONE {
                return false;
            }
            id = p;
        }
    }
    fn contains_observed(&self, root: Id, mut id: Id, cross: bool) -> bool {
        let dev=self.key(root).dev;
        loop {
            if !cross && self.key(id).dev != dev { return false; }
            if id==root { return true; }
            if self.node(id).flags & UNOBSERVED != 0 { return false; }
            let parent=self.node(id).parent;
            if parent==NONE { return false; }
            id=parent;
        }
    }
    fn detach(&mut self, id: Id) -> io::Result<(u64, u64)> {
        self.check_retirement()?;
        let n = self.node(id);
        let token = self.token(id);
        let parent = n.parent;
        if parent != NONE {
            self.change(id, self.totals(id), (Totals::default(), Totals::default()));
            self.edit_directory(parent, |d| {
                if let Some(i) = d.children.iter().position(|&x| x == id) {
                    d.children.remove(i);
                    if let Some(work) = d.work.as_mut() {
                        if i < work.prior { work.prior -= 1; }
                    }
                }
                if let Some(work) = d.work.as_mut() { work.extras.retain(|&x| x != id); }
            });
        } else {
            self.root = None;
        }
        let parent_token = if parent == NONE {
            0
        } else {
            self.token(parent)
        };
        self.free_subtree(id)?;
        Ok((parent_token, token))
    }
    fn exclude_unobserved(&mut self, parent: Id) -> Vec<u64> {
        // Retain exact cache keys/subscriptions, but omit unknown old content
        // from the current partial scan. This is an observation invalidation,
        // never a deletion or assertion that the underlying object is gone.
        let children = self.take_children(parent);
        let mut hidden = Vec::new();
        for &child in &children {
            if self.node(child).flags & (SEEN | UNOBSERVED) != 0 { continue; }
            self.change(child, self.totals(child), (Totals::default(), Totals::default()));
            self.nodes[child as usize].flags |= UNOBSERVED;
            hidden.push(self.token(child));
        }
        self.put_children(parent, children);
        hidden
    }
    fn remove_unseen(&mut self, parent: Id) -> io::Result<Vec<u64>> {
        self.check_retirement()?;
        let mut children = self.take_children(parent);
        let mut removed = Vec::new();
        children.retain(|&child| {
            if self.retirement_failed { return true; }
            if self.node(child).flags & SEEN != 0 {
                return true;
            }
            self.change(
                child,
                self.totals(child),
                (Totals::default(), Totals::default()),
            );
            removed.push(self.token(child));
            self.free_subtree(child).is_err()
        });
        self.check_retirement()?;
        self.put_children(parent, children);
        Ok(removed)
    }
    fn reserve_retired_node(&mut self,n:Node)->io::Result<()> {
        #[cfg(test)] let injection=self.retirement_fail_index;
        let amount=|_index:RetirementIndex|{
            // In the focused test, request guaranteed capacity overflow at
            // this exact physical Vec boundary. No massive allocation or
            // fake success; exercise the real fallible reserve machinery.
            #[cfg(test)] if injection==Some(_index){return usize::MAX;}
            1
        };
        let reserved=reserve_retirement_index(&mut self.free,amount(RetirementIndex::Node))
            && reserve_retirement_index(&mut self.free_names[n.name_len as usize],amount(RetirementIndex::Name))
            && if n.dir(){reserve_retirement_index(&mut self.free_dirs,amount(RetirementIndex::Directory))}
               else if n.flags&FULL_KEY!=0 {reserve_retirement_index(&mut self.free_keys,amount(RetirementIndex::Key))}
               else if n.flags&WIDE_INODE!=0 {reserve_retirement_index(&mut self.free_wide_inodes,amount(RetirementIndex::WideInode))}
               else{true};
        if !reserved {
            self.retirement_failed=true;
            return Err(io::Error::other("Usage retirement index allocation failed; scanner cache retired"));
        }
        Ok(())
    }
    fn free_subtree(&mut self, root: Id) -> io::Result<()> {
        self.check_retirement()?;
        if !self.nodes.get(root as usize).is_some_and(|n|n.live()) { return Err(self.failed_retirement()); }
        // Postorder using the current subtree's own child arrays and parent
        // IDs. No auxiliary width/depth stack, no recursion. This method
        // runs within the sole scheduler, with the subtree already detached
        // from visible totals; intermediate listing work is never exposed.
        let mut i = root;
        loop {
            let n = self.node(i);
            if n.dir() {
                if self.dirs.get(n.aux as usize).is_none_or(Option::is_none) {
                    return Err(self.failed_retirement());
                }
                if let Some(child) = self.edit_directory(i, |d| d.children.pop()) {
                    // Child IDs are constructed only by this arena. A broken
                    // internal edge must not let reclamation escape the owned
                    // subtree; fail-stop the cache before touching that node.
                    if child == i || child == root || !self.nodes.get(child as usize)
                        .is_some_and(|n| n.live() && n.parent == i) {
                        return Err(self.failed_retirement());
                    }
                    i = child;
                    continue;
                }
                let d = self.dirs[n.aux as usize].take().unwrap();
                self.directory_bytes = self.directory_bytes.saturating_sub(d.heap_bytes());
                self.directory_slack = self.directory_slack.saturating_sub(d.slack_bytes());
                drop(d); // reclaim real child/listing storage before index growth
            } else if n.flags & FULL_KEY != 0 {
                if self.keys.get(n.aux as usize).is_none() { return Err(self.failed_retirement()); }
            } else if n.flags & WIDE_INODE != 0 {
                if self.wide_inodes.get(n.aux as usize).is_none() { return Err(self.failed_retirement()); }
            }
            if n.name_len > 255 || (n.name as usize).checked_add(n.name_len as usize).is_none_or(|end|end>self.names.len()) {
                return Err(self.failed_retirement());
            }
            // Reserve every applicable index before committing any of them.
            // If even exact single-slot growth fails, the cache is poisoned
            // and retired; no half-committed reusable node/name/aux identity.
            self.reserve_retired_node(n)?;
            if n.dir(){self.free_dirs.push(n.aux);}
            else if n.flags&FULL_KEY!=0{self.free_keys.push(n.aux);}
            else if n.flags&WIDE_INODE!=0{self.free_wide_inodes.push(n.aux);}
            self.free_names[n.name_len as usize].push(n.name);
            self.nodes[i as usize].flags = DEAD;
            self.free.push(i);
            if i == root { break; } // never follow the detached root's parent
            i = n.parent;
        }
        Ok(())
    }
    // Replace an entry at the same raw name, preserving the sorted prior
    // segment while allocating a fresh stable token. In-flight old results
    // are rejected by the token; old subscriber roots are not reused.
    fn replace_child(
        &mut self,
        parent: Id,
        old: Id,
        prior_index: Option<usize>,
        name: &[u8],
        meta: Meta,
    ) -> io::Result<(Id, u64)> {
        self.check_retirement()?;
        // Replacement owns an existing listing slot; do not ask for the
        // capacity of a new child. Validate before allocating the new token.
        let d = self.directory(parent);
        let slot = match prior_index {
            Some(i) if d.work.as_ref().is_some_and(|w| i < w.prior) && d.children.get(i) == Some(&old) => Some(i),
            Some(_) => None,
            None => d.children.iter().position(|&x| x == old),
        }.filter(|_| self.node(old).live() && self.name(old) == name)
            .ok_or_else(|| io::Error::other("usage replacement listing changed"))?;
        let new = self.allocate_slot(parent, name, meta, Some(old))?;
        let old_token = self.token(old);
        self.change(
            old,
            self.totals(old),
            (Totals::default(), Totals::default()),
        );
        self.edit_directory(parent, |d| {
            // The sorted prefix or existing extra slot remains intact.
            d.children[slot] = new;
            if prior_index.is_none() {
                if let Some(work) = d.work.as_mut() {
                    for i in &mut work.extras { if *i == old { *i = new; } }
                }
            }
        });
        self.free_subtree(old)?;
        self.change(
            new,
            (Totals::default(), Totals::default()),
            self.totals(new),
        );
        Ok((new, old_token))
    }
    fn hardlink_scratch(&self)->HardlinkScratch{
        let scratch=HardlinkScratch::new();
        #[cfg(test)] let scratch=HardlinkScratch{fail:self.hardlink_fail_allocation,..scratch};
        scratch
    }
    fn hardlinks(&self, root: Id, cross: bool, scratch: &mut HardlinkScratch, totals: &mut Totals)->io::Result<()> {
        // Visit only branches containing hardlinks in the same reverse
        // child order as the original LIFO traversal. Scratch frames are
        // proportional to depth, not the number of aliases in a directory.
        scratch.frames.clear();
        let mut id=root;
        loop {
            let n=self.nodes.get(id as usize).filter(|n|n.live()).ok_or_else(||io::Error::other("Invalid usage hardlink node"))?;
            if n.link(){
                if scratch.insert(self.key(id))?{
                    totals.allocated=totals.allocated.saturating_add(n.allocated.get());
                    totals.apparent=totals.apparent.saturating_add(n.apparent.get());
                }
            }else if n.dir(){
                let count=self.directory(id).children.len();
                if count!=0{scratch.push(id,count)?;}
            }
            loop {
                let Some(frame)=scratch.frames.last_mut()else{return Ok(())};
                if frame.next==0{scratch.frames.pop();continue;}
                frame.next-=1;
                let d=self.directory(frame.id);
                let child=*d.children.get(frame.next).ok_or_else(||io::Error::other("Invalid usage hardlink membership"))?;
                if !self.nodes.get(child as usize).is_some_and(|n|n.live()&&n.parent==frame.id&&child!=root){
                    return Err(io::Error::other("Invalid usage hardlink backlink"))
                }
                if self.node(child).flags & UNOBSERVED != 0 || (!cross&&self.key(child).dev!=d.key.dev){continue;}
                let pair=self.totals(child);
                if (if cross{pair.1}else{pair.0}).links!=0{id=child;break;}
            }
        }
    }
    fn hardlink_row_preflight(&self,root:Id,cross:bool)->io::Result<HardlinkScratch>{
        let mut scratch=self.hardlink_scratch();
        let d=self.directory(root);
        for &child in &d.children{
            if !self.nodes.get(child as usize).is_some_and(|n|n.live()&&n.parent==root&&child!=root){
                return Err(io::Error::other("Invalid usage hardlink row backlink"))
            }
            if self.node(child).flags & UNOBSERVED != 0 || (!cross&&self.key(child).dev!=d.key.dev){continue;}
            let pair=self.totals(child);
            let mut total=if cross{pair.1}else{pair.0};
            if total.links!=0{self.hardlinks(child,cross,&mut scratch,&mut total)?;}
        }
        scratch.seal();
        Ok(scratch)
    }


}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Mode {
    Active,
    Paused,
    Stopped,
}
struct Subscription {
    epoch: u64,
    request: u64,
    resolving: bool,
    path: PathBuf,
    root: Option<u64>,
    expected: Option<Key>,
    cross: bool,
    // Properties needs only scalar totals, not immediate child projections.
    // This uses exactly the same arena, demand and enumeration cursors.
    summary_only: bool,
    // Refresh intent survives paused/stopped resolution until an active view
    // actually requests its selected filesystem scope.
    force_pending: bool,
    mode: Mode,
    revision: u64,
    status: &'static str,
    reset: bool,
}
struct Entry {
    offset: u32,
    len: u16,
    meta: Meta,
}
// Error evidence is allocated only on failure, never in packed ordinary entries.
// Retain exact bounded representatives by operation and actual cause. Serious
// aggregate status lives in the exact sparse generation ledger, not in this pool.
const MAX_ERROR_SAMPLES: usize = 256;
const MAX_VISIBLE_ERRORS: usize = 8;
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
enum DiagnosticCode { Os(i32), Other(String) }
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
struct DiagnosticClass { operation: &'static str, code: DiagnosticCode }
#[derive(Clone)]
struct ScanDiagnostic { message: String, severe: bool, class: DiagnosticClass }
impl ScanDiagnostic {
    fn structural(operation: &'static str, reason: &'static str, path: &Path, severe: bool) -> Self {
        Self { message: format!("{operation} {path:?}: {reason}"), severe,
            class: DiagnosticClass { operation, code: DiagnosticCode::Other(reason.into()) } }
    }
}
fn scan_error(operation: &'static str, path: &Path, error: &io::Error) -> ScanDiagnostic {
    ScanDiagnostic {
        message: format!("{operation} {path:?}: {error} [{:?}]", error.kind()),
        severe: !matches!(error.kind(), io::ErrorKind::PermissionDenied | io::ErrorKind::NotFound | io::ErrorKind::NotADirectory),
        class: DiagnosticClass { operation, code: error.raw_os_error().map_or_else(
            || DiagnosticCode::Other(format!("{:?}: {error}", error.kind())), DiagnosticCode::Os) },
    }
}
fn scan_changed(path: &Path) -> ScanDiagnostic {
    ScanDiagnostic::structural("Recheck", "directory identity changed during scan", path, false)
}
fn remember_chunk_diagnostic(samples: &mut Vec<ScanDiagnostic>, diagnostic: ScanDiagnostic) {
    if !samples.iter().any(|old| old.class == diagnostic.class) { samples.push(diagnostic); }
}
struct ListingChunk {
    names: Vec<u8>,
    entries: Vec<Entry>,
    errors: u32,
    cursor: Option<DirectoryCursor>,
    finished: bool,
    fatal: Option<String>,
    diagnostics: Vec<ScanDiagnostic>,
    directory_meta: Option<Meta>,
    opened_membership: Option<Membership>,
}
enum Job {
    Resolve {
        id: u64,
        epoch: u64,
        path: PathBuf,
        expected: Option<Key>,
    },
    Scan {
        token: u64,
        generation: u64,
        path: PathBuf,
        key: Key,
        cursor: Option<DirectoryCursor>,
    },
}
enum Message {
    Command(Value),
    Native(Request),
    Eof,
    Resolved {
        id: u64,
        epoch: u64,
        result: io::Result<(PathBuf, Vec<(OsString, Meta)>)>,
    },
    Chunk {
        token: u64,
        generation: u64,
        result: ListingChunk,
    },
}

// Open the actual directory without following a symlink in any component.
// openat fallback uses O_NOFOLLOW on every component and verifies identity.
#[cfg(target_os = "linux")]
fn open_directory(path: &Path) -> io::Result<File> {
    let c = CString::new(path.as_os_str().as_bytes())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "NUL in path"))?;
    #[repr(C)]
    struct OpenHow {
        flags: u64,
        mode: u64,
        resolve: u64,
    }
    let how = OpenHow {
        flags: (libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC | libc::O_NOFOLLOW) as u64,
        mode: 0,
        resolve: 0x04 | 0x02,
    };
    let fd = unsafe {
        libc::syscall(
            libc::SYS_openat2,
            libc::AT_FDCWD,
            c.as_ptr(),
            &how,
            std::mem::size_of::<OpenHow>(),
        )
    };
    if fd >= 0 {
        return Ok(unsafe { File::from_raw_fd(fd as i32) });
    }
    let err = io::Error::last_os_error();
    if !matches!(
        err.raw_os_error(),
        Some(libc::ENOSYS | libc::EINVAL | libc::EPERM)
    ) {
        return Err(err);
    }
    let mut fd = unsafe {
        libc::open(
            c"/".as_ptr(),
            libc::O_PATH | libc::O_DIRECTORY | libc::O_CLOEXEC,
        )
    };
    if fd < 0 {
        return Err(io::Error::last_os_error());
    }
    for part in path.components() {
        match part {
            Component::RootDir => {}
            Component::Normal(n) => {
                let Ok(n) = CString::new(n.as_bytes()) else {
                    unsafe { libc::close(fd) };
                    return Err(io::Error::other("invalid path"));
                };
                let next = unsafe {
                    libc::openat(
                        fd,
                        n.as_ptr(),
                        libc::O_PATH | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
                    )
                };
                unsafe { libc::close(fd) };
                if next < 0 {
                    return Err(io::Error::last_os_error());
                }
                fd = next;
            }
            _ => {
                unsafe { libc::close(fd) };
                return Err(io::Error::other("path must be absolute and canonical"));
            }
        }
    }
    Ok(unsafe { File::from_raw_fd(fd) })
}
fn resolve(path: PathBuf, expected: Option<Key>) -> io::Result<(PathBuf, Vec<(OsString, Meta)>)> {
    if !path.is_absolute() {
        return Err(io::Error::other("usage root must be absolute"));
    }
    // Qt's ordinary path navigation retains normal canonicalization. A
    // native child selected from the scan is an identity-bound capability:
    // never canonicalize/follow a replacement symlink in any component.
    let path = if expected.is_some() {
        path
    } else {
        fs::canonicalize(&path).map_err(|e| io::Error::new(e.kind(), scan_error("Resolve", &path, &e).message))?
    };
    let mut p = PathBuf::from("/");
    let mut parts = Vec::new();
    let err=|_|io::Error::other("Usage root path metadata allocation failed");
    parts.try_reserve(1).map_err(err)?;
    parts.push((OsString::new(),Meta::from(open_directory(&p)?.metadata()?)));
    for c in path.components() {
        match c {
            Component::RootDir => {}
            Component::Normal(n) => {
                // The OS enforces real component/path limits. Preserve
                // no-follow validation of every component, with fallible
                // storage rather than rejecting a valid 256+ level path.
                p.try_reserve(n.len().checked_add(1).ok_or_else(||io::Error::other("Usage path length overflow"))?).map_err(err)?;
                p.push(n);
                let m = Meta::from(open_directory(&p).and_then(|f| f.metadata()).map_err(|e| io::Error::new(e.kind(), scan_error("Open root component", &p, &e).message))?);
                let mut name=OsString::new();
                name.try_reserve_exact(n.len()).map_err(err)?;
                name.push(n);
                parts.try_reserve(1).map_err(err)?;
                parts.push((name,m));
            }
            _ => return Err(io::Error::other("checked usage path must be canonical")),
        }
    }
    if let Some(expected) = expected {
        if p.as_os_str().as_bytes() != path.as_os_str().as_bytes()
            || parts.last().is_none_or(|(_, meta)| meta.key != expected)
        {
            return Err(io::Error::other(
                "selected usage directory changed identity",
            ));
        }
    }
    Ok((path, parts))
}
/// Recheck a previously observed canonical directory before publishing an
/// output file. No pathname symlink is followed and no children are listed.
pub fn verify_directory_identity(path: &Path, dev: u64, ino: u64) -> io::Result<()> {
    resolve(path.to_owned(), Some(Key { dev, ino })).map(|_| ())
}
fn enumerate(path: &Path, key: Key, cursor: Option<DirectoryCursor>) -> ListingChunk {
    let mut r = ListingChunk {
        names: Vec::with_capacity(CHUNK * 24),
        entries: Vec::with_capacity(CHUNK),
        errors: 0,
        cursor: None,
        finished: false,
        fatal: None, diagnostics: Vec::new(),
        directory_meta: None,
        opened_membership: None,
    };
    let mut operation = "Open directory";
    let it = match cursor {
        Some(it) => Ok(it),
        None => (|| {
            let f = open_directory(path)?;
            operation = "Inspect directory metadata";
            let observed = Meta::from(f.metadata()?);
            if observed.key != key {
                operation = "Check directory identity";
                return Err(io::Error::new(io::ErrorKind::NotFound, "directory identity changed before scan"));
            }
            r.directory_meta = Some(observed);
            r.opened_membership = Some(observed.membership);
            operation = "Read directory";
            #[cfg(target_os = "linux")]
            {
                fs::read_dir(format!("/proc/self/fd/{}", f.as_raw_fd()))
            }
            #[cfg(not(target_os = "linux"))]
            {
                DirectoryCursor::open(&f)
            }
        })(),
    };
    let mut it = match it {
        Ok(i) => i,
        Err(e) => {
            r.finished = true;
            let diagnostic = scan_error(operation, path, &e);
            r.errors = r.errors.saturating_add(1);
            r.fatal = Some(diagnostic.message.clone());
            remember_chunk_diagnostic(&mut r.diagnostics, diagnostic);
            return r;
        }
    };
    for _ in 0..CHUNK {
        #[cfg(target_os = "linux")]
        let next = it.next().map(|v| match v {
            Err(e) => Err(scan_error("Read directory entry", path, &e)),
            Ok(entry) => {
                match entry.metadata() {
                    Ok(m) => Ok((entry.file_name(), Meta::from(m))),
                    Err(e) => Err(scan_error("Inspect entry metadata", &path.join(entry.file_name()), &e)),
                }
            }
        });
        #[cfg(not(target_os = "linux"))]
        let next = match it.next_record() {
            Ok(next) => next.map(|record| record.map_err(|(name,error)| scan_error("Inspect entry metadata", &path.join(name), &error))),
            Err(error) => {
                r.finished = true;
                let diagnostic = scan_error("Read directory entry", path, &error);
                r.errors = r.errors.saturating_add(1);
                r.fatal = Some(diagnostic.message.clone());
                remember_chunk_diagnostic(&mut r.diagnostics, diagnostic);
                return r;
            }
        };
        match next {
            None => {
                r.finished = true;
                // A cached open descriptor can refer to a renamed/deleted
                // directory. Never report that cursor as a current root.
                match open_directory(path)
                    .and_then(|f| f.metadata())
                    .map(Meta::from)
                {
                    Ok(m) if m.key == key => r.directory_meta = Some(m),
                    Ok(_) => {
                        let d = scan_changed(path);
                        r.errors = r.errors.saturating_add(1); r.fatal = Some(d.message.clone()); remember_chunk_diagnostic(&mut r.diagnostics, d);
                    }
                    Err(error) => {
                        let d = scan_error("Recheck directory", path, &error);
                        r.errors = r.errors.saturating_add(1); r.fatal = Some(d.message.clone()); remember_chunk_diagnostic(&mut r.diagnostics, d);
                    }
                }
                return r;
            }
            Some(Err(error)) => {
                r.errors += 1;
                remember_chunk_diagnostic(&mut r.diagnostics, error);
            }
            Some(Ok((name, meta))) => {
                let bytes = name.as_bytes();
                if bytes.len() > 255 {
                    r.errors += 1;
                    remember_chunk_diagnostic(&mut r.diagnostics, ScanDiagnostic::structural("Index entry", "filename exceeds packed index capacity", &path.join(&name), true));
                    continue;
                }
                let offset = r.names.len() as u32;
                r.names.extend_from_slice(bytes);
                r.entries.push(Entry {
                    offset,
                    len: bytes.len() as u16,
                    meta,
                });
            }
        }
    }
    r.cursor = Some(it);
    r
}
fn worker(queue: Arc<Mutex<mpsc::Receiver<Job>>>, events: mpsc::SyncSender<Message>) {
    loop {
        let job = match queue.lock().unwrap().recv() {
            Ok(j) => j,
            Err(_) => return,
        };
        let msg = match job {
            Job::Resolve {
                id,
                epoch,
                path,
                expected,
            } => Message::Resolved {
                id,
                epoch,
                result: resolve(path, expected),
            },
            Job::Scan {
                token,
                generation,
                path,
                key,
                cursor,
            } => Message::Chunk {
                token,
                generation,
                result: enumerate(&path, key, cursor),
            },
        };
        if events.send(msg).is_err() {
            return;
        }
    }
}

struct Engine {
    arena: Arena,
    subs: HashMap<u64, Subscription>,
    epochs: u64,
    frontier: VecDeque<u64>,
    frontier_failed:bool,
    #[cfg(test)]
    frontier_fail_reserve:bool,
    work: HashSet<u64>,
    resolves: VecDeque<Job>,
    workers: usize,
    inflight: usize,
    removals: Vec<(u64, u64)>,
    dirty: bool,
    fatal: HashMap<u64, (u64, Vec<ScanDiagnostic>)>,
    fatal_count: usize,
    // Exact generation-fenced ledger only for directories with serious
    // failures. No size increase to ordinary Node, Directory or Totals.
    serious: HashMap<u64, u64>,
    #[cfg(test)]
    traversal_fail_depth:Option<usize>,
}
impl Engine {
    #[cfg(test)]
    fn new(limit: usize, workers: usize) -> Self { Self::with_budget(Budget::fixed(limit), workers) }
    fn with_budget(budget: Budget, workers: usize) -> Self {
        Self {
            arena: Arena::new(budget),
            subs: HashMap::new(),
            epochs: 0,
            frontier: VecDeque::new(),
            frontier_failed:false,
            #[cfg(test)]
            frontier_fail_reserve:false,
            work: HashSet::new(),
            resolves: VecDeque::new(),
            workers,
            inflight: 0,
            removals: Vec::new(),
            dirty: false,
            fatal: HashMap::new(),
            fatal_count: 0,
            serious: HashMap::new(),
            #[cfg(test)]
            traversal_fail_depth:None,
        }
    }
    fn root(&self, s: &Subscription) -> Option<Id> {
        s.root.and_then(|t| self.arena.live(t))
    }
    fn demand(&self, id: Id) -> bool {
        self.subs.values().any(|s| {
            s.mode == Mode::Active
                && self
                    .root(s)
                    .is_some_and(|r| self.arena.contains_observed(r, id, s.cross))
        })
    }
    fn overlaps(&self, id: Id) -> bool {
        self.retained(id, true)
    }
    fn retained(&self, id: Id, include_ancestors: bool) -> bool {
        self.subs.values().any(|s| {
            s.mode != Mode::Stopped
                && self.root(s).is_some_and(|r| {
                    self.arena.contains(r, id, s.cross)
                        || (include_ancestors && self.arena.contains(id, r, true))
                })
        })
    }
    fn check_frontier(&self)->io::Result<()> {
        if self.frontier_failed{Err(io::Error::other("Usage frontier allocation failed; scanner retired"))}else{Ok(())}
    }
    fn compact_frontier(&mut self){
        // The sole scheduler owns exact queued live directory tokens.
        // Retired slots may be reused before any worker becomes free, so
        // stale tokens can accumulate without claim(). Compact in place
        // only when at least half of all entries must be stale (amortized
        // linear work, no arbitrary cap or new memory). Never discard a
        // still-live parked claim; claim() clears its own queued flag.
        let live=self.arena.dirs.len().saturating_sub(self.arena.free_dirs.len());
        if !self.frontier.is_empty()&&self.frontier.len()>=live.saturating_mul(2){
            let arena=&self.arena;
            self.frontier.retain(|&token|arena.live(token).is_some());
            if self.frontier.is_empty(){self.frontier=VecDeque::new();}
        }
    }
    fn enqueue_frontier(&mut self,id:Id,front:bool)->io::Result<()> {
        self.check_frontier()?;
        if self.arena.directory(id).queued{return Ok(())}
        self.compact_frontier();
        let additional=1;
        #[cfg(test)]
        let additional=if self.frontier_fail_reserve{usize::MAX}else{additional};
        if self.frontier.try_reserve(additional).or_else(|_|self.frontier.try_reserve_exact(additional)).is_err(){
            self.frontier_failed=true;
            return self.check_frontier();
        }
        let token=self.arena.token(id);
        if front{self.frontier.push_front(token)}else{self.frontier.push_back(token)}
        self.arena.directory_mut(id).queued=true;
        Ok(())
    }
    fn queue(&mut self, id: Id)->io::Result<()> {
        self.check_frontier()?;
        let d = self.arena.directory(id);
        if d.queued
            || d.inflight
            || matches!(d.state, Listing::Done | Listing::Error)
            || !self.demand(id)
        {
            return Ok(());
        }
        self.enqueue_frontier(id,false)
    }
    // Reverse child order matches the old LIFO traversal without
    // materializing every sibling in a temporary stack. A frame retains
    // just one ancestor and its next child cursor, independent of width.
    // Callbacks may reset listing metadata but cannot change child membership.
    fn walk_cached_dirs(&mut self, root: Id, cross: bool, inherited: bool,
        mut visit: impl FnMut(&mut Self,Id,bool)->io::Result<Option<bool>>) -> io::Result<usize> {
        struct Frame { id: Id, next: usize, covered: bool }
        let mut frames=Vec::<Frame>::new();
        let mut current=(root,inherited);
        loop {
            let (id,covered)=current;
            if !self.arena.nodes.get(id as usize).is_some_and(|n|n.live()&&n.dir()){
                return Err(io::Error::other("Invalid usage traversal directory; scanner retired"))
            }
            if let Some(covered)=visit(self,id,covered)? {
                let count=self.arena.directory(id).children.len();
                if count!=0 {
                    let additional=1;
                    #[cfg(test)]
                    let additional=if self.traversal_fail_depth==Some(frames.len()){usize::MAX}else{additional};
                    frames.try_reserve(additional).map_err(|_|io::Error::other("Usage traversal scratch allocation failed; scanner retired"))?;
                    frames.push(Frame{id,next:count,covered});
                }
            }
            loop {
                let Some(frame)=frames.last_mut() else{return Ok(frames.capacity())};
                if frame.next==0 {frames.pop();continue;}
                frame.next-=1;
                let d=self.arena.directory(frame.id);
                let child=*d.children.get(frame.next).ok_or_else(||io::Error::other("Usage traversal membership changed; scanner retired"))?;
                let node=self.arena.nodes.get(child as usize).filter(|n|n.live()&&n.parent==frame.id&&child!=root)
                    .ok_or_else(||io::Error::other("Invalid usage traversal backlink; scanner retired"))?;
                if !node.dir(){continue;}
                let same=self.arena.key(child).dev==d.key.dev;
                if cross||same {
                    current=(child,frame.covered&&same);
                    break;
                }
            }
        }
    }
    fn seed(&mut self, root: Id, cross: bool) -> io::Result<()> {
        self.walk_cached_dirs(root,cross,false,|engine,id,_|{
            let d=engine.arena.directory(id);
            if (if cross {d.all()} else {d.same}).pending==0{return Ok(None)}
            engine.queue(id)?;
            Ok(Some(false))
        }).map(|_|())
    }
    fn reclaim(&mut self, protect: Id) -> io::Result<()> {
        self.arena.check_retirement()?;
        // Drop cold subtree roots only if no running/paused view overlaps.
        // Reuse free arena slots and name spans. Their cached parent becomes
        // incomplete, so a future request will relist only that directory.
        let mut candidates = ReclaimCandidates::new();
        for (i, n) in self.arena.nodes.iter().enumerate() {
            let id = i as Id;
            if !n.live() || !n.dir() || n.parent == NONE || self.overlaps(id)
                || (protect != NONE && self.arena.contains(id, protect, true)) {
                continue;
            }
            let directory = self.arena.directory(id);
            // An immediate row of an overlapping/reading parent cannot be
            // removed. If it has no cached descendants, it frees nothing.
            if directory.children.is_empty() && (self.overlaps(n.parent)
                || self.arena.directory(n.parent).state == Listing::Reading) {
                continue;
            }
            candidates.insert((directory.rev.max(directory.last_used), id));
        }
        for (_, id) in candidates.iter() {
            if !self.arena.node(id).live()
                || self.overlaps(id)
                || protect != NONE && self.arena.contains(id, protect, true)
            {
                continue;
            }
            let parent = self.arena.node(id).parent;
            if self.overlaps(parent) || self.arena.directory(parent).state == Listing::Reading {
                if self.arena.directory(id).children.is_empty() {
                    continue;
                }
                let before = self.arena.totals(id);
                // Preserve the mount/parent's immediate row and directory
                // identity. A future cross-mount request can repopulate it.
                let children = self.arena.take_children(id);
                // No running/paused subscription overlaps this cold root.
                // Its immediate descendants cannot belong to any live
                // projection; a stopped/resumed or newly subscribed view
                // receives a full begin/reset. Do not allocate one removal
                // and one changed token per dead child under pressure.
                for child in children {
                    if child == id || !self.arena.nodes.get(child as usize)
                        .is_some_and(|n|n.live() && n.parent==id) {
                        return Err(self.arena.failed_retirement());
                    }
                    self.arena.free_subtree(child)?;
                }
                let mut own=self.arena.node(id).own();
                self.arena.edit_directory(id,|d|{
                    own.replace(Totals::default(),d.listing_totals());
                    d.set_pair(own,own);
                });
                // The retained mount row and its visible ancestors receive
                // the exact aggregate delta once (including cross-mount
                // totals), and reset_listing marks the scan incomplete.
                self.arena.change(id,before,self.arena.totals(id));
                self.arena.reset_listing(id);
            } else {
                // Parent also has no overlapping view; no consumer needs
                // this cold removal event. Its next view resets fully.
                self.arena.detach(id)?;
                self.arena.reset_listing(parent);
            }
            if self.arena.free.len() >= RECLAIM_BATCH {
                break;
            }
        }
        Ok(())
    }
    fn allocate(&mut self, parent: Id, name: &[u8], meta: Meta) -> io::Result<Id> {
        self.arena.check_retirement()?;
        match self.arena.allocate(parent, name, meta) {
            Ok(id) => Ok(id),
            Err(first) => {
                self.reclaim(parent)?;
                self.arena.allocate(parent, name, meta).map_err(|_| first)
            }
        }
    }
    fn replace_listed(&mut self, parent: Id, old: Id, prior_index: Option<usize>, name: &[u8], meta: Meta) -> io::Result<(Id,u64)> {
        if self.arena.directory(parent).work.is_none() || self.arena.find_listed(parent,name) != Some((old,prior_index)) {
            return Err(io::Error::other("usage replacement listing changed"));
        }
        let parent_token = self.arena.token(parent);
        let generation = self.arena.directory(parent).generation;
        let old_token = self.arena.token(old);
        match self.arena.replace_child(parent,old,prior_index,name,meta) {
            Ok(value) => Ok(value),
            Err(first) => {
                // Same pressure path as insertion. Reclamation may evict
                // cold descendants, never assume a stale slot or token.
                self.arena.check_retirement()?;
                self.reclaim(parent)?;
                if self.arena.live(parent_token) != Some(parent)
                    || self.arena.directory(parent).generation != generation
                    || self.arena.directory(parent).work.is_none()
                    || self.arena.live(old_token) != Some(old) {
                    return Err(first);
                }
                let Some((current,slot)) = self.arena.find_listed(parent,name) else { return Err(first); };
                if current != old { return Err(first); }
                self.arena.replace_child(parent,current,slot,name,meta).map_err(|_| first)
            }
        }
    }
    fn replace_cached(&mut self, parent: Id, old: Id, name: &[u8], meta: Meta) -> io::Result<(Id,u64)> {
        self.arena.check_retirement()?;
        if self.arena.find(parent,name) != Some(old) {
            return Err(io::Error::other("usage replacement cache changed"));
        }
        let parent_token=self.arena.token(parent);
        let old_token=self.arena.token(old);
        let reading=self.arena.directory(parent).state==Listing::Reading;
        let generation=self.arena.directory(parent).generation;
        match self.arena.replace_child(parent,old,None,name,meta) {
            Ok(value)=>Ok(value),
            Err(first)=>{
                self.arena.check_retirement()?;
                // The resolving parent need not yet have a subscribed view.
                // Protect the exact old child and all its ancestors, not
                // merely the parent, across unrelated cold-cache eviction.
                self.reclaim(old)?;
                if self.arena.live(parent_token)!=Some(parent) || self.arena.live(old_token)!=Some(old)
                    || (reading && self.arena.directory(parent).generation!=generation)
                    || self.arena.find(parent,name)!=Some(old) {
                    return Err(first);
                }
                self.arena.replace_child(parent,old,None,name,meta).map_err(|_|first)
            }
        }
    }
    fn observe_membership(&mut self, id: Id, meta: Meta)->io::Result<()> {
        // Only an actual on-demand metadata observation can invalidate a
        // completed immediate listing. In-flight/paused cursors are shared
        // and must not restart. Keep descendants with unchanged stamps.
        if meta.dir {
            let d = self.arena.directory(id);
            if d.state == Listing::Done && d.listed_membership != meta.membership {
                self.arena.reset_listing(id);
                self.queue(id)?;
            }
        }
        Ok(())
    }
    fn ensure(&mut self, parts: Vec<(OsString, Meta)>) -> io::Result<Id> {
        let mut parent = NONE;
        for (name, meta) in parts {
            let n = name.as_bytes();
            let existing = if parent == NONE {
                self.arena.root
            } else {
                self.arena.find(parent, n)
            };
            let id = if let Some(old) = existing {
                if self.arena.matches(old, meta) {
                    self.arena.update_meta(old, meta);
                    self.observe_membership(old, meta)?;
                    old
                } else if parent == NONE {
                    self.arena.detach(old)?;
                    let id = self.allocate(NONE, n, meta)?;
                    self.arena.root = Some(id);
                    id
                } else {
                    let (id, token) = self.replace_cached(parent, old, n, meta)?;
                    self.removals.push((self.arena.token(parent), token));
                    id
                }
            } else {
                let id = self.allocate(parent, n, meta)?;
                if parent == NONE {
                    self.arena.root = Some(id);
                } else {
                    self.arena.add_child(parent, id, true);
                }
                id
            };
            parent = id;
        }
        if parent == NONE {
            Err(io::Error::other("empty usage root"))
        } else {
            Ok(parent)
        }
    }
    fn force(&mut self, root: Id, cross: bool, cancel_inflight: bool) -> io::Result<()> {
        self.walk_cached_dirs(root,cross,false,|engine,id,_|{
            if cancel_inflight||matches!(engine.arena.directory(id).state,Listing::Done|Listing::Error){
                engine.arena.reset_listing(id);
                engine.work.remove(&engine.arena.token(id));
                engine.queue(id)?;
            }
            Ok(Some(false))
        }).map(|_|())
    }
    // A forced Properties summary needs a fresh view of uncovered cache,
    // but must not repeat completed work within another current traversal.
    // Collect only the bounded set of overlapping scan roots. Propagate
    // partition-only coverage over same-device edges, rather than testing
    // every cached node against every subscription or a device ID alone.
    fn force_summary(&mut self, view: u64, root: Id, cross: bool) -> io::Result<()> {
        let mut inherited = false;
        let mut protected = HashMap::<Id, bool>::new();
        for (&other, sub) in &self.subs {
            if other == view || sub.mode != Mode::Active {
                continue;
            }
            let Some(scan_root) = self.root(sub) else { continue };
            let d = self.arena.directory(scan_root);
            // Status is emitted on publish; use actual pending work rather
            // than a possibly stale "scanning" string after completion.
            if (if sub.cross { d.all() } else { d.same }).pending == 0 {
                continue;
            }
            if self.arena.contains(scan_root, root, sub.cross) {
                if sub.cross || !cross {
                    return Ok(()); // this whole requested traversal is covered
                }
                inherited = true;
            } else if self.arena.contains(root, scan_root, cross) {
                protected.entry(scan_root).and_modify(|c| *c |= sub.cross).or_insert(sub.cross);
            }
        }
        if !inherited && protected.is_empty() {
            return self.force(root,cross,false);
        }
        self.walk_cached_dirs(root,cross,inherited,|engine,id,mut same_covered|{
            if let Some(&covers_mounts)=protected.get(&id){
                if covers_mounts{return Ok(None)}
                same_covered=true;
            }
            if same_covered&&!cross{return Ok(None)}
            if !same_covered&&matches!(engine.arena.directory(id).state,Listing::Done|Listing::Error){
                engine.arena.reset_listing(id);
                engine.work.remove(&engine.arena.token(id));
                engine.queue(id)?;
            }
            Ok(Some(same_covered))
        }).map(|_|())
    }
    fn claim(&mut self, tx: &mpsc::SyncSender<Job>) {
        while self.inflight < self.workers {
            if let Some(job) = self.resolves.pop_front() {
                if tx.send(job).is_err() {
                    return;
                }
                self.inflight += 1;
                continue;
            }
            let Some(token) = self.frontier.pop_front() else {
                break;
            };
            let Some(id) = self.arena.live(token) else {
                continue;
            };
            self.arena.directory_mut(id).queued = false;
            if !self.demand(id) {
                continue;
            }
            let d = self.arena.directory(id);
            if d.inflight || matches!(d.state, Listing::Done | Listing::Error) {
                continue;
            }
            if self.arena.directory(id).state == Listing::Unknown {
                self.remove_diagnostics(token);
                self.serious.remove(&token);
            }
            self.arena.prepare(id);
            if self.arena.check_retirement().is_err(){return}
            self.work.insert(token);
            let path = self.arena.path(id);
            let job = self.arena.edit_directory(id, |d| {
                d.inflight = true;
                Job::Scan {
                    token,
                    generation: d.generation,
                    path,
                    key: d.key,
                    cursor: d.work.as_mut().unwrap().cursor.take(),
                }
            });
            if tx.send(job).is_err() {
                return;
            }
            self.inflight += 1;
        }
    }
    fn trim_cursors(&mut self) {
        let mut candidates = Vec::new();
        let mut count = 0;
        self.work.retain(|&token| {
            self.arena
                .live(token)
                .is_some_and(|id| self.arena.directory(id).state == Listing::Reading)
        });
        for &token in &self.work {
            let id = self.arena.live(token).unwrap();
            if self.arena.directory(id).work.as_ref().is_some_and(|w| w.cursor.is_some()) {
                count += 1;
                if !self.demand(id) {
                    candidates.push((self.arena.directory(id).rev, token, id));
                }
            }
        }
        if count <= MAX_CURSORS {
            return;
        }
        candidates.sort_unstable();
        for (_, token, id) in candidates.into_iter().take(count - MAX_CURSORS) {
            self.arena.reset_listing(id);
            self.work.remove(&token);
        }
    }
    fn merge(&mut self, token: u64, generation: u64, result: ListingChunk)->io::Result<()> {
        let Some(id) = self.arena.live(token) else {
            return Ok(());
        };
        if self.arena.directory(id).generation != generation {
            return Ok(());
        }
        self.arena.directory_mut(id).inflight = false;
        if let Some(stamp) = result.opened_membership {
            // Keep the opening stamp even if entries changed midscan. A
            // later subscription then notices the mismatch; don't stamp a
            // partially observed old listing as fresh or spin retrying.
            self.arena.directory_mut(id).listed_membership = stamp;
        }
        if let Some(m) = result.directory_meta {
            self.arena.update_meta(id, m);
        }
        let before = self.arena.totals(id);
        self.arena.batch = Some(id);
        let mut failed = result.fatal;
        let mut diagnostics = result.diagnostics;
        let mut errors = self
            .arena
            .directory(id)
            .errors
            .saturating_add(result.errors);
        for e in result.entries {
            let name = &result.names[e.offset as usize..e.offset as usize + e.len as usize];
            if self
                .arena
                .directory(id)
                .work.as_ref().and_then(|w| w.overrides.as_ref())
                .is_some_and(|set| set.contains(name))
            {
                continue;
            }
            let existing = self.arena.find_listed(id, name);
            let item = if let Some((old, prior_index)) = existing {
                if self.arena.matches(old, e.meta) {
                    self.arena.update_meta(old, e.meta);
                    self.observe_membership(old, e.meta)?;
                    Ok(old)
                } else {
                    self.replace_listed(id, old, prior_index, name, e.meta)
                        .map(|(new, t)| {
                            self.removals.push((self.arena.token(id), t));
                            new
                        })
                }
            } else {
                self.allocate(id, name, e.meta).map(|new| {
                    self.arena.add_child(id, new, false);
                    new
                })
            };
            match item {
                Ok(child) => {
                    if self.arena.node(child).dir() {
                        if self.arena.node(child).flags & CYCLE != 0 {
                            let token=self.arena.token(child); let generation=self.arena.directory(child).generation;
                            self.remember_diagnostic(token, generation, ScanDiagnostic::structural("Skip", "directory identity already occurs in ancestor chain", &self.arena.path(child), false));
                        }
                        self.queue(child)?;
                    }
                }
                Err(e) => {
                    if self.arena.retirement_failed { return Ok(()); }
                    let d = scan_error("Index entry", &self.arena.path(id).join(OsStr::from_bytes(name)), &e);
                    failed = Some(d.message.clone());
                    remember_chunk_diagnostic(&mut diagnostics, d);
                    errors = errors.saturating_add(1);
                    break;
                }
            }
        }
        self.arena.batch = None;
        self.arena.change(id, before, self.arena.totals(id));
        let was_severe = self.serious.get(&token) == Some(&generation);
        let severe = was_severe || diagnostics.iter().any(|sample| sample.severe);
        if severe && !was_severe {
            if !self.serious.contains_key(&token) { self.serious.try_reserve(1).map_err(|_|io::Error::other("Usage serious-error ledger allocation failed; scanner retired"))?; }
            self.serious.insert(token,generation);
        }
        if failed.is_some() || result.finished && errors != 0 {
            let before=self.arena.totals(id);
            self.arena.batch=Some(id);
            for hidden in self.arena.exclude_unobserved(id) { self.removals.push((token, hidden)); }
            self.arena.batch=None;
            self.arena.change(id,before,self.arena.totals(id));
        }
        if failed.is_some() {
            self.work.remove(&token);
            self.arena.edit_directory(id, |d| d.work = None);
            self.arena.set_state(id, Listing::Error, errors.max(1));
        } else if result.finished {
            self.work.remove(&token);
            // Only a complete, error-free enumeration can conclude absent names were
            // deleted. Remove after sorting-prefix iteration has finished.
            if errors == 0 {
                let before = self.arena.totals(id);
                self.arena.batch = Some(id);
                let Ok(removed) = self.arena.remove_unseen(id) else { return Ok(()); };
                for t in removed {
                    self.removals.push((token, t));
                }
                self.arena.batch = None;
                self.arena.change(id, before, self.arena.totals(id));
            }
            self.arena.edit_directory(id, |d| d.work = None);
            self.arena.sort_children(id);
            self.arena.set_state(id, Listing::Done, errors);
        } else {
            self.arena.edit_directory(id, |d| d.work.as_mut().unwrap().cursor = result.cursor);
            if errors != self.arena.directory(id).errors || severe != was_severe {
                self.arena.set_state(id, Listing::Reading, errors);
            }
            // Continue this cursor before opening more sibling cursors.
            if self.demand(id) {
                self.enqueue_frontier(id,true)?;
            }
        }
        // Set exact own error/severity totals before sample admission so
        // pruning cannot retire the first sample of this same chunk.
        for diagnostic in diagnostics { self.remember_diagnostic(token, generation, diagnostic); }
        if !self.demand(id) {
            self.trim_cursors();
        }
        self.dirty = true;
        Ok(())
    }
    fn command(&mut self, v: Value, out: &mut impl EventSink) -> io::Result<()> {
        self.command_path(v, None, None, out)
    }
    fn command_path(
        &mut self,
        v: Value,
        native_path: Option<PathBuf>,
        expected: Option<Key>,
        out: &mut impl EventSink,
    ) -> io::Result<()> {
        let op = v["op"].as_str().unwrap_or("");
        let view = v["id"].as_u64().unwrap_or(0);
        let request = v["request"].as_u64().unwrap_or(0);
        if matches!(op, "pause" | "resume" | "stop" | "unsubscribe")
            && request != 0
            && self.subs.get(&view).is_some_and(|s| s.request != request)
        {
            return Ok(());
        }
        match op {
            "subscribe" => {
                let Some(path) = native_path.or_else(|| v["path"].as_str().map(PathBuf::from))
                else {
                    return Ok(());
                };
                if v["version"].as_u64() != Some(PROTOCOL) {
                    out.begin(view, 0, request, &path, None)?;
                    return write_json(
                        out,
                        &json!({"type":"state","id":view,"epoch":0,"request":request,"status":"error","message":"unsupported usage protocol version"}),
                    );
                }
                if self.subs.len() >= MAX_SUBS && !self.subs.contains_key(&view) {
                    out.begin(view, 0, request, &path, None)?;
                    return write_json(
                        out,
                        &json!({"type":"state","id":view,"epoch":0,"request":request,"status":"error","message":"too many usage views"}),
                    );
                }
                let summary_only = v["summary_only"].as_bool().unwrap_or(false);
                // The JSON-only summary request is bound to the exact
                // directory identity observed by Properties. Never silently
                // downgrade a malformed identity to an ordinary traversal.
                let expected = if summary_only {
                    let key = v["expected_dev"].as_str().and_then(|dev| {
                        Some(Key {
                            dev: dev.parse().ok()?,
                            ino: v["expected_ino"].as_str()?.parse().ok()?,
                        })
                    });
                    let Some(key) = key else {
                        out.begin(view, 0, request, &path, None)?;
                        return write_json(out,&json!({
                            "type":"state","id":view,"epoch":0,"request":request,
                            "status":"error","message":"invalid properties directory identity"
                        }));
                    };
                    Some(key)
                } else {
                    expected
                };
                self.epochs = self.epochs.wrapping_add(1).max(1);
                let epoch = self.epochs;
                let cross = v["cross_mounts"].as_bool().unwrap_or(false);
                let force = v["force"].as_bool().unwrap_or(false);
                self.subs.insert(
                    view,
                    Subscription {
                        epoch,
                        request,
                        resolving: true,
                        path: path.clone(),
                        root: None,
                        expected,
                        cross,
                        summary_only,
                        force_pending: force,
                        mode: Mode::Active,
                        revision: 0,
                        status: "scanning",
                        reset: true,
                    },
                );
                self.resolves
                    .retain(|j| !matches!(j,Job::Resolve{id,..} if *id==view));
                self.resolves.push_back(Job::Resolve {
                    id: view,
                    epoch,
                    path,
                    expected,
                });
            }
            "pause" | "stop" => {
                if let Some(s) = self.subs.get_mut(&view) {
                    s.mode = if op == "pause" {
                        Mode::Paused
                    } else {
                        Mode::Stopped
                    };
                    s.status = if op == "pause" { "paused" } else { "stopped" };
                    // JSON needs an epoch before state. A native checked view
                    // treats Begin without identity as a failed resolution.
                    if s.reset && out.needs_epoch_begin() {
                        out.begin(view, s.epoch, s.request, &s.path, None)?;
                        s.reset = false;
                    }
                    write_json(
                        out,
                        &json!({"type":"state","id":view,"epoch":s.epoch,"request":s.request,"status":s.status}),
                    )?;
                }
                if op == "stop" {
                    let before = self.resolves.len();
                    self.resolves
                        .retain(|j| !matches!(j,Job::Resolve{id,..} if *id==view));
                    if self.resolves.len() != before {
                        if let Some(s) = self.subs.get_mut(&view) {
                            s.resolving = false;
                        }
                    }
                    let stopped = self.subs.get(&view).and_then(|s| self.root(s).map(|r| (r, s.cross)));
                    self.cancel_unused(stopped);
                }
                self.trim_cursors();
            }
            "resume" => {
                if let Some(s) = self.subs.get_mut(&view) {
                    s.mode = Mode::Active;
                    s.reset = true;
                    s.revision = 0;
                    s.status = "scanning";
                    let root = s.root.and_then(|t| self.arena.live(t));
                    let cross = s.cross;
                    let summary_only = s.summary_only;
                    if let Some(root) = root {
                        let force = std::mem::take(&mut s.force_pending);
                        self.arena.touch(root);
                        if force {
                            if summary_only {
                                self.force_summary(view, root, cross)?;
                            } else {
                                self.force(root, cross, false)?;
                            }
                        }
                        self.seed(root, cross)?;
                    } else if !self.subs[&view].resolving {
                        let s = self.subs.get_mut(&view).unwrap();
                        s.resolving = true;
                        self.resolves.push_back(Job::Resolve {
                            id: view,
                            epoch: s.epoch,
                            path: s.path.clone(),
                            expected: s.expected,
                        });
                    }
                }
            }
            "unsubscribe" => {
                self.subs.remove(&view);
                self.resolves
                    .retain(|j| !matches!(j,Job::Resolve{id,..} if *id==view));
                self.cancel_unused(None);
                self.trim_cursors();
                self.arena.check_retirement()?;
                if self.subs.is_empty() && self.arena.estimate() > 24 * 1024 * 1024 {
                    let serial = self.arena.serial;
                    let budget = self.arena.budget.fresh();
                    self.arena = Arena::new(budget);
                    self.arena.serial = serial;
                    // Arena and scheduler high-water belong only to the
                    // retired cache. Do not retain their allocations after
                    // the last subscriber releases a large shared view.
                    // In-flight worker count and serial are preserved.
                    self.frontier=VecDeque::new();
                    self.work=HashSet::new();
                    self.resolves=VecDeque::new();
                    self.removals=Vec::new();
                    self.fatal=HashMap::new();
                    self.fatal_count=0;
                    self.serious=HashMap::new();
                }
            }
            "invalidate" => {
                if let Some(path) = native_path.or_else(|| v["path"].as_str().map(PathBuf::from)) {
                    self.invalidate(&path, v["recursive"].as_bool().unwrap_or(false))?;
                }
            }
            _ => {}
        }
        self.dirty = true;
        Ok(())
    }
    fn cancel_unused(&mut self, stopped: Option<(Id, bool)>) {
        // Only inspect existing cursors, not every cached leaf. An in-flight
        // worker finishes its bounded chunk, rejected by the new generation.
        let mut cancelled = Vec::new();
        self.work.retain(|&t| {
            self.arena
                .live(t)
                .is_some_and(|id| self.arena.directory(id).state == Listing::Reading)
        });
        for &token in &self.work {
            let id = self.arena.live(token).unwrap();
            // Preserve parked ancestor cursors during navigation. An explicit
            // stop can drop its own cursor even if a child protects the cache.
            let stopping = stopped.is_some_and(|(root, cross)| self.arena.contains(root, id, cross));
            if !self.retained(id, !stopping) {
                cancelled.push((token, id));
            }
        }
        for (token, id) in cancelled {
            self.arena.reset_listing(id);
            self.work.remove(&token);
        }
    }
    fn invalidate(&mut self, path: &Path, recursive: bool) -> io::Result<()> {
        // Only touch cached paths and the affected immediate directory.
        // Symlink metadata is never followed for a child.
        if !path.is_absolute() {
            return Ok(());
        }
        let old = self.arena.lookup(path);
        // A delayed child notification can follow a directory-to-file replacement.
        let parent = path.parent().and_then(|p| self.arena.lookup(p))
            .filter(|&id| self.arena.node(id).dir());
        let name = path.file_name().map(OsStr::as_bytes);
        let mut parent_meta = None;
        let metadata = (|| {
            if let (Some(p), Some(n)) = (parent, name) {
                let f = open_directory(&self.arena.path(p))?;
                let observed = Meta::from(f.metadata()?);
                if observed.key != self.arena.key(p) {
                    return Err(io::Error::other("parent identity changed"));
                }
                parent_meta = Some((p, observed));
                #[cfg(target_os = "linux")]
                {
                    let mut child = PathBuf::from(format!("/proc/self/fd/{}", f.as_raw_fd()));
                    child.push(OsStr::from_bytes(n));
                    fs::symlink_metadata(child).map(Meta::from)
                }
                #[cfg(not(target_os = "linux"))]
                {
                    portable::stat_child(&f, OsStr::from_bytes(n))
                }
            } else if path == Path::new("/") {
                open_directory(path)?.metadata().map(Meta::from)
            } else {
                Err(io::Error::other("uncached parent"))
            }
        })();
        if let Some((p, m)) = parent_meta {
            self.arena.update_meta(p, m);
        }
        if let (Some(p), Some(n)) = (parent, name) {
            if self.arena.directory(p).state == Listing::Reading
                && (metadata.is_ok()
                    || metadata
                        .as_ref()
                        .is_err_and(|e| e.kind() == io::ErrorKind::NotFound))
            {
                let retained = self.arena.edit_directory(p, |d| {
                    let work = d.work.as_mut().unwrap();
                    let set = work.overrides.get_or_insert_with(HashSet::new);
                    if set.contains(n) { return true; }
                    if set.len() >= 256 { return false; }
                    let name = n.to_vec();
                    work.override_bytes = work.override_bytes.saturating_add(name.capacity());
                    set.insert(name);
                    true
                });
                if !retained { self.arena.reset_listing(p); self.queue(p)?; }
            }
        }
        match (old, metadata) {
            (Some(id), Err(e)) if e.kind() == io::ErrorKind::NotFound => {
                let Ok((p,t)) = self.arena.detach(id) else { return Ok(()); };
                self.removals.push((p, t));
                if let Some(p) = parent {
                    self.queue(p)?;
                }
            }
            (Some(id), Ok(m)) => {
                if !self.arena.matches(id, m) {
                    if let (Some(p), Some(n)) = (parent, name) {
                        match self.replace_cached(p,id,n,m) {
                            Ok((child,t))=>{
                                self.removals.push((self.arena.token(p),t));
                                if self.arena.node(child).dir(){self.queue(child)?;}
                                self.queue(p)?;
                            }
                            Err(_)=>{
                                // Never leave the old observation marked as
                                // complete when the replacement cannot fit.
                                if self.arena.retirement_failed{return Ok(());}
                                self.arena.reset_listing(p);
                                self.queue(p)?;
                            }
                        }
                    }
                } else {
                    self.arena.update_meta(id, m);
                    if m.dir {
                        if recursive {
                            self.force(id, true, true)?;
                        } else {
                            self.arena.reset_listing(id);
                        }
                        self.seed(id, true)?;
                    }
                }
            }
            (None, Ok(m)) => {
                if let (Some(p), Some(n)) = (parent, name) {
                    if self.arena.node(p).dir() {
                        if let Ok(id) = self.allocate(p, n, m) {
                            self.arena.add_child(p, id, true);
                            if m.dir {
                                self.queue(id)?;
                            }
                        }
                    }
                }
            }
            (Some(id), Err(_)) => {
                if self.arena.node(id).dir() {
                    self.arena.reset_listing(id);
                    self.queue(id)?;
                } else if let Some(p) = parent {
                    self.arena.reset_listing(p);
                    self.queue(p)?;
                }
            }
            _ => {}
        }
        self.dirty = true;
        Ok(())
    }
    fn resolved(
        &mut self,
        view: u64,
        epoch: u64,
        result: io::Result<(PathBuf, Vec<(OsString, Meta)>)>,
        out: &mut impl EventSink,
    ) -> io::Result<()> {
        if !self.subs.get(&view).is_some_and(|s| s.epoch == epoch) {
            return Ok(());
        }
        self.subs.get_mut(&view).unwrap().resolving = false;
        if self.subs[&view].mode == Mode::Stopped {
            return Ok(());
        }
        match result.and_then(|(path, parts)| self.ensure(parts).map(|id| (path, id))) {
            Ok((path, id)) => {
                let s = self.subs.get_mut(&view).unwrap();
                s.path = path;
                s.root = Some(self.arena.token(id));
                let cross = s.cross;
                let summary_only = s.summary_only;
                let active = s.mode == Mode::Active;
                self.arena.touch(id);
                if active {
                    let force = std::mem::take(&mut s.force_pending);
                    if force {
                        if summary_only {
                            self.force_summary(view, id, cross)?;
                        } else {
                            self.force(id, cross, false)?;
                        }
                    }
                    self.seed(id, cross)?;
                }
            }
            Err(e) => {
                if matches!(
                    e.kind(),
                    io::ErrorKind::NotFound | io::ErrorKind::NotADirectory
                ) {
                    let path = self.subs[&view].path.clone();
                    if self.arena.lookup(&path).is_some() {
                        self.invalidate(&path, false)?;
                    }
                }
                self.arena.check_retirement()?;
                self.check_frontier()?;
                let s = self.subs.get_mut(&view).unwrap();
                if s.reset {
                    out.begin(view, epoch, s.request, &s.path, None)?;
                    s.reset = false;
                }
                s.status = "error";
                write_json(
                    out,
                    &json!({"type":"state","id":view,"epoch":epoch,"request":s.request,"status":"error","message":e.to_string()}),
                )?;
            }
        }
        self.cancel_unused(None);
        self.dirty = true;
        Ok(())
    }
    // Export one settled view directly from the scheduler's existing arena.
    // The CLI uses a dedicated session for export; output backpressure bounds
    // memory, and dropping the session closes the event queue immediately.
    fn remove_diagnostics(&mut self, token: u64) {
        if let Some((_, samples)) = self.fatal.remove(&token) { self.fatal_count -= samples.len(); }
    }
    fn prune_diagnostics(&mut self) {
        self.fatal.retain(|&t, (generation, _)| self.arena.live(t).is_some_and(|id| { let d=self.arena.directory(id); d.generation==*generation && d.errors!=0 }));
        self.fatal_count=self.fatal.values().map(|(_, samples)|samples.len()).sum();
    }
    fn remember_diagnostic(&mut self, token: u64, generation: u64, diagnostic: ScanDiagnostic) {
        if let Some((old_generation, samples)) = self.fatal.get(&token) {
            if *old_generation != generation { self.remove_diagnostics(token); }
            else if samples.iter().any(|old| old.class == diagnostic.class) { return; }
        }
        if self.fatal_count >= MAX_ERROR_SAMPLES {
            // At saturation a repeated cause normally finds an existing
            // live representative immediately, without allocating a map or
            // walking the tree (important for millions of denied paths).
            if self.fatal.iter().any(|(&t, (g, samples))| samples.iter().any(|sample| sample.class == diagnostic.class) && self.arena.live(t).is_some_and(|id| self.arena.directory(id).generation == *g)) { return; }
            // Prefer exact new causes to duplicate paths; a serious cause
            // can displace a routine sample, but never vice versa.
            self.prune_diagnostics();
            if self.fatal_count >= MAX_ERROR_SAMPLES {
                let mut frequencies = HashMap::<&DiagnosticClass, usize>::new();
                for (_, samples) in self.fatal.values() { for sample in samples { *frequencies.entry(&sample.class).or_default() += 1; } }
                let victim = self.fatal.iter().flat_map(|(&t, (_, samples))| samples.iter().enumerate().map(move |(i, sample)| (t, i, sample)))
                    .filter(|(_, _, sample)| !sample.severe || diagnostic.severe)
                    .filter(|(_, _, sample)| frequencies[&sample.class] > 1 || (diagnostic.severe && !sample.severe))
                    .min_by_key(|(t, i, sample)| (sample.severe, frequencies[&sample.class] <= 1, *t, *i))
                    .map(|(t,i,_)| (t,i));
                drop(frequencies);
                let Some((victim, index)) = victim else { return; };
                let samples = &mut self.fatal.get_mut(&victim).unwrap().1;
                samples.remove(index);
                self.fatal_count -= 1;
                if samples.is_empty() { self.fatal.remove(&victim); }
            }
        }
        use std::collections::hash_map::Entry;
        match self.fatal.entry(token) {
            Entry::Occupied(mut existing) => existing.get_mut().1.push(diagnostic),
            Entry::Vacant(empty) => { empty.insert((generation, vec![diagnostic])); }
        }
        self.fatal_count += 1;
    }
    fn error_summary(&self, root: Id, cross: bool, errors: u32) -> (bool, Option<String>, Value) {
        if errors == 0 { return (false, None, json!([])); }
        let severe = self.arena.directory(root).state == Listing::Error || self.serious.iter().any(|(&token,&generation)| {
            self.arena.live(token).is_some_and(|id| { let dir=self.arena.directory(id);
                dir.generation==generation && dir.errors!=0 && self.arena.contains_observed(root,id,cross) })
        });
        let mut samples = Vec::new();
        let mut rows = BTreeMap::<u64, Vec<String>>::new();
        let mut scoped = self.fatal.iter().filter_map(|(&token, (generation, diagnostics))| {
            let id = self.arena.live(token)?;
            let dir = self.arena.directory(id);
            (dir.generation == *generation && dir.errors != 0 && self.arena.contains_observed(root, id, cross)).then_some((id, token, diagnostics))
        }).flat_map(|(id, token, diagnostics)| diagnostics.iter().map(move |diagnostic| (id, token, diagnostic))).collect::<Vec<_>>();
        scoped.sort_by_key(|(_, token, d)| (!d.severe, *token));
        // Show distinct actual causes before repeating identical causes on
        // different paths; the omitted count remains exact.
        let mut classes = HashSet::new();
        for (_, _, diagnostic) in &scoped {
            if samples.len() < MAX_VISIBLE_ERRORS && classes.insert(&diagnostic.class) { samples.push(diagnostic.message.clone()); }
        }
        for (id, _, diagnostic) in scoped {
            if samples.len() < MAX_VISIBLE_ERRORS && !samples.contains(&diagnostic.message) { samples.push(diagnostic.message.clone()); }
            if id != root {
                let mut child = id;
                while self.arena.node(child).parent != root { child = self.arena.node(child).parent; }
                let list = rows.entry(self.arena.token(child)).or_default();
                if list.len() < MAX_VISIBLE_ERRORS { list.push(diagnostic.message.clone()); }
            }
        }
        let shown = samples.len() as u32;
        let mut message = format!("{errors} scan error{}", if errors == 1 { "" } else { "s" });
        for sample in samples { message.push_str("\n"); message.push_str(&sample); }
        if shown < errors { message.push_str(&format!("\n{} additional error(s) not individually displayed", errors - shown)); }
        let details = rows.into_iter().map(|(node, messages)| json!({"node":node,"message":messages.join("\n")})).collect::<Vec<_>>();
        (severe, Some(message), json!(details))
    }
    fn export(&self, view: u64, request: u64, out: &mut impl EventSink) -> io::Result<()> {
        self.arena.check_retirement()?;
        let Some(sub) = self
            .subs
            .get(&view)
            .filter(|s| s.request == request && !s.resolving && s.mode == Mode::Active)
        else {
            return out.export_done(
                view,
                request,
                false,
                Some("No settled matching usage view".into()),
            );
        };
        let Some(root) = sub.root.and_then(|token| self.arena.live(token)) else {
            return out.export_done(
                view,
                request,
                false,
                Some("Usage root changed identity".into()),
            );
        };
        let totals = self.arena.totals(root);
        let totals = if sub.cross { totals.1 } else { totals.0 };
        if totals.pending != 0 {
            return out.export_done(
                view,
                request,
                false,
                Some("Usage scan still in progress".into()),
            );
        }
        let mut writer = io::BufWriter::with_capacity(
            EXPORT_CHUNK,
            ExportWriter {
                sink: out,
                view,
                request,
            },
        );
        writer.write_all(b"[1,2,")?;
        serde_json::to_writer(
            &mut writer,
            &json!({"progname":"ldu","progver":env!("CARGO_PKG_VERSION"),"timestamp":std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_secs()}),
        )?;
        writer.write_all(b",")?;
        // One frame per directory, bounded by the actual traversal depth.
        // Never materialize an entire directory or allocate a recursive JSON tree.
        let mut frames = Vec::<(Id, usize)>::new();
        let mut current = Some(root);
        let mut seen = HashSet::new();
        while let Some(id) = current.take() {
            let node = self.arena.node(id);
            if node.dir() {
                writer.write_all(b"[")?;
            }
            let name = if id == root {
                sub.path.to_string_lossy()
            } else {
                String::from_utf8_lossy(self.arena.name(id))
            };
            let counted = !node.link() || seen.insert(self.arena.key(id));
            writer.write_all(b"{\"name\":")?;
            serde_json::to_writer(&mut writer, &name)?;
            write!(
                writer,
                ",\"dsize\":{},\"asize\":{}",
                if counted { node.allocated.get() } else { 0 },
                if counted { node.apparent.get() } else { 0 }
            )?;
            if node.flags & NOTREG != 0 {
                writer.write_all(b",\"notreg\":true")?;
            }
            if node.dir() {
                let pair = self.arena.totals(id);
                let total = if sub.cross { pair.1 } else { pair.0 };
                if total.errors != 0 || total.pending != 0 {
                    writer.write_all(b",\"read_error\":true")?;
                }
            }
            writer.write_all(b"}")?;
            if node.dir() {
                frames.push((id, 0));
            }
            loop {
                let Some((parent, next)) = frames.last_mut() else {
                    break;
                };
                let dir = self.arena.directory(*parent);
                while *next < dir.children.len() {
                    let child = dir.children[*next];
                    *next += 1;
                    if self.arena.node(child).flags & UNOBSERVED != 0 || (!sub.cross && self.arena.key(child).dev != dir.key.dev) {
                        continue;
                    }
                    writer.write_all(b",")?;
                    current = Some(child);
                    break;
                }
                if current.is_some() {
                    break;
                }
                writer.write_all(b"]")?;
                frames.pop();
            }
        }
        writer.write_all(b"]\n")?;
        Write::flush(&mut writer)?;
        drop(writer);
        out.export_done(
            view,
            request,
            totals.errors == 0,
            self.error_summary(root, sub.cross, totals.errors).1,
        )
    }
    fn publish(&mut self, out: &mut impl EventSink) -> io::Result<()> {
        self.arena.check_retirement()?;
        self.check_frontier()?;
        let roots: HashSet<_> = self
            .subs
            .values()
            .filter(|s| s.mode == Mode::Active && !s.summary_only)
            .filter_map(|s| self.root(s))
            .collect();
        let changes = self.arena.take_changes(&roots);
        let ids: Vec<_> = self.subs.keys().copied().collect();
        let mut summary_totals = HashMap::<(Id, bool), Totals>::new();
        for view in ids {
            let s = &self.subs[&view];
            if s.mode != Mode::Active {
                continue;
            }
            let Some(root) = self.root(s) else {
                if s.root.is_some() && s.status != "error" {
                    let s = self.subs.get_mut(&view).unwrap();
                    if s.reset {
                        out.begin(view, s.epoch, s.request, &s.path, None)?;
                        s.reset = false;
                    }
                    s.status = "error";
                    write_json(
                        out,
                        &json!({"type":"state","id":view,"epoch":s.epoch,"request":s.request,"status":"error","message":"usage directory no longer exists or changed identity"}),
                    )?;
                }
                continue;
            };
            let rev = self.arena.directory(root).rev;
            if !s.reset && s.revision == rev {
                continue;
            }
            let epoch = s.epoch;
            let cross = s.cross;
            let reset = s.reset;
            // The sole scheduler owns this immutable arena snapshot
            // for the duration of publish(), including sink backpressure.
            // Preflight exact hardlink scratch before any begin/remove/row
            // for this view. Summary has no second pass: compute once.
            let summary=if s.summary_only{
                let totals=if let Some(&total)=summary_totals.get(&(root,cross)){total}else{
                    let pair=self.arena.totals(root);
                    let mut total=if cross{pair.1}else{pair.0};
                    total.replace(self.arena.node(root).own(),Totals::default());
                    if total.links!=0{
                        self.arena.hardlinks(root,cross,&mut self.arena.hardlink_scratch(),&mut total)?;
                    }
                    summary_totals.insert((root,cross),total);total
                };
                Some(totals)
            }else{None};
            let mut hardlink_scratch=if summary.is_none()&&(if cross{self.arena.directory(root).all()}else{self.arena.directory(root).same}).links!=0{
                Some(self.arena.hardlink_row_preflight(root,cross)?)
            }else{None};
            if self.arena.directory(root).rev!=rev{
                return Err(io::Error::other("Usage hardlink snapshot changed before publication"))
            }
            if reset {
                out.begin(view, epoch, s.request, &s.path, Some((self.arena.key(root),self.arena.token(root))))?;
            }
            if let Some(totals)=summary {
                let (severe, message, _) = if totals.pending == 0 { self.error_summary(root, cross, totals.errors) } else { (false, None, json!([])) };
                let status = if totals.pending != 0 { "scanning" }
                    else if severe { "error" } else if totals.errors != 0 { "partial" } else { "complete" };
                // Use decimal strings for byte counts: exact u64 values
                // are not representable by every JSON frontend's numbers.
                write_json(out,&json!({
                    "type":"summary","version":PROTOCOL,"id":view,"request":s.request,
                    "epoch":epoch,"status":status,"message":message,
                    "allocated":totals.allocated.to_string(),"apparent":totals.apparent.to_string(),
                    "items":totals.items,"errors":totals.errors
                }))?;
                let s = self.subs.get_mut(&view).unwrap();
                s.reset = false;
                s.revision = rev;
                s.status = status;
                continue;
            }
            if !reset {
                for &(parent, node) in &self.removals {
                    if parent == self.arena.token(root) {
                        write_json(
                            out,
                            &json!({"type":"remove","id":view,"epoch":epoch,"request":s.request,"node":node}),
                        )?;
                    }
                }
            }
            let d = self.arena.directory(root);
            // Stable row order at this moment drives hardlink attribution.
            // Node IDs aren't path names; raw names remain available in hex.
            let totals = if cross { d.all() } else { d.same };
            let changed: &[Id] = changes.get(&root).map(Vec::as_slice).unwrap_or_default();
            let children: &[Id] = if reset || totals.links != 0 {
                &d.children
            } else {
                changed
            };
            let mut batch = 0usize;
            for &child in children {
                let n = self.arena.node(child);
                if n.flags & UNOBSERVED != 0 { continue; }
                let excluded = !cross && self.arena.key(child).dev != d.key.dev;
                let pair = self.arena.totals(child);
                let mut total = if excluded {
                    Totals::default()
                } else if cross {
                    pair.1
                } else {
                    pair.0
                };
                let has_links = total.links != 0;
                if has_links {
                    let scratch=hardlink_scratch.as_mut().ok_or_else(||io::Error::other("Usage hardlink preflight missing"))?;
                    self.arena.hardlinks(child,cross,scratch,&mut total)?;
                }
                if !reset && totals.links != 0 && !has_links && changed.binary_search(&child).is_err() {
                    continue;
                }
                if batch == 0 {
                    out.begin_rows(view, epoch, s.request)?;
                }
                out.row(
                    self.arena.token(child),
                    self.arena.name(child),
                    self.arena.key(child),
                    n.dir(),
                    excluded,
                    total,
                    batch == 0,
                )?;
                batch += 1;
                if batch == ROW_BATCH {
                    out.end_rows()?;
                    batch = 0;
                }
            }
            if batch != 0 {
                out.end_rows()?;
            }
            let (severe, message, details) = if totals.pending == 0 { self.error_summary(root, cross, totals.errors) } else { (false, None, json!([])) };
            let status = if totals.pending != 0 { "scanning" }
                else if severe { "error" } else if totals.errors != 0 { "partial" } else { "complete" };
            if reset || s.status != status || (totals.errors != 0 && status != "scanning" && s.revision != rev) {
                write_json(
                    out,
                    &json!({"type":"state","id":view,"epoch":epoch,"request":s.request,"status":status,"message":message,"errors":totals.errors,"diagnostics":details}),
                )?;
            }
            let s = self.subs.get_mut(&view).unwrap();
            s.reset = false;
            s.revision = rev;
            s.status = status;
        }
        self.removals.clear();
        self.prune_diagnostics();
        self.serious.retain(|&token,generation| self.arena.live(token).is_some_and(|id| { let dir=self.arena.directory(id); dir.generation==*generation && dir.errors!=0 }));
        self.dirty = false;
        out.flush()
    }
}

// Typed compact row array. Repeated view/request/epoch headers appear just
// once per bounded batch, not for every immediate file in the directory.
// Schema v1: ID, raw-display name, directory, allocated, apparent, items,
// errors, done, safe UTF-8, mount-excluded, optional raw-name hex.
fn write_row(
    out: &mut impl Write,
    node: u64,
    raw: &[u8],
    dir: bool,
    excluded: bool,
    t: Totals,
) -> io::Result<()> {
    let display = String::from_utf8_lossy(raw);
    let safe = matches!(&display, std::borrow::Cow::Borrowed(_));
    write!(out, "[{node},")?;
    serde_json::to_writer(&mut *out, &display)?;
    write!(
        out,
        ",{dir},{},{},{},{},{},{safe},{excluded}",
        t.allocated,
        t.apparent,
        t.items,
        t.errors,
        t.pending == 0
    )?;
    if !safe {
        out.write_all(b",\"")?;
        const HEX: &[u8; 16] = b"0123456789abcdef";
        for &b in raw {
            out.write_all(&[HEX[(b >> 4) as usize], HEX[(b & 15) as usize]])?;
        }
        out.write_all(b"\"")?;
    }
    out.write_all(b"]")
}
fn write_json(out: &mut impl EventSink, v: &Value) -> io::Result<()> {
    out.control(v)
}
fn wire_json(out: &mut impl Write, v: &Value) -> io::Result<()> {
    serde_json::to_writer(&mut *out, v)?;
    out.write_all(b"\n")
}
trait EventSink {
    fn needs_epoch_begin(&self) -> bool {
        true
    }
    fn command_space(&mut self) -> io::Result<()> {
        Ok(())
    }
    fn control(&mut self, v: &Value) -> io::Result<()>;
    fn begin(
        &mut self,
        view: u64,
        epoch: u64,
        request: u64,
        path: &Path,
        receipt: Option<(Key,u64)>,
    ) -> io::Result<()>;
    fn begin_rows(&mut self, view: u64, epoch: u64, request: u64) -> io::Result<()>;
    fn row(
        &mut self,
        node: u64,
        raw: &[u8],
        key: Key,
        dir: bool,
        excluded: bool,
        total: Totals,
        first: bool,
    ) -> io::Result<()>;
    fn end_rows(&mut self) -> io::Result<()>;
    fn flush(&mut self) -> io::Result<()>;
    fn export_chunk(&mut self, _view: u64, _request: u64, _bytes: &[u8]) -> io::Result<()> {
        Err(io::Error::other("native-only usage export"))
    }
    fn export_done(
        &mut self,
        _view: u64,
        _request: u64,
        _complete: bool,
        _message: Option<String>,
    ) -> io::Result<()> {
        Err(io::Error::other("native-only usage export"))
    }
}
impl<W: Write> EventSink for W {
    fn control(&mut self, v: &Value) -> io::Result<()> {
        wire_json(self, v)
    }
    fn begin(
        &mut self,
        view: u64,
        epoch: u64,
        request: u64,
        path: &Path,
        receipt: Option<(Key,u64)>,
    ) -> io::Result<()> {
        let mut event=json!({"type":"begin","version":PROTOCOL,"id":view,"epoch":epoch,"request":request,"path":path.to_string_lossy()});
        if let Some((key,token))=receipt {
            event["root_dev"]=json!(key.dev.to_string());event["root_ino"]=json!(key.ino.to_string());
            event["root_token"]=json!(token.to_string());
        }
        wire_json(self,&event)
    }
    fn begin_rows(&mut self, view: u64, epoch: u64, request: u64) -> io::Result<()> {
        write!(
            self,
            "{{\"type\":\"rows\",\"version\":{PROTOCOL},\"id\":{view},\"epoch\":{epoch},\"request\":{request},\"rows\":["
        )
    }
    fn row(
        &mut self,
        node: u64,
        raw: &[u8],
        _key: Key,
        dir: bool,
        excluded: bool,
        total: Totals,
        first: bool,
    ) -> io::Result<()> {
        if !first {
            self.write_all(b",")?;
        }
        write_row(self, node, raw, dir, excluded, total)
    }
    fn end_rows(&mut self) -> io::Result<()> {
        self.write_all(b"]}\n")
    }
    fn flush(&mut self) -> io::Result<()> {
        Write::flush(self)
    }
}
fn scheduler_channels(
    workers: usize,
) -> io::Result<(
    mpsc::SyncSender<Message>,
    mpsc::Receiver<Message>,
    mpsc::SyncSender<Job>,
)> {
    let (events, rx) = mpsc::sync_channel::<Message>(128);
    let (jobs, job_rx) = mpsc::sync_channel::<Job>(workers);
    let queue = Arc::new(Mutex::new(job_rx));
    for _ in 0..workers {
        let q = queue.clone();
        let e = events.clone();
        std::thread::Builder::new()
            .name("usage-enumerate".into())
            .spawn(move || worker(q, e))?;
    }
    Ok((events, rx, jobs))
}
fn worker_count() -> usize {
    std::thread::available_parallelism()
        .map_or(1, usize::from)
        .clamp(1, 8)
}
pub fn session() -> io::Result<()> {
    let workers = worker_count();
    let (events, rx, jobs) = scheduler_channels(workers)?;
    let input = events.clone();
    std::thread::spawn(move || {
        let mut stdin = io::stdin().lock();
        let mut line = Vec::with_capacity(4096);
        let mut oversized = false;
        loop {
            let Ok(buf) = stdin.fill_buf() else { break };
            if buf.is_empty() {
                break;
            }
            let end = buf
                .iter()
                .position(|&b| b == b'\n')
                .map_or(buf.len(), |i| i + 1);
            let finished = buf[end - 1] == b'\n';
            if !oversized {
                if line.len().saturating_add(end) > 64 * 1024 {
                    oversized = true;
                    line.clear();
                } else {
                    line.extend_from_slice(&buf[..end]);
                }
            }
            stdin.consume(end);
            if finished {
                if !oversized {
                    if let Ok(v) = serde_json::from_slice(&line) {
                        if input.send(Message::Command(v)).is_err() {
                            return;
                        }
                    }
                }
                line.clear();
                oversized = false;
            }
        }
        let _ = input.send(Message::Eof);
    });
    drop(events);
    let mut out = io::BufWriter::new(io::stdout().lock());
    run_engine(workers, rx, jobs, &mut out, None)
}
fn run_engine(
    workers: usize,
    rx: mpsc::Receiver<Message>,
    jobs: mpsc::SyncSender<Job>,
    out: &mut impl EventSink,
    stop: Option<&AtomicBool>,
) -> io::Result<()> {
    run_engine_from(Engine::with_budget(Budget::adaptive(), workers), rx, jobs, out, stop)
}
fn run_engine_from(
    mut engine: Engine,
    rx: mpsc::Receiver<Message>,
    jobs: mpsc::SyncSender<Job>,
    out: &mut impl EventSink,
    stop: Option<&AtomicBool>,
) -> io::Result<()> {
    let mut last = Instant::now();
    loop {
        engine.arena.check_retirement()?;
        engine.check_frontier()?;
        if stop.is_some_and(|s| s.load(Ordering::Acquire)) {
            return Ok(());
        }
        engine.claim(&jobs);
        engine.arena.check_retirement()?;
        let msg = if engine.dirty {
            rx.recv_timeout(Duration::from_millis(80).saturating_sub(last.elapsed()))
        } else {
            rx.recv().map_err(|_| mpsc::RecvTimeoutError::Disconnected)
        };
        match msg {
            Ok(Message::Eof) | Err(mpsc::RecvTimeoutError::Disconnected) => return Ok(()),
            Ok(Message::Command(v)) => {
                engine.command(v, out)?;
                engine.arena.check_retirement()?;
                out.flush()?;
            }
            Ok(Message::Native(Request::Export { view, request })) => {
                out.command_space()?;
                engine.export(view, request, out)?;
            }
            Ok(Message::Native(request)) => {
                out.command_space()?;
                let (command, path, expected) = request.into_command();
                engine.command_path(command, path, expected, out)?;
                engine.arena.check_retirement()?;
                out.flush()?;
            }
            Ok(Message::Resolved { id, epoch, result }) => {
                engine.inflight -= 1;
                engine.resolved(id, epoch, result, out)?;
            }
            Ok(Message::Chunk {
                token,
                generation,
                result,
            }) => {
                engine.inflight -= 1;
                engine.merge(token, generation, result)?;
            }
            Err(mpsc::RecvTimeoutError::Timeout) => {}
        }
        engine.arena.check_retirement()?;
        engine.check_frontier()?;
        engine.compact_frontier();
        if engine.dirty
            && (last.elapsed() >= Duration::from_millis(80)
                || engine.inflight == 0 && engine.frontier.is_empty() && engine.resolves.is_empty())
        {
            engine.publish(out)?;
            last = Instant::now();
        }
    }
}

/// Native frontend requests. Each view has a caller-assigned generation;
/// changing navigation supersedes old results without duplicate filesystem walks.
#[derive(Debug)]
pub enum Request {
    Subscribe {
        view: u64,
        request: u64,
        path: PathBuf,
        cross_mounts: bool,
        force: bool,
    },
    /// Navigate to a directory observed in an existing view. The raw path
    /// must be canonical and still identify the exact observed inode;
    /// replacement symlinks or directories cannot admit any child scan.
    SubscribeChecked {
        view: u64,
        request: u64,
        path: PathBuf,
        cross_mounts: bool,
        force: bool,
        dev: u64,
        ino: u64,
    },
    Pause {
        view: u64,
        request: u64,
    },
    Resume {
        view: u64,
        request: u64,
    },
    Stop {
        view: u64,
        request: u64,
    },
    Unsubscribe {
        view: u64,
        request: u64,
    },
    Invalidate {
        path: PathBuf,
        recursive: bool,
    },
    Export {
        view: u64,
        request: u64,
    },
}
impl Request {
    fn into_command(self) -> (Value, Option<PathBuf>, Option<Key>) {
        match self {
            Self::Subscribe {
                view,
                request,
                path,
                cross_mounts,
                force,
            } => (
                json!({"op":"subscribe","version":PROTOCOL,"id":view,"request":request,
                        "cross_mounts":cross_mounts,"force":force}),
                Some(path),
                None,
            ),
            Self::SubscribeChecked {
                view,
                request,
                path,
                cross_mounts,
                force,
                dev,
                ino,
            } => (
                json!({"op":"subscribe","version":PROTOCOL,"id":view,"request":request,"cross_mounts":cross_mounts,"force":force}),
                Some(path),
                Some(Key { dev, ino }),
            ),
            Self::Pause { view, request } => (
                json!({"op":"pause","id":view,"request":request}),
                None,
                None,
            ),
            Self::Resume { view, request } => (
                json!({"op":"resume","id":view,"request":request}),
                None,
                None,
            ),
            Self::Stop { view, request } => {
                (json!({"op":"stop","id":view,"request":request}), None, None)
            }
            Self::Unsubscribe { view, request } => (
                json!({"op":"unsubscribe","id":view,"request":request}),
                None,
                None,
            ),
            Self::Export { .. } => unreachable!("export dispatched by scheduler"),
            Self::Invalidate { path, recursive } => (
                json!({"op":"invalidate","recursive":recursive}),
                Some(path),
                None,
            ),
        }
    }
}
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Status {
    Scanning,
    Complete,
    Partial,
    Error,
    Paused,
    Stopped,
}
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Row {
    pub node: u64,
    pub name: OsString,
    pub dev: u64,
    pub ino: u64,
    pub directory: bool,
    pub allocated: u64,
    pub apparent: u64,
    pub items: u32,
    pub errors: u32,
    pub done: bool,
    pub excluded: bool,
}
#[derive(Debug)]
pub enum Event {
    ExportChunk {
        view: u64,
        request: u64,
        bytes: Vec<u8>,
    },
    ExportDone {
        view: u64,
        request: u64,
        complete: bool,
        message: Option<String>,
    },
    Begin {
        view: u64,
        request: u64,
        epoch: u64,
        path: PathBuf,
        root_identity: Option<(u64, u64)>,
    },
    Rows {
        view: u64,
        request: u64,
        epoch: u64,
        rows: Vec<Row>,
    },
    Remove {
        view: u64,
        request: u64,
        epoch: u64,
        node: u64,
    },
    State {
        view: u64,
        request: u64,
        epoch: u64,
        status: Status,
        message: Option<String>,
        errors: u32,
        diagnostics: Vec<UsageDiagnostic>,
    },
}
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UsageDiagnostic { pub node: u64, pub message: String }
struct ExportWriter<'a, S: EventSink> {
    sink: &'a mut S,
    view: u64,
    request: u64,
}
impl<S: EventSink> Write for ExportWriter<'_, S> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        for chunk in bytes.chunks(EXPORT_CHUNK) {
            self.sink.export_chunk(self.view, self.request, chunk)?;
        }
        Ok(bytes.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
struct NativeSink {
    events: mpsc::SyncSender<Event>,
    wake: Arc<Wake>,
    rows: Option<(u64, u64, u64, Vec<Row>)>,
}
impl NativeSink {
    fn send(&self, event: Event) -> io::Result<()> {
        self.events
            .send(event)
            .map_err(|_| io::Error::new(io::ErrorKind::BrokenPipe, "usage frontend closed"))?;
        signal_wake(&self.wake)
    }
}
#[cfg(target_os = "linux")]
fn signal_wake(wake: &Wake) -> io::Result<()> {
    let one = 1u64.to_ne_bytes();
    loop {
        let n = unsafe { libc::write(wake.as_raw_fd(), one.as_ptr().cast(), one.len()) };
        if n == 8 {
            return Ok(());
        }
        if n < 0 {
            let e = io::Error::last_os_error();
            if e.kind() == io::ErrorKind::Interrupted {
                continue;
            }
            if e.kind() == io::ErrorKind::WouldBlock {
                return Ok(());
            }
            return Err(e);
        }
        return Err(io::Error::other("short usage wake write"));
    }
}
impl EventSink for NativeSink {
    fn needs_epoch_begin(&self) -> bool {
        false
    }
    fn export_chunk(&mut self, view: u64, request: u64, bytes: &[u8]) -> io::Result<()> {
        debug_assert!(bytes.len() <= EXPORT_CHUNK);
        self.send(Event::ExportChunk {
            view,
            request,
            bytes: bytes.to_vec(),
        })
    }
    fn export_done(
        &mut self,
        view: u64,
        request: u64,
        complete: bool,
        message: Option<String>,
    ) -> io::Result<()> {
        self.send(Event::ExportDone {
            view,
            request,
            complete,
            message,
        })
    }
    fn command_space(&mut self) -> io::Result<()> {
        signal_wake(&self.wake)
    }
    fn control(&mut self, v: &Value) -> io::Result<()> {
        let malformed = || io::Error::other("invalid usage control event");
        let view = v["id"].as_u64().ok_or_else(malformed)?;
        let epoch = v["epoch"].as_u64().ok_or_else(malformed)?;
        let request = v["request"].as_u64().ok_or_else(malformed)?;
        let event = match v["type"].as_str() {
            Some("remove") => Event::Remove {
                view,
                request,
                epoch,
                node: v["node"].as_u64().ok_or_else(malformed)?,
            },
            Some("state") => {
                let status = match v["status"].as_str() {
                    Some("scanning") => Status::Scanning,
                    Some("complete") => Status::Complete,
                    Some("partial") => Status::Partial,
                    Some("error") => Status::Error,
                    Some("paused") => Status::Paused,
                    Some("stopped") => Status::Stopped,
                    _ => return Err(malformed()),
                };
                Event::State {
                    view,
                    request,
                    epoch,
                    status,
                    message: v["message"].as_str().map(str::to_owned),
                    errors: v["errors"].as_u64().unwrap_or(0).min(u32::MAX as u64) as u32,
                    diagnostics: v["diagnostics"].as_array().into_iter().flatten().filter_map(|d| Some(UsageDiagnostic { node:d["node"].as_u64()?, message:d["message"].as_str()?.to_owned() })).collect(),
                }
            }
            _ => return Err(malformed()),
        };
        self.send(event)
    }
    fn begin(
        &mut self,
        view: u64,
        epoch: u64,
        request: u64,
        path: &Path,
        receipt: Option<(Key,u64)>,
    ) -> io::Result<()> {
        self.send(Event::Begin {
            view,
            request,
            epoch,
            path: path.to_owned(),
            root_identity: receipt.map(|(key,_)| (key.dev, key.ino)),
        })
    }
    fn begin_rows(&mut self, view: u64, epoch: u64, request: u64) -> io::Result<()> {
        if self.rows.is_some() {
            return Err(io::Error::other("nested usage rows"));
        }
        self.rows = Some((view, epoch, request, Vec::with_capacity(ROW_BATCH)));
        Ok(())
    }
    fn row(
        &mut self,
        node: u64,
        raw: &[u8],
        key: Key,
        dir: bool,
        excluded: bool,
        total: Totals,
        _first: bool,
    ) -> io::Result<()> {
        let (_, _, _, rows) = self
            .rows
            .as_mut()
            .ok_or_else(|| io::Error::other("missing usage row batch"))?;
        if rows.len() >= ROW_BATCH {
            return Err(io::Error::other("usage batch limit"));
        }
        rows.push(Row {
            node,
            name: OsString::from_vec(raw.to_vec()),
            dev: key.dev,
            ino: key.ino,
            directory: dir,
            allocated: total.allocated,
            apparent: total.apparent,
            items: total.items,
            errors: total.errors,
            done: total.pending == 0,
            excluded,
        });
        Ok(())
    }
    fn end_rows(&mut self) -> io::Result<()> {
        let (view, epoch, request, rows) = self
            .rows
            .take()
            .ok_or_else(|| io::Error::other("missing usage rows"))?;
        self.send(Event::Rows {
            view,
            request,
            epoch,
            rows,
        })
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
/// One scheduler shared by all views in this process. Dropping it cancels
/// requests, releases bounded output backpressure, and closes worker queues.
/// Frontends poll the wake FD and drain events without a periodic idle timer.
pub struct Session {
    commands: mpsc::SyncSender<Message>,
    events: Option<mpsc::Receiver<Event>>,
    wake: Arc<Wake>,
    stop: Arc<AtomicBool>,
}
#[cfg(target_os = "linux")]
fn create_wake() -> io::Result<Wake> {
    let fd = unsafe { libc::eventfd(0, libc::EFD_NONBLOCK | libc::EFD_CLOEXEC) };
    if fd < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(unsafe { OwnedFd::from_raw_fd(fd) })
}

impl Session {
    pub fn new() -> io::Result<Self> {
        Self::with_threads(worker_count())
    }
    /// Explicit CLI worker-count override. All views still share this one
    /// bounded pool; no separate executor is created for a rescan or child.
    pub fn with_threads(workers: usize) -> io::Result<Self> {
        if !(1..=128).contains(&workers) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "usage worker count must be between 1 and 128",
            ));
        }
        let wake = Arc::new(create_wake()?);
        let stop = Arc::new(AtomicBool::new(false));
        let (commands, requests, jobs) = scheduler_channels(workers)?;
        let (events, rx) = mpsc::sync_channel(32);
        let mut sink = NativeSink {
            events,
            wake: wake.clone(),
            rows: None,
        };
        let stopped = stop.clone();
        let exit_wake = wake.clone();
        std::thread::Builder::new()
            .name("usage-scheduler".into())
            .spawn(move || {
                let _ = run_engine(workers, requests, jobs, &mut sink, Some(&stopped));
                drop(sink);
                let _ = signal_wake(&exit_wake);
            })?;
        Ok(Self {
            commands,
            events: Some(rx),
            wake,
            stop,
        })
    }
    pub fn try_send(&self, request: Request) -> Result<(), mpsc::TrySendError<Request>> {
        self.commands
            .try_send(Message::Native(request))
            .map_err(|error| match error {
                mpsc::TrySendError::Full(Message::Native(request)) => {
                    mpsc::TrySendError::Full(request)
                }
                mpsc::TrySendError::Disconnected(Message::Native(request)) => {
                    mpsc::TrySendError::Disconnected(request)
                }
                _ => unreachable!("native command sender only sends requests"),
            })
    }
    pub fn try_recv(&self) -> Result<Event, mpsc::TryRecvError> {
        self.events
            .as_ref()
            .ok_or(mpsc::TryRecvError::Disconnected)?
            .try_recv()
    }
    pub fn recv_timeout(&self, timeout: Duration) -> Result<Event, mpsc::RecvTimeoutError> {
        self.events
            .as_ref()
            .ok_or(mpsc::RecvTimeoutError::Disconnected)?
            .recv_timeout(timeout)
    }
    pub fn wake_fd(&self) -> BorrowedFd<'_> {
        self.wake.as_fd()
    }
    pub fn event_fd(&self) -> BorrowedFd<'_> {
        self.wake_fd()
    }
    #[cfg(not(target_os = "linux"))]
    pub fn drain_wake(&self) -> io::Result<()> {
        drain_wake(&self.wake)
    }
    #[cfg(target_os = "linux")]
    pub fn drain_wake(&self) -> io::Result<()> {
        let mut count = [0u8; 8];
        loop {
            let n = unsafe {
                libc::read(
                    self.wake.as_raw_fd(),
                    count.as_mut_ptr().cast(),
                    count.len(),
                )
            };
            if n == 8 {
                return Ok(());
            }
            if n < 0 {
                let e = io::Error::last_os_error();
                if e.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                if e.kind() == io::ErrorKind::WouldBlock {
                    return Ok(());
                }
                return Err(e);
            }
            return Err(io::Error::other("short usage wake read"));
        }
    }
    pub fn drain_wakeup(&self) -> io::Result<()> {
        self.drain_wake()
    }
}
impl Drop for Session {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Release);
        drop(self.events.take()); // unblock a scheduler waiting on output
        let _ = self.commands.try_send(Message::Eof);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::{fd::AsRawFd, unix::ffi::OsStringExt};

    static FIXTURE_SERIAL: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    struct Fixture(PathBuf);
    impl Fixture {
        fn new() -> Self {
            let dir = Path::new(env!("CARGO_MANIFEST_DIR"))
                .parent()
                .unwrap()
                .join(".tmp");
            fs::create_dir_all(&dir).unwrap();
            let nonce = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos();
            Self::unique(&dir, nonce, &FIXTURE_SERIAL)
        }
        fn unique(dir: &Path, nonce: u128, serial: &std::sync::atomic::AtomicU64) -> Self {
            loop {
                let sequence = serial.fetch_add(1, Ordering::Relaxed);
                let p = dir.join(format!("usage-test-{}-{nonce}-{sequence}", std::process::id()));
                match fs::create_dir(&p) {
                    Ok(()) => return Self(p),
                    Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                    Err(e) => panic!("cannot create owned usage fixture: {e}"),
                }
            }
        }
    }
    #[test]
    fn concurrent_usage_fixtures_with_same_clock_never_reuse_existing_directory() {
        let root = Fixture::new();
        let nonce = 7;
        let occupied = root.0.join(format!("usage-test-{}-{nonce}-0", std::process::id()));
        fs::create_dir(&occupied).unwrap();
        fs::write(occupied.join("original"), b"untouched").unwrap();
        let serial = std::sync::atomic::AtomicU64::new(0);
        let children = std::thread::scope(|scope| {
            let mut workers = Vec::new();
            for _ in 0..4 {
                workers.push(scope.spawn(|| Fixture::unique(&root.0, nonce, &serial)));
            }
            workers.into_iter().map(|worker| worker.join().unwrap()).collect::<Vec<_>>()
        });
        let paths = children.iter().map(|child| &child.0).collect::<HashSet<_>>();
        assert_eq!(paths.len(), children.len());
        assert!(children.iter().all(|child| child.0 != occupied && child.0.is_dir()));
        assert_eq!(fs::read(occupied.join("original")).unwrap().as_slice(), b"untouched");
        drop(paths);
        drop(children);
        assert_eq!(fs::read_dir(&root.0).unwrap().count(), 1);
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }
    fn expand_events(out: &[u8]) -> Vec<Value> {
        let mut events = Vec::new();
        for line in out.split(|&x| x == b'\n').filter(|l| !l.is_empty()) {
            let v: Value = serde_json::from_slice(line).unwrap();
            if v["type"] != "rows" {
                events.push(v);
                continue;
            }
            assert_eq!(v["version"], PROTOCOL);
            let rows = v["rows"].as_array().unwrap();
            assert!(rows.len() <= ROW_BATCH && !rows.is_empty());
            for r in rows {
                let fields = r.as_array().unwrap();
                assert!(matches!(fields.len(), 10 | 11));
                let mut row = json!({"type":"row","id":v["id"],"request":v["request"],"epoch":v["epoch"],"node":r[0],"name":r[1],"dir":r[2],"allocated":r[3],"apparent":r[4],"items":r[5],"errors":r[6],"done":r[7],"safe":r[8],"excluded":r[9]});
                if fields.len() == 11 {
                    row["name_hex"] = r[10].clone();
                }
                events.push(row);
            }
        }
        events
    }
    struct Harness {
        e: Engine,
        tx: mpsc::SyncSender<Job>,
        rx: mpsc::Receiver<Job>,
        out: Vec<u8>,
        opened: HashMap<PathBuf, usize>,
    }
    impl Harness {
        fn new(limit: usize) -> Self {
            let (tx, rx) = mpsc::sync_channel(2);
            Self {
                e: Engine::new(limit, 2),
                tx,
                rx,
                out: Vec::new(),
                opened: HashMap::new(),
            }
        }
        fn subscribe(&mut self, id: u64, path: &Path, cross: bool, request: u64) {
            self.command(json!({"op":"subscribe","version":PROTOCOL,"id":id,"path":path.to_str().unwrap(),"cross_mounts":cross,"request":request}));
        }
        fn command(&mut self, v: Value) {
            self.e.command(v, &mut self.out).unwrap();
        }
        fn step(&mut self) -> bool {
            self.e.claim(&self.tx);
            let Ok(job) = self.rx.try_recv() else {
                return false;
            };
            self.e.inflight -= 1;
            match job {
                Job::Resolve {
                    id,
                    epoch,
                    path,
                    expected,
                } => self
                    .e
                    .resolved(id, epoch, resolve(path, expected), &mut self.out)
                    .unwrap(),
                Job::Scan {
                    token,
                    generation,
                    path,
                    key,
                    cursor,
                } => {
                    if cursor.is_none() {
                        *self.opened.entry(path.clone()).or_default() += 1;
                    }
                    let chunk = enumerate(&path, key, cursor);
                    self.e.merge(token, generation, chunk).unwrap();
                }
            }
            self.e.publish(&mut self.out).unwrap();
            true
        }
        fn drain(&mut self) {
            for _ in 0..100000 {
                if !self.step() {
                    self.e.publish(&mut self.out).unwrap();
                    return;
                }
            }
            panic!("usage scheduler didn't settle");
        }
        fn events(&self) -> Vec<Value> {
            expand_events(&self.out)
        }
        fn rows(&self, id: u64) -> HashMap<String, Value> {
            let mut result = HashMap::new();
            let mut names: HashMap<u64, String> = HashMap::new();
            for event in self.events() {
                if event["id"].as_u64() != Some(id) {
                    continue;
                }
                match event["type"].as_str() {
                    Some("begin") => {
                        result.clear();
                        names.clear();
                    }
                    Some("row") => {
                        let name = event["name"].as_str().unwrap().to_owned();
                        names.insert(event["node"].as_u64().unwrap(), name.clone());
                        result.insert(name, event);
                    }
                    Some("remove") => {
                        if let Some(name) = names.remove(&event["node"].as_u64().unwrap()) {
                            result.remove(&name);
                        }
                    }
                    _ => {}
                }
            }
            result
        }
        fn state(&self, id: u64) -> String {
            self.events()
                .into_iter()
                .filter(|v| v["id"].as_u64() == Some(id) && v["type"] == "state")
                .last()
                .unwrap()["status"]
                .as_str()
                .unwrap()
                .to_owned()
        }
    }

    #[test]
    fn actual_denied_descendant_is_partial_and_readable_sibling_finishes() {
        use std::os::unix::fs::PermissionsExt;
        let f=Fixture::new(); let root=fs::canonicalize(&f.0).unwrap();
        let denied=root.join("denied"); let readable=root.join("readable");
        fs::create_dir(&denied).unwrap(); fs::create_dir(&readable).unwrap();
        fs::write(denied.join("unseen"),b"inaccessible").unwrap();
        fs::write(readable.join("known"),vec![1; 8192]).unwrap();
        fs::set_permissions(&denied,fs::Permissions::from_mode(0)).unwrap();
        // The actual OS denial is a precondition, never accept a root run as
        // evidence of unreadability; the fixture is restored before asserting.
        let denied_error=fs::read_dir(&denied).err();
        if denied_error.is_none() { fs::set_permissions(&denied,fs::Permissions::from_mode(0o700)).unwrap(); panic!("run permission fixture as an ordinary user"); }
        let mut h=Harness::new(MAX_CACHE); h.subscribe(1,&root,false,1); h.drain();
        h.subscribe(2,&denied,false,2); h.drain();
        fs::set_permissions(&denied,fs::Permissions::from_mode(0o700)).unwrap();
        assert_eq!(denied_error.unwrap().raw_os_error(),Some(libc::EACCES));
        assert_eq!(h.state(1),"partial"); assert_eq!(h.state(2),"error");
        let rows=h.rows(1); assert_eq!(rows["denied"]["errors"],1); assert_eq!(rows["readable"]["errors"],0);
        assert_eq!(rows["readable"]["done"],true); assert!(rows["readable"]["apparent"].as_u64().unwrap()>=8192);
        let event=h.events().into_iter().filter(|v|v["type"]=="state"&&v["id"]==1).last().unwrap();
        let message=event["message"].as_str().unwrap();
        assert!(message.contains("Read directory")&&message.contains("denied")&&message.contains("os error 13"),"{message}");
        let detail=&event["diagnostics"][0]; assert_eq!(detail["node"],rows["denied"]["node"]);
        assert!(detail["message"].as_str().unwrap().contains("os error 13"));
        h.subscribe(3,&readable,false,3); h.drain(); assert_eq!(h.state(3),"complete");
    }

    #[test]
    fn warmed_unreadable_path_excludes_stale_bytes_and_restores_same_identity_on_refresh() {
        use std::os::unix::fs::PermissionsExt;
        let f=Fixture::new(); let root=fs::canonicalize(&f.0).unwrap();
        let denied=root.join("later-denied"); fs::create_dir(&denied).unwrap();
        fs::write(denied.join("old"),vec![1;32768]).unwrap(); fs::write(root.join("known"),b"visible").unwrap();
        let mut h=Harness::new(MAX_CACHE); h.subscribe(1,&root,false,1); h.drain();
        let initial=h.rows(1)["later-denied"].clone();
        let child=h.e.arena.lookup(&denied.join("old")).unwrap(); let child_token=h.e.arena.token(child);
        assert!(initial["apparent"].as_u64().unwrap()>=32768);
        fs::set_permissions(&denied,fs::Permissions::from_mode(0)).unwrap();
        let os_denied=fs::read_dir(&denied).is_err();
        h.command(json!({"op":"subscribe","version":PROTOCOL,"id":1,"request":2,"path":root,"cross_mounts":false,"force":true})); h.drain();
        let inaccessible=h.rows(1)["later-denied"].clone(); let partial=h.state(1);
        fs::set_permissions(&denied,fs::Permissions::from_mode(0o700)).unwrap();
        assert!(os_denied,"run permission fixture as ordinary user");
        assert_eq!(partial,"partial"); assert_eq!(inaccessible["errors"],1);
        assert!(inaccessible["apparent"].as_u64().unwrap()<32768,"stale cached byte overestimate: {inaccessible}");
        assert_eq!(h.e.arena.live(child_token),Some(child));
        assert!(h.e.arena.node(child).flags & UNOBSERVED != 0);
        h.command(json!({"op":"subscribe","version":PROTOCOL,"id":1,"request":3,"path":root,"cross_mounts":false,"force":true})); h.drain();
        assert_eq!(h.state(1),"complete"); assert_eq!(h.rows(1)["later-denied"]["apparent"],initial["apparent"]);
        assert_eq!(h.e.arena.live(child_token),Some(child)); assert_eq!(h.e.arena.node(child).flags&UNOBSERVED,0);
    }

    #[test]
    fn actual_disappearing_directory_reports_enoent_and_partial_sibling() {
        let f=Fixture::new(); let root=fs::canonicalize(&f.0).unwrap();
        let lost=root.join("lost"); fs::create_dir(&lost).unwrap();
        fs::write(root.join("known"),b"known bytes").unwrap();
        let mut h=Harness::new(MAX_CACHE); h.subscribe(1,&root,false,1);
        assert!(h.step()); assert!(h.step()); // resolve and list root, child queued
        fs::remove_dir(&lost).unwrap(); h.drain();
        assert_eq!(h.state(1),"partial");
        let event=h.events().into_iter().filter(|v|v["type"]=="state"&&v["id"]==1).last().unwrap();
        let message=event["message"].as_str().unwrap();
        assert!(message.contains("Open directory")&&message.contains("lost")&&message.contains("os error 2"),"{message}");
        assert_eq!(h.rows(1)["known"]["errors"],0);
    }

    #[test]
    fn actual_injected_io_error_is_not_mislabeled_as_permission_skip() {
        let f=Fixture::new(); let root=fs::canonicalize(&f.0).unwrap();
        let detail=scan_error("Read directory",&root,&io::Error::from_raw_os_error(libc::EIO));
        assert!(detail.severe && detail.message.contains("os error 5"));
        // Inject exactly the worker errno at its typed result boundary; this
        // is a fault-injection test, not evidence of a physical drive fault.
        let mut h=Harness::new(MAX_CACHE); h.subscribe(1,&root,false,1); assert!(h.step());
        h.e.claim(&h.tx); let Job::Scan{token,generation,..}=h.rx.try_recv().unwrap() else {panic!("scan job")}; h.e.inflight-=1;
        h.e.merge(token,generation,ListingChunk{names:vec![],entries:vec![],errors:1,cursor:None,finished:true,fatal:Some(detail.message.clone()),diagnostics:vec![detail],directory_meta:None,opened_membership:None}).unwrap();
        h.e.publish(&mut h.out).unwrap(); assert_eq!(h.state(1),"error");
        assert!(h.events().iter().any(|v|v["type"]=="state"&&v["message"].as_str().is_some_and(|m|m.contains("os error 5"))));
    }

    #[test]
    fn saturated_permission_samples_cannot_hide_later_serious_errno_or_scope() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap(); e.arena.root=Some(root);
        for n in 0..MAX_ERROR_SAMPLES {
            let name=format!("denied-{n:03}");
            let id=e.arena.allocate(root,name.as_bytes(),fake_meta(1,2+n as u64,true,false,1)).unwrap();
            e.arena.add_child(root,id,false); e.arena.set_state(id,Listing::Error,1);
            let path=e.arena.path(id); let token=e.arena.token(id); let generation=e.arena.directory(id).generation;
            e.remember_diagnostic(token,generation,scan_error("Read directory",&path,&io::Error::from_raw_os_error(libc::EACCES)));
        }
        assert_eq!(e.fatal.values().map(|(_, s)|s.len()).sum::<usize>(),MAX_ERROR_SAMPLES);
        let other=e.arena.allocate(root,b"vanished",fake_meta(1,1000,true,false,1)).unwrap(); e.arena.add_child(root,other,false); e.arena.set_state(other,Listing::Error,1);
        e.remember_diagnostic(e.arena.token(other),e.arena.directory(other).generation,scan_error("Open directory",&e.arena.path(other),&io::Error::from_raw_os_error(libc::ENOENT)));
        let fault=e.arena.allocate(root,b"faulted-mount",fake_meta(2,1001,true,false,1)).unwrap(); e.arena.add_child(root,fault,false);
        e.arena.set_state(root,Listing::Done,0); e.arena.prepare(fault);
        let token=e.arena.token(fault); let generation=e.arena.directory(fault).generation;
        e.arena.directory_mut(fault).inflight=true; e.work.insert(token); e.inflight=1;
        let actual=scan_error("Read directory",&e.arena.path(fault),&io::Error::from_raw_os_error(libc::EIO));
        let second=scan_error("Index entry",&e.arena.path(fault).join("not-indexed"),&io::Error::other("usage scan could not safely grow its cache with available memory"));
        // Inject two distinct serious worker failures after the bounded
        // permission sample pool is full; counts do not depend on sampling.
        e.merge(token,generation,ListingChunk{names:vec![],entries:vec![],errors:2,cursor:None,finished:true,fatal:Some(second.message.clone()),diagnostics:vec![actual,second],directory_meta:None,opened_membership:None}).unwrap();
        let (same,all)=e.arena.totals(root);
        assert_eq!(same.errors,MAX_ERROR_SAMPLES as u32+1);
        assert_eq!(all.errors,MAX_ERROR_SAMPLES as u32+3);
        assert_eq!(e.serious.get(&token),Some(&generation));
        assert_eq!(std::mem::size_of::<Node>(),36);assert_eq!(std::mem::size_of::<Totals>(),32);
        let (severe,message,_)=e.error_summary(root,true,all.errors); let message=message.unwrap();
        assert!(severe && message.contains("faulted-mount") && message.contains("os error 5") && message.contains("available memory") && message.contains("os error 13") && message.contains("os error 2"),"{message}");
        assert_eq!(e.fatal.values().map(|(_,s)|s.len()).sum::<usize>(),MAX_ERROR_SAMPLES);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:false,force_pending:false,mode:Mode::Active,revision:0,status:"scanning",reset:true});
        let mut out=Vec::new(); e.publish(&mut out).unwrap();
        let state=String::from_utf8(out).unwrap().lines().map(|line|serde_json::from_str::<Value>(line).unwrap()).find(|v|v["type"]=="state").unwrap();
        assert_eq!(state["status"],"error"); assert_eq!(state["errors"],all.errors);
        let fault_row=state["diagnostics"].as_array().unwrap().iter().find(|d|d["node"]==token).unwrap();
        assert!(fault_row["message"].as_str().unwrap().contains("os error 5")&&fault_row["message"].as_str().unwrap().contains("available memory"));
        println!("USAGE_DIAGNOSTIC_UI_STATE {state}");
        let (severe,message,_)=e.error_summary(root,false,same.errors); let message=message.unwrap();
        assert!(!severe && !message.contains("os error 5") && message.contains("os error 2"),"{message}");
        // Losing textual evidence cannot downgrade a severe result; reset
        // correctly removes aggregate severity when the directory recovers.
        e.remove_diagnostics(token); assert!(e.error_summary(root,true,all.errors).0);
        e.arena.reset_listing(fault); e.arena.set_state(fault,Listing::Done,0);
        assert!(!e.error_summary(root,true,e.arena.totals(root).1.errors).0);
        e.publish(&mut Vec::new()).unwrap(); assert!(e.serious.is_empty());
    }

    #[test]
    fn properties_summary_shares_scan_deduplicates_and_unsubscribes() {
        let f = Fixture::new();
        let root = fs::canonicalize(&f.0).unwrap();
        let nested = root.join("nested");
        fs::create_dir(&nested).unwrap();
        let data = root.join("regular");
        let payload = nested.join("payload");
        let link = root.join("alias");
        fs::write(&data,b"abc").unwrap();
        fs::hard_link(&data,nested.join("same-inode")).unwrap();
        fs::write(&payload,b"payload").unwrap();
        std::os::unix::fs::symlink(&root,&link).unwrap();
        let meta = fs::symlink_metadata(&root).unwrap();
        let summary = |id, request, dev, ino| json!({
            "op":"subscribe","version":PROTOCOL,"id":id,"request":request,"path":root,
            "cross_mounts":true,"force":true,"summary_only":true,
            "expected_dev":u64::to_string(&dev),"expected_ino":u64::to_string(&ino)
        });
        let amounts = [&nested,&data,&payload,&link].map(|path| {
            let m=fs::symlink_metadata(path).unwrap();
            (m.len(),m.blocks()*512)
        });
        let expected = (amounts.iter().map(|x|x.0).sum::<u64>(),amounts.iter().map(|x|x.1).sum::<u64>());
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1,&root,true,1);
        h.command(summary(2,1,meta.dev(),meta.ino()));
        h.drain();
        let events=h.events();
        let updates:Vec<_>=events.iter().filter(|v|v["id"]==2&&v["type"]=="summary").collect();
        assert!(updates.iter().any(|v|v["status"]=="scanning"));
        let final_total=updates.last().unwrap();
        assert_eq!(final_total["status"],"complete");
        assert_eq!(final_total["apparent"],expected.0.to_string());
        assert_eq!(final_total["allocated"],expected.1.to_string());
        assert_eq!(final_total["items"],5);
        assert_eq!(final_total["errors"],0);
        assert!(!events.iter().any(|v|v["id"]==2&&(v["type"]=="row"||v["type"]=="remove")));
        assert_eq!(h.opened[&root],1);
        assert_eq!(h.opened[&nested],1);
        assert!(!h.opened.contains_key(&link));
        let rows=h.rows(1);
        assert_eq!(rows.values().map(|r|r["apparent"].as_u64().unwrap()).sum::<u64>(),expected.0);
        // A mismatched snapshot identity must never enumerate a replacement.
        h.command(summary(3,1,meta.dev(),meta.ino().wrapping_add(1)));
        h.drain();
        assert_eq!(h.state(3),"error");
        assert_eq!(h.opened[&root],1);
        h.command(json!({"op":"unsubscribe","id":2,"request":1}));
        // A new dialog after completion requests a current tree; changing a
        // nested file may not change the selected root's membership stamp.
        fs::write(&payload,b"payload grew").unwrap();
        h.command(summary(4,1,meta.dev(),meta.ino()));
        assert!(h.step());
        let updates=h.events().iter().filter(|v|v["id"]==4&&v["type"]=="summary").count();
        assert!(updates>0);
        h.command(json!({"op":"unsubscribe","id":4,"request":1}));
        h.drain();
        assert_eq!(h.events().iter().filter(|v|v["id"]==4&&v["type"]=="summary").count(),updates);
        // Removing only the Properties demand leaves the existing scan
        // subscriber alive and completed, including the changed nested file.
        assert_eq!(h.state(1),"complete");
        assert_eq!(h.rows(1).values().map(|r|r["apparent"].as_u64().unwrap()).sum::<u64>(),expected.0+5);
    }

    #[test]
    fn parent_properties_refresh_preserves_partially_completed_child_scan() {
        let fixture = Fixture::new();
        let root = fs::canonicalize(&fixture.0).unwrap();
        let child = root.join("child");
        let a = child.join("a");
        let b = child.join("b");
        let stale = root.join("stale");
        for path in [&a, &b, &stale] {
            fs::create_dir_all(path).unwrap();
            fs::write(path.join("file"), b"x").unwrap();
        }
        let mut h = Harness::new(MAX_CACHE);
        // Cache a separate, now stale subtree with no active subscriber.
        h.subscribe(1, &stale, true, 1);
        h.drain();
        h.command(json!({"op":"unsubscribe","id":1,"request":1}));
        fs::write(stale.join("file"), b"fresh payload").unwrap();
        h.subscribe(2, &child, true, 2);
        assert!(h.step()); // resolver
        assert!(h.step()); // child listing admits both subdirectories
        assert!(h.step()); // one complete child, other remains in flight
        assert_eq!(h.state(2), "scanning");
        let finished = [&a,&b].into_iter().find(|path| {
            h.e.arena.lookup(path).is_some_and(|id| h.e.arena.directory(id).state == Listing::Done)
        }).unwrap();
        assert_eq!(h.opened.get(finished), Some(&1));
        let root_meta = fs::symlink_metadata(&root).unwrap();
        h.command(json!({"op":"subscribe","version":PROTOCOL,"id":3,"request":3,
            "path":root,"cross_mounts":true,"force":true,"summary_only":true,
            "expected_dev":root_meta.dev().to_string(),"expected_ino":root_meta.ino().to_string()}));
        // Resolve the new parent before the other in-flight child returns.
        // This deliberately chooses a valid worker completion order instead
        // of relying on filesystem enumeration order or thread timing.
        let Job::Resolve { id, epoch, path, expected } = h.e.resolves.pop_front().unwrap()
            else { panic!("expected parent resolver") };
        h.e.resolved(id, epoch, resolve(path, expected), &mut h.out).unwrap();
        assert_eq!(h.e.arena.directory(h.e.arena.lookup(finished).unwrap()).state, Listing::Done);
        h.drain();
        assert_eq!(h.state(2), "complete");
        for path in [&root,&child,&a,&b] {
            assert_eq!(h.opened.get(path), Some(&1), "{path:?}");
        }
        assert_eq!(h.opened.get(&stale), Some(&2));
        let paths = [&child,&a,&b,&stale].into_iter().map(|p|p.to_path_buf())
            .chain([a.join("file"),b.join("file"),stale.join("file")]);
        let amounts = paths.map(|p| { let m=fs::symlink_metadata(p).unwrap();(m.len(),m.blocks()*512) })
            .fold((0u64,0u64),|(a,b),(x,y)|(a+x,b+y));
        let events=h.events();
        let total=events.iter().filter(|v|v["id"]==3&&v["type"]=="summary").last().unwrap();
        assert_eq!(total["status"],"complete");
        assert_eq!(total["apparent"],amounts.0.to_string());
        assert_eq!(total["allocated"],amounts.1.to_string());
        assert_eq!(total["items"],7);
        assert_eq!(total["errors"],0);
    }

    #[test]
    fn checked_native_navigation_rejects_symlink_or_replacement_before_scan() {
        let fixture = Fixture::new();
        let root = fs::canonicalize(&fixture.0).unwrap();
        let selected = root.join("selected");
        let renamed = root.join("renamed");
        fs::create_dir(&selected).unwrap();
        fs::write(selected.join("expected"), b"ok").unwrap();
        let meta = fs::symlink_metadata(&selected).unwrap();
        let key = Key {
            dev: meta.dev(),
            ino: meta.ino(),
        };
        let mut harness = Harness::new(MAX_CACHE);
        // Even a symlink to the exact original directory must fail closed.
        fs::rename(&selected, &renamed).unwrap();
        std::os::unix::fs::symlink(&renamed, &selected).unwrap();
        let checked = |request| Request::SubscribeChecked {
            view: 1,
            request,
            path: selected.clone(),
            cross_mounts: false,
            force: false,
            dev: key.dev,
            ino: key.ino,
        };
        for request in [1, 2] {
            if request == 2 {
                fs::remove_file(&selected).unwrap();
                fs::create_dir(&selected).unwrap();
                fs::write(selected.join("wrong"), b"not admitted").unwrap();
            }
            let (command, path, expected) = checked(request).into_command();
            harness
                .e
                .command_path(command, path, expected, &mut harness.out)
                .unwrap();
            harness.drain();
            assert_eq!(harness.state(1), "error");
            assert!(
                harness.opened.is_empty(),
                "checked failure queued a listing"
            );
            assert!(harness.rows(1).is_empty());
        }
        // Restore the actual observed object, then the checked request works.
        fs::remove_dir_all(&selected).unwrap();
        fs::rename(&renamed, &selected).unwrap();
        let (command, path, expected) = checked(3).into_command();
        harness
            .e
            .command_path(command, path, expected, &mut harness.out)
            .unwrap();
        harness.drain();
        assert_eq!(harness.state(1), "complete");
        assert_eq!(harness.opened.get(&selected), Some(&1));
        assert!(harness.rows(1).contains_key("expected"));
        assert!(!harness.rows(1).contains_key("wrong"));
    }

    #[test]
    fn typed_session_keeps_raw_names_identity_and_shared_view_totals() {
        let fixture = Fixture::new();
        let root = &fixture.0;
        let child = root.join("child");
        fs::create_dir(&child).unwrap();
        let raw = OsString::from_vec(b"raw-\xff".to_vec());
        let file = child.join(&raw);
        fs::write(&file, b"sample").unwrap();
        fs::hard_link(&file, root.join("hardlink")).unwrap();
        std::os::unix::fs::symlink(&file, child.join("symlink")).unwrap();
        fs::write(child.join("ordinary"), b"ordinary").unwrap();
        let session = Session::new().unwrap();
        for (view, request, path) in [(1, 11, root.clone()), (2, 22, child.clone())] {
            session
                .try_send(Request::Subscribe {
                    view,
                    request,
                    path,
                    cross_mounts: false,
                    force: false,
                })
                .unwrap();
        }
        let mut fd = libc::pollfd {
            fd: session.wake_fd().as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        assert_eq!(unsafe { libc::poll(&mut fd, 1, 5000) }, 1);
        session.drain_wake().unwrap();
        let mut rows = HashMap::<u64, HashMap<OsString, Row>>::new();
        let mut done = HashSet::new();
        let deadline = Instant::now() + Duration::from_secs(10);
        while done.len() != 2 {
            assert!(Instant::now() < deadline);
            match session.recv_timeout(Duration::from_secs(1)).unwrap() {
                Event::Rows {
                    view, rows: batch, ..
                } => {
                    for row in batch {
                        rows.entry(view).or_default().insert(row.name.clone(), row);
                    }
                }
                Event::State {
                    view,
                    status: Status::Complete,
                    ..
                } => {
                    done.insert(view);
                }
                Event::State {
                    status: Status::Error,
                    message,
                    ..
                } => panic!("typed scan failed: {message:?}"),
                _ => {}
            }
        }
        let observed = &rows[&2][&raw];
        let metadata = fs::symlink_metadata(&file).unwrap();
        assert_eq!(
            (observed.dev, observed.ino),
            (metadata.dev(), metadata.ino())
        );
        let ordinary = &rows[&2][OsStr::new("ordinary")];
        let metadata = fs::symlink_metadata(child.join("ordinary")).unwrap();
        assert_eq!(
            (ordinary.dev, ordinary.ino),
            (metadata.dev(), metadata.ino())
        );
        let expected = fs::symlink_metadata(&child).unwrap().blocks() * 512
            + [&file, &child.join("ordinary"), &child.join("symlink")]
                .iter()
                .map(|p| fs::symlink_metadata(p).unwrap().blocks() * 512)
                .sum::<u64>();
        assert_eq!(
            rows[&1].values().map(|x| x.allocated).sum::<u64>(),
            expected
        );
        // Export uses the existing settled tree, exact own metadata and
        // deduplicated hardlinks; the symlink remains non-regular.
        session
            .try_send(Request::Export {
                view: 1,
                request: 11,
            })
            .unwrap();
        let mut exported = Vec::new();
        loop {
            assert!(Instant::now() < deadline);
            match session.recv_timeout(Duration::from_secs(1)).unwrap() {
                Event::ExportChunk {
                    view: 1,
                    request: 11,
                    bytes,
                } => {
                    assert!(bytes.len() <= EXPORT_CHUNK);
                    exported.extend(bytes);
                }
                Event::ExportDone {
                    view: 1,
                    request: 11,
                    complete,
                    message,
                } => {
                    assert!(complete, "{message:?}");
                    break;
                }
                _ => {}
            }
        }
        let exported: Value = serde_json::from_slice(&exported).unwrap();
        assert_eq!(exported[0], 1);
        assert_eq!(exported[1], 2);
        let mut stack = vec![&exported[3]];
        let mut bytes = 0u64;
        let mut nonreg = 0;
        while let Some(value) = stack.pop() {
            if let Some(children) = value.as_array() {
                stack.extend(children);
            } else {
                bytes += value["dsize"].as_u64().unwrap();
                nonreg += u32::from(value["notreg"] == true);
            }
        }
        assert_eq!(
            bytes,
            expected + fs::symlink_metadata(root).unwrap().blocks() * 512
        );
        assert_eq!(nonreg, 1);
        // A stale pause cannot cancel the current navigation epoch.
        session
            .try_send(Request::Pause {
                view: 2,
                request: 21,
            })
            .unwrap();
        session
            .try_send(Request::Subscribe {
                view: 2,
                request: 23,
                path: child,
                cross_mounts: false,
                force: false,
            })
            .unwrap();
        loop {
            assert!(Instant::now() < deadline);
            match session.recv_timeout(Duration::from_secs(1)).unwrap() {
                Event::State {
                    view: 2,
                    request: 23,
                    status: Status::Complete,
                    ..
                } => break,
                Event::State {
                    view: 2,
                    status: Status::Paused,
                    ..
                } => panic!("stale pause canceled view"),
                _ => {}
            }
        }
    }

    #[test]
    fn overlapping_roots_share_cursor_and_completed_children() {
        let f = Fixture::new();
        let a = f.0.join("a");
        let b = f.0.join("b");
        let sub = a.join("sub");
        fs::create_dir_all(&sub).unwrap();
        fs::create_dir(&b).unwrap();
        for i in 0..700 {
            fs::write(a.join(format!("f{i:04}")), b"x").unwrap();
        }
        fs::write(sub.join("nested"), b"12345").unwrap();
        fs::write(b.join("other"), b"z").unwrap();
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &a, false, 11);
        assert!(h.step()); // resolver
        assert!(h.step()); // first child chunk, cursor retained
        assert_eq!(h.opened[&a], 1);
        h.subscribe(2, &f.0, false, 22);
        // Parent can be resolved while A is still in progress.
        assert!(h.step());
        h.command(json!({"op":"pause","id":1,"request":11}));
        let before = h.events().len();
        h.drain();
        assert_eq!(h.state(1), "paused");
        assert_eq!(h.state(2), "complete");
        assert_eq!(h.opened.get(&a), Some(&1));
        assert_eq!(h.opened.get(&f.0), Some(&1));
        assert_eq!(h.opened.get(&sub), Some(&1));
        assert_eq!(h.opened.get(&b), Some(&1));
        assert!(
            !h.events()[before..]
                .iter()
                .any(|v| v["id"] == 1 && v["type"] == "row")
        );
        let old = h.opened.clone();
        h.command(json!({"op":"resume","id":1,"request":11}));
        h.drain();
        assert_eq!(h.opened, old);
        assert_eq!(h.state(1), "complete");
        let arow = h.rows(2).remove("a").unwrap();
        assert_eq!(arow["items"], 703); // directory +700 files+sub+nested
        assert_eq!(h.rows(1).len(), 701);
        // Stopping a shared view cannot stop another view.
        h.command(json!({"op":"stop","id":1,"request":11}));
        h.drain();
        assert_eq!(h.state(1), "stopped");
        assert_eq!(h.state(2), "complete");
        // Reopening already indexed parent uses no second listing.
        h.subscribe(3, &f.0, true, 33);
        h.drain();
        assert_eq!(h.opened, old);
    }

    #[test]
    fn completed_membership_change_relists_only_changed_directory() {
        let f = Fixture::new();
        let child = f.0.join("child");
        fs::create_dir(&child).unwrap();
        fs::write(child.join("already"), b"keep").unwrap();
        fs::write(f.0.join("initial"), b"old").unwrap();
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &f.0, false, 1);
        h.drain();
        assert_eq!(h.state(1), "complete");
        assert_eq!(h.opened[&f.0], 1);
        assert_eq!(h.opened[&child], 1);
        let stamp =
            h.e.arena
                .directory(h.e.arena.lookup(&f.0).unwrap())
                .listed_membership;
        std::thread::sleep(Duration::from_millis(5));
        fs::write(f.0.join("external"), b"new").unwrap();
        fs::rename(f.0.join("initial"), f.0.join("renamed")).unwrap();
        assert_ne!(Meta::from(fs::metadata(&f.0).unwrap()).membership, stamp);
        h.subscribe(2, &f.0, false, 2);
        h.drain();
        for id in [1, 2] {
            assert_eq!(h.state(id), "complete");
            let rows = h.rows(id);
            assert!(rows.contains_key("external") && rows.contains_key("renamed"));
            assert!(!rows.contains_key("initial"));
            assert_eq!(rows["child"]["items"], 2);
        }
        assert_eq!(h.opened[&f.0], 2);
        assert_eq!(h.opened[&child], 1);
        h.subscribe(3, &f.0, false, 3);
        h.drain();
        assert_eq!(h.opened[&f.0], 2); // unchanged completed view is shared
        assert_eq!(h.opened[&child], 1);
        std::thread::sleep(Duration::from_millis(5));
        fs::remove_file(f.0.join("external")).unwrap();
        h.subscribe(2, &f.0, false, 4);
        h.drain();
        for id in [1, 2, 3] {
            assert!(!h.rows(id).contains_key("external"));
            assert_eq!(h.state(id), "complete");
        }
        assert_eq!(h.opened[&f.0], 3);
        assert_eq!(h.opened[&child], 1);
        // Known app-side operations still reconcile every active view
        // immediately, without opening a new listing.
        fs::rename(f.0.join("renamed"), f.0.join("moved")).unwrap();
        for name in ["renamed", "moved"] {
            h.command(
                json!({"op":"invalidate","path":f.0.join(name).to_str().unwrap(),"recursive":true}),
            );
        }
        h.drain();
        assert_eq!(h.opened[&f.0], 3);
        assert!(h.rows(1).contains_key("moved"));
        assert!(!h.rows(1).contains_key("renamed"));
        fs::remove_file(f.0.join("moved")).unwrap();
        h.command(
            json!({"op":"invalidate","path":f.0.join("moved").to_str().unwrap(),"recursive":false}),
        );
        h.drain();
        assert_eq!(h.opened[&f.0], 3);
        assert!(!h.rows(1).contains_key("moved"));
    }

    #[test]
    fn per_view_hardlinks_and_incremental_delete() {
        let f = Fixture::new();
        let a = f.0.join("a");
        let b = f.0.join("b");
        fs::create_dir(&a).unwrap();
        fs::create_dir(&b).unwrap();
        let file = a.join("shared");
        let alias = b.join("alias");
        fs::write(&file, vec![42u8; 4096]).unwrap();
        fs::hard_link(&file, &alias).unwrap();
        let m = Meta::from(fs::metadata(&file).unwrap());
        let ad = Meta::from(fs::metadata(&a).unwrap());
        let bd = Meta::from(fs::metadata(&b).unwrap());
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &f.0, false, 1);
        h.subscribe(2, &b, false, 2);
        h.drain();
        let rows = h.rows(1);
        let sum =
            rows["a"]["allocated"].as_u64().unwrap() + rows["b"]["allocated"].as_u64().unwrap();
        assert_eq!(sum, ad.bytes + bd.bytes + m.bytes);
        assert_eq!(h.rows(2)["alias"]["allocated"], m.bytes);
        let old = h.opened.clone();
        fs::remove_file(&file).unwrap();
        h.command(json!({"op":"invalidate","path":file.to_str().unwrap(),"recursive":true}));
        h.drain();
        assert_eq!(h.opened, old);
        let rows = h.rows(1);
        assert_eq!(rows["a"]["items"], 1);
        assert_eq!(rows["b"]["allocated"], bd.bytes + m.bytes);
        assert_eq!(h.rows(2)["alias"]["allocated"], m.bytes);
        fs::remove_file(&alias).unwrap();
        h.command(json!({"op":"invalidate","path":alias.to_str().unwrap(),"recursive":true}));
        h.drain();
        assert!(h.rows(2).is_empty());
        assert_eq!(h.opened, old);
    }

    fn fake_meta(dev: u64, ino: u64, dir: bool, link: bool, bytes: u64) -> Meta {
        Meta {
            key: Key { dev, ino },
            bytes,
            apparent: bytes,
            dir,
            link,
            notreg: false,
            membership: Membership::default(),
        }
    }
    // Exact prior general lookup, including the unchanged Done path.
    fn old_general_find(a: &Arena,parent: Id,name: &[u8])->Option<Id> {
        let d=a.directory(parent);
        if d.state==Listing::Done {
            d.children.binary_search_by(|&id| a.name(id).cmp(name)).ok().map(|i|d.children[i])
        } else {
            d.children.iter().copied().find(|&id|a.name(id)==name)
        }
    }
    fn lookup_fixture(prior:usize,suffix:usize)->(Arena,Id) {
        let mut a=Arena::new(Budget::fixed(MAX_CACHE));
        let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
        for i in (0..prior).rev() {
            let name=format!("old{i:06}");
            let id=a.allocate(root,name.as_bytes(),fake_meta(1,2+i as u64,false,false,1)).unwrap();
            a.add_child(root,id,false);
        }
        a.prepare(root);
        for i in (0..suffix).rev() {
            let name=format!("new{i:06}");
            let id=a.allocate(root,name.as_bytes(),fake_meta(1,1_000_000+i as u64,false,false,1)).unwrap();
            a.add_child(root,id,i%2==0);
        }
        (a,root)
    }
    #[test]
    fn reading_sorted_prefix_general_lookup_preserves_first_and_mutations() {
        let (mut a,root)=lookup_fixture(64,16);
        // Start a fresh sorted prefix including raw-byte and synthetic equal
        // names. Filesystem enumerators are unique; duplicate cases here
        // exercise exact old first-slot behavior rather than assume it.
        a.reset_listing(root);
        for (i,n) in [b"old000005".as_slice(),b"old000005",b"\xffraw",b"\x80",b"a"].into_iter().enumerate() {
            let id=a.allocate(root,n,fake_meta(1,2_000_000+i as u64,false,false,1)).unwrap();a.add_child(root,id,false);
        }
        let compare=|a:&Arena| {
            for i in 0..70 {
                for n in [format!("old{i:06}"),format!("new{i:06}")] {
                    assert_eq!(a.find(root,n.as_bytes()),old_general_find(a,root,n.as_bytes()));
                }
            }
            for n in [b"\xffraw".as_slice(),b"\x80",b"a",b"zz",b"",b"old000005"] {
                assert_eq!(a.find(root,n),old_general_find(a,root,n));
            }
        };
        compare(&a); // Unknown exact fallback
        a.prepare(root);compare(&a);
        for (i,n) in [b"old000005".as_slice(),b"later",b"later",b"\xffnew"].into_iter().enumerate() {
            let id=a.allocate(root,n,fake_meta(1,3_000_000+i as u64,false,false,1)).unwrap();a.add_child(root,id,i%2==0);
        }
        let later=a.find(root,b"later");assert_eq!(later,old_general_find(&a,root,b"later"));
        assert_eq!(a.find(root,b"\xffnew"),old_general_find(&a,root,b"\xffnew"));
        compare(&a); // prefix duplicate before appended duplicate
        let first=a.find(root,b"old000005").unwrap();
        let old_token=a.token(first);
        let (new,token)=a.replace_child(root,first,None,b"old000005",fake_meta(1,4_000_000,false,false,2)).unwrap();
        assert_eq!(token,old_token);assert!(a.live(old_token).is_none());
        assert_eq!(a.find(root,b"old000005"),Some(new));compare(&a);
        let prior=a.directory(root).work.as_ref().unwrap().prior;
        a.detach(new).unwrap();assert_eq!(a.directory(root).work.as_ref().unwrap().prior,prior-1);compare(&a);
        a.detach(later.unwrap()).unwrap();assert_eq!(a.find(root,b"later"),old_general_find(&a,root,b"later"));
        a.edit_directory(root,|d|d.work=None);a.set_state(root,Listing::Error,1);compare(&a);
        a.reset_listing(root);a.prepare(root);compare(&a);
        a.edit_directory(root,|d|d.work=None);a.sort_children(root);a.set_state(root,Listing::Done,0);compare(&a);
    }
    // Real allocation calls/bytes attributable only to the measured thread.
    // Test builds only. The constant TLS cell has no heap allocation; ordinary
    // release binaries retain the existing allocator and no counters.
    #[cfg(target_os="linux")]
    mod lookup_alloc_measure {
        use std::{alloc::{GlobalAlloc,Layout,System},cell::Cell};
        thread_local!{static COUNTS:Cell<Option<(u64,u64)>>=const{Cell::new(None)};}
        pub struct Counter;
        fn record(size:usize) {
            let _=COUNTS.try_with(|c|if let Some((n,b))=c.get(){c.set(Some((n+1,b+size as u64)));});
        }
        unsafe impl GlobalAlloc for Counter {
            unsafe fn alloc(&self,l:Layout)->*mut u8 {record(l.size());unsafe{System.alloc(l)}}
            unsafe fn alloc_zeroed(&self,l:Layout)->*mut u8 {record(l.size());unsafe{System.alloc_zeroed(l)}}
            unsafe fn realloc(&self,p:*mut u8,l:Layout,n:usize)->*mut u8 {record(n);unsafe{System.realloc(p,l,n)}}
            unsafe fn dealloc(&self,p:*mut u8,l:Layout){unsafe{System.dealloc(p,l)}}
        }
        #[global_allocator] static ALLOCATOR:Counter=Counter;
        pub fn start(){COUNTS.with(|c|{assert!(c.get().is_none());c.set(Some((0,0)));});}
        pub fn finish()->(u64,u64){COUNTS.with(|c|c.replace(None).unwrap())}
    }
    #[cfg(target_os="linux")]
    #[test]
    #[ignore = "ordinary release paired CPU/wall/allocation benchmark"]
    fn reading_sorted_prefix_general_lookup_paired_benchmark() {
        fn cpu_ns()->u128 {
            let mut tp=libc::timespec{tv_sec:0,tv_nsec:0};
            assert_eq!(unsafe{libc::clock_gettime(libc::CLOCK_THREAD_CPUTIME_ID,&mut tp)},0);
            tp.tv_sec as u128*1_000_000_000+tp.tv_nsec as u128
        }
        for (prior,suffix) in [(0,128),(16,8),(32,8),(64,8),(128,8),(16_384,128),(100_000,128)] {
            let (a,root)=lookup_fixture(prior,suffix);
            let queries:Vec<Vec<u8>>=(0..1024).map(|i|match i%8 {
                0|1|2|3|4 if prior!=0=>format!("old{:06}",(i*7919+prior/2)%prior).into_bytes(),
                5|6 if suffix!=0=>format!("new{:06}",(i*31)%suffix).into_bytes(),
                _=>format!("miss{i:06}").into_bytes(),
            }).collect();
            for q in &queries {
                let old=old_general_find(&a,root,q);
                assert_eq!(a.find(root,q),old);
                assert_eq!(a.find_with_linear_prefix::<16>(root,q),old);
                assert_eq!(a.find_with_linear_prefix::<32>(root,q),old);
                assert_eq!(a.find_with_linear_prefix::<64>(root,q),old);
            }
            let estimated=a.estimate();
            let run=|variant:usize| {
                let wall=std::time::Instant::now();let cpu=cpu_ns();
                lookup_alloc_measure::start();
                let mut sum=0u64;
                for q in &queries {
                    let q=std::hint::black_box(q.as_slice());
                    let result=match variant {
                        0=>old_general_find(&a,root,q),
                        16=>a.find_with_linear_prefix::<16>(root,q),
                        32=>a.find_with_linear_prefix::<32>(root,q),
                        64=>a.find(root,q),
                        _=>unreachable!(),
                    };
                    sum=sum.wrapping_add(std::hint::black_box(result.map_or(0,|id|u64::from(id)+1)));
                }
                let alloc=lookup_alloc_measure::finish();
                let cpu=cpu_ns()-cpu;let wall=wall.elapsed().as_nanos();
                assert_eq!(alloc,(0,0));assert_eq!(a.estimate(),estimated);
                (sum,cpu,wall,alloc)
            };
            // Rotate the threshold order between paired rounds, alternating A/B.
            for pair in 0..6 {
                for offset in 0..3 {
                let threshold=[16,32,64][(pair+offset)%3];
                let (old,new)=if pair%2==0{(run(0),run(threshold))}else{let n=run(threshold);(run(0),n)};
                assert_eq!(old.0,new.0);
                eprintln!("MYFM_USAGE_GENERAL_FIND threshold={threshold} prior={prior} suffix={suffix} queries=1024 pair={pair} order={} old_cpu_ns={} new_cpu_ns={} old_wall_ns={} new_wall_ns={} old_alloc_calls={} new_alloc_calls={} old_requested_bytes={} new_requested_bytes={} arena_capacity_bytes={estimated} digest={}",if pair%2==0{"AB"}else{"BA"},old.1,new.1,old.2,new.2,old.3.0,new.3.0,old.3.1,new.3.1,old.0);
                }
            }
        }
    }
    // Keep the superseded exact traversal only as a comparison oracle.
    fn old_hardlink_walk(a:&Arena,id:Id,cross:bool,seen:&mut HashSet<Key>,totals:&mut Totals)->usize{
        let mut stack=vec![id];let mut peak=stack.capacity();
        while let Some(i)=stack.pop(){
            let n=a.node(i);
            if n.link(){
                if seen.insert(a.key(i)){
                    totals.allocated=totals.allocated.saturating_add(n.allocated.get());
                    totals.apparent=totals.apparent.saturating_add(n.apparent.get());
                }
                continue;
            }
            if !n.dir(){continue;}
            let d=a.directory(i);
            for &c in &d.children{
                if !cross&&a.key(c).dev!=d.key.dev{continue;}
                let pair=a.totals(c);
                if (if cross{pair.1}else{pair.0}).links!=0{stack.push(c);}
            }
            peak=peak.max(stack.capacity());
        }
        peak
    }
    #[test]
    fn hardlink_wide_aliases_exact_reverse_order_mounts_and_sealed_scratch(){
        let mut a=Arena::new(Budget::fixed(MAX_CACHE));
        let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
        let alpha=a.allocate(root,b"alpha",fake_meta(1,2,true,false,1)).unwrap();a.add_child(root,alpha,false);
        let beta=a.allocate(root,b"beta",fake_meta(1,3,true,false,1)).unwrap();a.add_child(root,beta,false);
        let mount=a.allocate(root,b"mount",fake_meta(2,4,true,false,1)).unwrap();a.add_child(root,mount,false);
        let nested=a.allocate(mount,b"nested",fake_meta(1,5,true,false,1)).unwrap();a.add_child(mount,nested,false);
        const ALIASES:usize=8192;const UNIQUE:usize=4096;
        for i in 0..ALIASES{
            // Differing observed sizes for the same synthetic inode
            // intentionally verify old reverse-child attribution exactly.
            let id=a.allocate(alpha,format!("alias{i:05}").as_bytes(),fake_meta(1,777,false,true,i as u64+2)).unwrap();
            a.add_child(alpha,id,false);
        }
        for i in 0..UNIQUE{
            let id=a.allocate(beta,format!("unique{i:05}").as_bytes(),fake_meta(1,i as u64+10_000,false,true,7)).unwrap();
            a.add_child(beta,id,false);
        }
        for (parent,name,dev,ino,bytes) in [(beta,b"duplicate".as_slice(),1,777,99),(mount,b"other".as_slice(),2,777,21),(nested,b"nested".as_slice(),1,777,31)]{
            let id=a.allocate(parent,name,fake_meta(dev,ino,false,true,bytes)).unwrap();a.add_child(parent,id,false);
        }
        let mut one=a.hardlink_scratch();let mut total=a.totals(alpha).1;
        a.hardlinks(alpha,true,&mut one,&mut total).unwrap();
        assert_eq!(one.seen.len(),1);assert!(one.seen.capacity()<=3);assert!(one.frames.capacity()<=4);
        assert_eq!(total.allocated,ALIASES as u64+2); // folder entry + final alias
        for cross in [false,true]{
            let old_start=Instant::now();let mut seen=HashSet::new();let mut old=Vec::new();let mut old_depth=0;
            for &id in &a.directory(root).children{
                if !cross&&a.key(id).dev!=a.directory(root).key.dev{continue;}
                let pair=a.totals(id);let mut total=if cross{pair.1}else{pair.0};
                old_depth=old_depth.max(old_hardlink_walk(&a,id,cross,&mut seen,&mut total));old.push((id,total));
            }
            let old_time=old_start.elapsed();
            let start=Instant::now();let mut scratch=a.hardlink_row_preflight(root,cross).unwrap();
            let capacities=(scratch.seen.capacity(),scratch.frames.capacity());
            assert!(scratch.sealed&&scratch.seen.is_empty());assert!(capacities.1<=4);
            let mut actual=Vec::new();
            for &id in &a.directory(root).children{
                if !cross&&a.key(id).dev!=a.directory(root).key.dev{continue;}
                let pair=a.totals(id);let mut total=if cross{pair.1}else{pair.0};
                if total.links!=0{a.hardlinks(id,cross,&mut scratch,&mut total).unwrap();}
                actual.push((id,total));
            }
            let new_time=start.elapsed();
            assert_eq!(actual,old);assert_eq!(scratch.seen,seen);
            assert_eq!((scratch.seen.capacity(),scratch.frames.capacity()),capacities);
            assert_eq!(seen.len(),UNIQUE+1+usize::from(cross));assert!(old_depth>=ALIASES);
            eprintln!("hardlink scratch cross={cross} aliases={ALIASES} unique={} old_stack_slots={old_depth} fixed_depth_slots={} seen_capacity={} old_us={} two_pass_us={}",
                seen.len(),capacities.1,capacities.0,old_time.as_micros(),new_time.as_micros());
        }
    }
    #[test]
    fn hardlink_preflight_failure_never_begins_or_emits_partial_view(){
        fn fixture(summary:bool,links:bool,reset:bool,kind:HardlinkAllocation)->Engine{
            let mut e=Engine::new(MAX_CACHE,1);
            let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
            let folder=e.arena.allocate(root,b"folder",fake_meta(1,2,true,false,1)).unwrap();e.arena.add_child(root,folder,false);
            let leaf=e.arena.allocate(folder,b"leaf",fake_meta(1,3,false,links,22)).unwrap();e.arena.add_child(folder,leaf,false);
            e.arena.set_state(folder,Listing::Done,0);e.arena.set_state(root,Listing::Done,0);
            let token=e.arena.token(root);
            e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
                root:Some(token),expected:None,cross:true,summary_only:summary,force_pending:false,
                mode:Mode::Active,revision:0,status:"scanning",reset});
            if !reset{e.removals.push((token,12345));}
            e.arena.hardlink_fail_allocation=Some(kind);e
        }
        for kind in [HardlinkAllocation::Seen,HardlinkAllocation::Depth]{
            for summary in [false,true]{
                for reset in [false,true]{
                    let mut e=fixture(summary,true,reset,kind);let mut out=Vec::new();
                    assert!(e.publish(&mut out).unwrap_err().to_string().contains("allocation failed"));
                    assert!(out.is_empty());assert_eq!(e.subs[&1].revision,0);
                }
            }
            let mut e=fixture(false,true,true,kind);let(events,event_rx)=mpsc::sync_channel(32);
            let mut native=NativeSink{events,wake:Arc::new(create_wake().unwrap()),rows:None};
            assert!(e.publish(&mut native).is_err());assert!(native.rows.is_none());drop(native);
            assert!(matches!(event_rx.try_recv(),Err(mpsc::TryRecvError::Disconnected)));
            // Ordinary no-hardlink view still publishes normally despite
            // both hardlink-only allocation boundary injections.
            let mut ordinary=fixture(false,false,true,kind);let mut out=Vec::new();
            ordinary.publish(&mut out).unwrap();
            let events=expand_events(&out);assert!(events.iter().any(|x|x["type"]=="row"));
            assert!(events.iter().any(|x|x["type"]=="state"&&x["status"]=="complete"));
        }
        let mut summary=fixture(true,true,true,HardlinkAllocation::Seen);summary.arena.hardlink_fail_allocation=None;
        let mut out=Vec::new();summary.publish(&mut out).unwrap();
        let events=expand_events(&out);assert!(events.iter().any(|x|x["type"]=="summary"&&x["allocated"]=="23"&&x["status"]=="complete"));
    }
    #[test]
    fn compact_node_sizes_are_exact_and_unpadded() {
        assert_eq!(std::mem::size_of::<SizeParts>(), 8);
        assert_eq!(std::mem::align_of::<SizeParts>(), 4);
        assert_eq!(std::mem::size_of::<Node>(), 36);
        assert_eq!(std::mem::align_of::<Node>(), 4);
        for value in [0, 1, u32::MAX as u64, (u32::MAX as u64)+1, 1<<48, u64::MAX] {
            assert_eq!(SizeParts::new(value).get(),value);
        }
        let mut arena = Arena::new(Budget::fixed(MAX_CACHE));
        let root=arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();
        arena.root=Some(root);
        let mut first=fake_meta(1,2,false,false,1<<42);
        first.apparent=(1<<48)+7;
        let id=arena.allocate(root,b"wide-size",first).unwrap();
        arena.add_child(root,id,false);
        assert_eq!(arena.totals(id).1.allocated,first.bytes);
        assert_eq!(arena.totals(id).1.apparent,first.apparent);
        let mut next=first;
        next.bytes=(1<<55)+3; next.apparent=(1<<56)+5;
        arena.update_meta(id,next);
        assert_eq!(arena.totals(id).1.allocated,next.bytes);
        assert_eq!(arena.totals(id).1.apparent,next.apparent);
        assert_eq!(arena.totals(root).1.allocated,next.bytes+1);
        assert_eq!(arena.totals(root).1.apparent,next.apparent+1);
    }
    #[test]
    fn compact_keys_and_sparse_listing_state_preserve_exact_identity() {
        let mut engine = Engine::new(MAX_CACHE, 1);
        let a = &mut engine.arena;
        let root = a.allocate(NONE, b"", fake_meta(1, 1, true, false, 1)).unwrap();
        a.root = Some(root);
        let folder = a.allocate(root, b"folder", fake_meta(1, 2, true, false, 1)).unwrap();
        a.add_child(root, folder, false);
        assert!(a.directory(folder).work.is_none());
        a.prepare(folder);
        assert!(a.directory(folder).work.is_some());
        let inode = u64::from(u32::MAX) + 42;
        for (name, meta) in [
            (b"hard-a".as_slice(), fake_meta(1, 55, false, true, 10)),
            (b"hard-b".as_slice(), fake_meta(1, 55, false, true, 10)),
            (b"wide".as_slice(), fake_meta(1, inode, false, false, 12)),
            (b"other-device".as_slice(), fake_meta(2, inode, false, false, 13)),
        ] {
            let id = a.allocate(folder, name, meta).unwrap();
            a.add_child(folder, id, false);
            assert_eq!(a.key(id), meta.key);
        }
        assert_eq!(a.keys.len(), 1); // only the cross-device leaf
        assert_eq!(a.wide_inodes.len(), 1); // one same-device wide inode
        let mut totals = a.totals(folder).1;
        a.hardlinks(folder,true,&mut a.hardlink_scratch(),&mut totals).unwrap();
        assert_eq!(totals.allocated, 36); // own 1 + wide 12 + other 13 + one hardlink 10
        a.reset_listing(folder);
        assert!(a.directory(folder).work.is_none());
        let expected: usize = a.dirs.iter().flatten().map(Directory::heap_bytes).sum();
        let slack: usize = a.dirs.iter().flatten().map(Directory::slack_bytes).sum();
        assert_eq!(a.directory_bytes, expected);
        assert_eq!(a.directory_slack, slack);
        let _ = a.detach(folder);
        assert_eq!(a.directory_bytes, a.dirs.iter().flatten().map(Directory::heap_bytes).sum::<usize>());
        assert_eq!(a.free_wide_inodes.len(), 1);
        assert_eq!(a.free_keys.len(), 1);
    }
    #[test]
    fn retirement_postorder_reuses_own_child_arrays_and_keeps_parent_tokens() {
        let mut a=Arena::new(Budget::fixed(MAX_CACHE));
        let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
        let keep=a.allocate(root,b"keep",fake_meta(1,2,false,false,7)).unwrap();a.add_child(root,keep,false);
        let branch=a.allocate(root,b"branch",fake_meta(1,3,true,false,1)).unwrap();a.add_child(root,branch,false);
        let root_token=a.token(root);let keep_token=a.token(keep);let branch_token=a.token(branch);
        let mut removed=vec![branch_token];let mut parent=branch;
        for n in 0..255u64 {
            let folder=a.allocate(parent,b"deep",fake_meta(1,100+n,true,false,1)).unwrap();a.add_child(parent,folder,false);removed.push(a.token(folder));parent=folder;
        }
        for n in 0..8192u64 {
            let dev=if n%3==0 {2} else {1};let ino=if n%3==1 {1u64<<40|n} else {20_000+n};
            let leaf=a.allocate(parent,format!("file-{n:05}").as_bytes(),fake_meta(dev,ino,false,false,3)).unwrap();a.add_child(parent,leaf,false);removed.push(a.token(leaf));
        }
        a.prepare(parent); // also retire listing extras/cursor accounting if present
        let (outer,retired)=a.detach(branch).unwrap();
        assert_eq!((outer,retired),(root_token,branch_token));
        assert_eq!(a.live(root_token),Some(root));assert_eq!(a.live(keep_token),Some(keep));
        assert!(removed.iter().all(|&t|a.live(t).is_none()));
        assert_eq!(a.free.len(),removed.len());assert_eq!(a.directory(root).children,vec![keep]);
        assert_eq!(a.totals(root).0.allocated,8);assert_eq!(a.totals(root).1.allocated,8);
        assert_eq!(a.free_dirs.len(),256);
        assert_eq!(a.free_keys.len(),(0..8192).filter(|n|n%3==0).count());
        assert_eq!(a.free_wide_inodes.len(),(0..8192).filter(|n|n%3==1).count());
        assert_eq!(a.directory_bytes,a.dirs.iter().flatten().map(Directory::heap_bytes).sum::<usize>());
        assert_eq!(a.directory_slack,a.dirs.iter().flatten().map(Directory::slack_bytes).sum::<usize>());
        let before=a.nodes.len();let reused=a.allocate(root,b"again",fake_meta(1,999_999,false,false,9)).unwrap();a.add_child(root,reused,false);
        assert_eq!(a.nodes.len(),before);assert!(removed.iter().all(|&t|a.live(t).is_none()));
        assert_eq!(a.totals(root).0.allocated,17);
    }
    #[test]
    fn retirement_postorder_rejects_foreign_and_back_edges_before_touching_other_nodes() {
        for back_edge in [false,true] {
            let mut a=Arena::new(Budget::fixed(MAX_CACHE));
            let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
            let sibling=a.allocate(root,b"keep",fake_meta(1,2,false,false,7)).unwrap();a.add_child(root,sibling,false);
            let branch=a.allocate(root,b"branch",fake_meta(1,3,true,false,1)).unwrap();a.add_child(root,branch,false);
            let root_token=a.token(root);let sibling_token=a.token(sibling);let branch_token=a.token(branch);
            // Deliberately corrupt the arena edge (not reachable by normal
            // filesystem metadata); guard must refuse before touching it.
            let bad=if back_edge {branch} else {sibling};
            a.edit_directory(branch,|d|d.children.push(bad));
            assert!(a.free_subtree(branch).is_err());
            assert!(a.check_retirement().is_err());
            assert_eq!(a.live(root_token),Some(root));assert_eq!(a.live(sibling_token),Some(sibling));assert_eq!(a.live(branch_token),Some(branch));
            assert!(a.free.is_empty());
        }
    }
    #[test]
    fn retirement_error_stops_desktop_and_native_scheduler_before_publication() {
        fn poisoned() -> Engine {
            let mut e=Engine::new(MAX_CACHE,1);
            let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
            let keep=e.arena.allocate(root,b"keep",fake_meta(1,2,false,false,7)).unwrap();e.arena.add_child(root,keep,false);
            let branch=e.arena.allocate(root,b"branch",fake_meta(1,3,true,false,1)).unwrap();e.arena.add_child(root,branch,false);
            let keep_token=e.arena.token(keep);
            e.arena.edit_directory(branch,|d|d.children.push(keep));
            assert!(e.arena.free_subtree(branch).is_err());
            assert_eq!(e.arena.live(keep_token),Some(keep));
            assert!(e.arena.allocate(root,b"must-not-reuse",fake_meta(1,4,false,false,1)).is_err());
            e.dirty=true;e
        }
        // Real production scheduler entry and both real sink types. No
        // error/complete row can be accidentally published from poisoned data.
        let (_tx,rx)=mpsc::sync_channel(1);let (jobs,_job_rx)=mpsc::sync_channel(1);
        let mut desktop=Vec::<u8>::new();
        assert!(run_engine_from(poisoned(),rx,jobs,&mut desktop,None).is_err());
        assert!(desktop.is_empty());
        let (_tx,rx)=mpsc::sync_channel(1);let (jobs,_job_rx)=mpsc::sync_channel(1);
        let (events,event_rx)=mpsc::sync_channel(1);
        let mut native=NativeSink{events,wake:Arc::new(create_wake().unwrap()),rows:None};
        assert!(run_engine_from(poisoned(),rx,jobs,&mut native,None).is_err());
        drop(native);
        assert!(matches!(event_rx.try_recv(),Err(mpsc::TryRecvError::Disconnected)));
    }
    #[test]
    fn exact_dirty_reservation_scales_to_the_live_chain_not_a_fixed_depth() {
        let mut a=Arena::new(Budget::fixed(MAX_CACHE));
        let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
        let first=a.allocate(root,b"d",fake_meta(1,2,true,false,1)).unwrap();a.add_child(root,first,false);
        // Shallow allocation has no mandatory 257-token reserve.
        assert!(a.changed.capacity()<257);
        let mut parent=first;
        for n in 0..299u64 {
            let child=a.allocate(parent,b"d",fake_meta(1,3+n,true,false,1)).unwrap();
            a.add_child(parent,child,false);parent=child;
        }
        let leaf=a.allocate(parent,b"file",fake_meta(1,1000,false,false,3)).unwrap();
        a.add_child(parent,leaf,false);
        let _=a.take_changes(&HashSet::new());a.changed.shrink_to_fit();
        assert_eq!(a.changed.capacity(),0);
        let need=a.dirty_slots(leaf).unwrap();assert_eq!(need,302);
        assert_eq!(a.new_dirty_slots(parent,Some(leaf)).unwrap(),need+1);
        assert!(a.new_dirty_slots(root,Some(leaf)).is_err());
        assert!(a.new_dirty_slots(parent,Some(NONE)).is_err());
        // Exact capacity only: no artificial geometric or fixed-depth
        // reserve may reject an update when the actual chain fits.
        let limit=a.estimate()+need*std::mem::size_of::<u64>();
        a.budget=Budget::fixed(limit);
        let before=a.totals(root);
        a.update_meta(leaf,fake_meta(1,1000,false,false,8));
        a.check_retirement().unwrap();
        assert_eq!(a.changed.len(),need);
        assert_eq!(a.changed.first(),Some(&a.token(leaf)));
        assert_eq!(a.changed.last(),Some(&a.token(root)));
        assert_eq!(a.new_dirty_slots(parent,Some(leaf)).unwrap(),1);
        assert_eq!(a.totals(root).0.allocated,before.0.allocated+5);
        assert!(a.estimate()<=limit);
        let _=a.take_changes(&HashSet::new());
        assert!(a.nodes.iter().filter(|n|n.live()).all(|n|n.flags&CHANGED==0));
    }
    #[test]
    fn dirty_reservation_failure_retires_before_any_projection_or_job() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let leaf=e.arena.allocate(root,b"file",fake_meta(1,2,false,false,3)).unwrap();e.arena.add_child(root,leaf,false);
        e.arena.set_state(root,Listing::Done,0);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:false,summary_only:false,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:true});
        let _=e.arena.take_changes(&HashSet::new());e.arena.changed.shrink_to_fit();
        e.arena.fail_change_reserve=true;
        // Invoke the real fallible Vec with a checked capacity overflow;
        // never allocate huge memory or publish partial total mutations.
        e.arena.update_meta(leaf,fake_meta(1,2,false,false,9));
        assert!(e.arena.check_retirement().unwrap_err().to_string().contains("notification allocation failed"));
        assert!(e.arena.changed.is_empty());
        assert!(e.arena.nodes.iter().filter(|n|n.live()).all(|n|n.flags&CHANGED==0));
        let mut out=Vec::new();assert!(e.publish(&mut out).is_err());assert!(out.is_empty());
        assert!(e.export(1,1,&mut out).is_err());assert!(out.is_empty());
        let (_send,rx)=mpsc::channel();let (jobs,job_rx)=mpsc::sync_channel(1);
        assert!(run_engine_from(e,rx,jobs,&mut out,None).is_err());
        assert!(out.is_empty());assert!(job_rx.try_recv().is_err());
    }
    #[test]
    fn actual_three_hundred_short_components_scan_and_navigate_without_depth_cap() {
        let f=Fixture::new();let root=fs::canonicalize(&f.0).unwrap();let mut deep=root.clone();
        for _ in 0..300 {
            deep.push("d");fs::create_dir(&deep).unwrap();
        }
        fs::write(deep.join("owned.bin"),b"exact owned deep path").unwrap();
        let key=Meta::from(fs::metadata(&deep).unwrap()).key;
        let (resolved,parts)=resolve(deep.clone(),Some(key)).unwrap();
        assert_eq!(resolved,deep);assert!(parts.len()>300);
        assert_eq!(parts.last().unwrap().1.key,key);
        verify_directory_identity(&deep,key.dev,key.ino).unwrap();
        let mut h=Harness::new(MAX_CACHE);
        h.subscribe(1,&root,false,1);h.drain();
        assert_eq!(h.state(1),"complete");
        assert_eq!(h.rows(1)["d"]["errors"],0);
        assert!(h.rows(1)["d"]["apparent"].as_u64().unwrap()>=21);
        h.subscribe(2,&deep,false,2);h.drain();
        assert_eq!(h.state(2),"complete");
        assert_eq!(h.rows(2)["owned.bin"]["apparent"],21);
        // A formerly valid deep route must still reject a replacement
        // symlink rather than silently following the changed component.
        let target=deep.with_file_name("replacement");fs::rename(&deep,&target).unwrap();
        std::os::unix::fs::symlink(&target,&deep).unwrap();
        assert!(verify_directory_identity(&deep,key.dev,key.ino).is_err());
    }
    #[test]
    fn pressure_growth_admits_exact_slots_when_block_reserves_do_not_fit() {
        for enough in [false,true] {
            let mut a=Arena::new(Budget::fixed(MAX_CACHE));
            let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
            let first=a.allocate(root,b"first",fake_meta(1,2,false,false,2)).unwrap();a.add_child(root,first,false);
            // Deterministic capacity boundary, not a fabricated allocator or
            // massive RAM simulation. Both existing rows and name spans must
            // remain exact while the final append uses only its physical cost.
            a.nodes.shrink_to_fit();a.names.shrink_to_fit();
            a.edit_directory(root,|d|d.children.shrink_to_fit());
            assert_eq!(a.nodes.capacity(),a.nodes.len());
            assert_eq!(a.names.capacity(),a.names.len());
            assert_eq!(a.directory(root).children.capacity(),a.directory(root).children.len());
            let name=b"last";
            let needed=std::mem::size_of::<Node>()+name.len()+std::mem::size_of::<Id>()
                +a.new_dirty_slots(root,None).unwrap().saturating_sub(a.changed.capacity()-a.changed.len())*std::mem::size_of::<u64>();
            assert!(needed < 64*std::mem::size_of::<Node>()+4096+4*std::mem::size_of::<Id>());
            let current=a.estimate();let exact_limit=current+needed-usize::from(!enough);
            a.budget=Budget::fixed(exact_limit);
            let token=a.token(first);let before=a.totals(root);
            let result=a.allocate(root,name,fake_meta(1,3,false,false,3));
            if enough{
                let last=result.unwrap();a.add_child(root,last,false);
                assert_eq!(a.find(root,name),Some(last));
                assert_eq!(a.totals(root).0.allocated,before.0.allocated+3);
                assert!(a.estimate()<=exact_limit);
            }else{
                assert!(result.is_err());
                assert_eq!(a.totals(root),before);
                assert!(a.find(root,name).is_none());
            }
            assert_eq!(a.live(token),Some(first));
            assert_eq!(a.name(first),b"first");
        }
    }
    #[test]
    fn traversal_width_independent_exact_reverse_order_and_frontier() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        const W:usize=8192;
        for i in 0..W{
            let dev=if i%4==0{2}else{1};
            let child=e.arena.allocate(root,format!("dir{i:05}").as_bytes(),fake_meta(dev,i as u64+2,true,false,1)).unwrap();
            e.arena.add_child(root,child,false);
        }
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:true,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:false});
        for cross in [false,true]{
            // Actual superseded LIFO traversal, retained in the test only.
            let mut old=vec![root];let mut expected=Vec::new();let mut old_peak=old.capacity();
            while let Some(id)=old.pop(){
                let d=e.arena.directory(id);
                for &child in &d.children {
                    if e.arena.node(child).dir()&&(cross||e.arena.key(child).dev==d.key.dev){old.push(child)}
                }
                old_peak=old_peak.max(old.capacity());expected.push(id);
            }
            let mut actual=Vec::new();
            let cap=e.walk_cached_dirs(root,cross,false,|_,id,_|{actual.push(id);Ok(Some(false))}).unwrap();
            assert_eq!(actual,expected);
            assert!(old_peak>=W*3/4);assert!(cap<=4,"width scratch capacity {cap}");
            if cross {
                let expected=expected.iter().map(|&id|e.arena.token(id)).collect::<Vec<_>>();
                e.seed(root,true).unwrap();
                assert_eq!(e.frontier.iter().copied().collect::<Vec<_>>(),expected);
                // Repeated recursive refresh must preserve one original
                // queue claim per node, including exact order.
                e.force(root,true,true).unwrap();
                assert_eq!(e.frontier.iter().copied().collect::<Vec<_>>(),expected);
            }
        }
    }
    #[test]
    fn traversal_deep_mixed_mount_coverage_and_fallible_scratch_growth(){
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let mut parent=root;let mut expected=vec![root];
        for i in 0..128{
            let dev=if i%16==8{2}else{e.arena.key(parent).dev};
            let child=e.arena.allocate(parent,b"child",fake_meta(dev,i+2,true,false,1)).unwrap();
            e.arena.add_child(parent,child,false);expected.push(child);parent=child;
        }
        let mut actual=Vec::new();
        let cap=e.walk_cached_dirs(root,true,true,|_,id,covered|{actual.push((id,covered));Ok(Some(covered))}).unwrap();
        assert_eq!(actual.iter().map(|(id,_)|*id).collect::<Vec<_>>(),expected);
        assert!(actual[..9].iter().all(|(_,c)|*c));
        assert!(actual[9..].iter().all(|(_,c)|!*c));
        assert!(cap>=128&&cap<=256);
        let mut partition=Vec::new();
        e.walk_cached_dirs(root,false,false,|_,id,_|{partition.push(id);Ok(Some(false))}).unwrap();
        assert_eq!(partition,expected[..9]);
        e.traversal_fail_depth=Some(4);
        let err=e.force(root,true,true).unwrap_err();
        assert!(err.to_string().contains("scratch allocation failed"));
        // The caller propagates this Result through the existing worker
        // boundary rather than panicking or publishing partial results.
        e.traversal_fail_depth=None;
        let cap=e.walk_cached_dirs(root,true,false,|_,_,_|Ok(Some(false))).unwrap();
        assert!(cap<=256);
    }
    #[test]
    fn traversal_scratch_failure_retires_worker_without_partial_projection(){
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let child=e.arena.allocate(root,b"child",fake_meta(1,2,true,false,1)).unwrap();
        e.arena.add_child(root,child,false);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:false,force_pending:true,
            mode:Mode::Paused,revision:0,status:"paused",reset:false});
        e.traversal_fail_depth=Some(0);
        let (tx,rx)=mpsc::sync_channel(1);
        tx.send(Message::Command(json!({"op":"resume","id":1,"request":1}))).unwrap();
        let (jobs,job_rx)=mpsc::sync_channel(1);
        let mut out=Vec::new();
        let error=run_engine_from(e,rx,jobs,&mut out,None).unwrap_err();
        assert!(error.to_string().contains("scratch allocation failed"));
        assert!(out.is_empty(),"partially resumed scan must not publish");
        assert!(job_rx.try_recv().is_err(),"no scan job from partially resumed owner");
    }
    #[test]
    fn frontier_compacts_retired_tokens_while_worker_slots_busy_preserving_live_order(){
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let stable=e.arena.allocate(root,b"a-stable",fake_meta(1,2,true,false,1)).unwrap();
        e.arena.add_child(root,stable,false);
        let mut child=e.arena.allocate(root,b"b-changing",fake_meta(1,3,true,false,1)).unwrap();
        e.arena.add_child(root,child,false);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:false,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:false});
        e.seed(root,true).unwrap();
        let root_token=e.arena.token(root);let stable_token=e.arena.token(stable);
        let initial=e.arena.token(child);
        let mut baseline=e.frontier.clone();
        e.inflight=e.workers; // genuine saturated claim boundary
        for i in 4..1028{
            let old=e.arena.token(child);
            let (fresh,retired)=e.replace_cached(root,child,b"b-changing",fake_meta(1,i,true,false,1)).unwrap();
            assert_eq!(retired,old);assert!(e.arena.live(old).is_none());
            child=fresh;
            e.queue(child).unwrap();
            baseline.push_back(e.arena.token(child)); // superseded FIFO never compacted
            assert!(e.frontier.len()<=2*(e.arena.dirs.len()-e.arena.free_dirs.len()));
        }
        assert!(baseline.len()>1024);
        let current=e.arena.token(child);assert_ne!(current,initial);
        let live=e.frontier.iter().copied().filter(|&t|e.arena.live(t).is_some()).collect::<Vec<_>>();
        assert_eq!(live,vec![root_token,stable_token,current]);
        assert!(e.frontier.capacity()<=8);
        // Paused/live parked ownership is not discarded by compaction.
        e.subs.get_mut(&1).unwrap().mode=Mode::Paused;
        e.compact_frontier();
        assert!(e.arena.directory(root).queued&&e.arena.directory(stable).queued&&e.arena.directory(child).queued);
        assert_eq!(e.frontier.iter().copied().filter(|&t|e.arena.live(t).is_some()).collect::<Vec<_>>(),live);
        // Resume, then actual claim consumes each surviving original once
        // in its unchanged FIFO order. Retired entries never reach a worker.
        e.subs.get_mut(&1).unwrap().mode=Mode::Active;e.inflight=0;
        let(tx,rx)=mpsc::sync_channel(1);
        let mut claimed=Vec::new();
        for _ in 0..3{
            e.claim(&tx);
            let Job::Scan{token,..}=rx.try_recv().unwrap()else{panic!("expected original scan")};
            claimed.push(token);e.inflight-=1;
        }
        assert_eq!(claimed,live);e.claim(&tx);assert!(rx.try_recv().is_err());
    }
    #[test]
    fn frontier_fallible_admission_does_not_claim_or_publish(){
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:false,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:false});
        e.frontier_fail_reserve=true;
        assert!(e.queue(root).unwrap_err().to_string().contains("frontier allocation failed"));
        assert!(!e.arena.directory(root).queued&&e.frontier.is_empty());
        let mut out=Vec::new();assert!(e.publish(&mut out).is_err());assert!(out.is_empty());
        // Independent original worker command path: actual failed admission
        // retires before any partial projection or Scan Job is emitted.
        e.frontier_failed=false;e.subs.get_mut(&1).unwrap().mode=Mode::Paused;
        let(tx,rx)=mpsc::sync_channel(1);
        tx.send(Message::Command(json!({"op":"resume","id":1,"request":1}))).unwrap();
        let(jobs,job_rx)=mpsc::sync_channel(1);
        let error=run_engine_from(e,rx,jobs,&mut out,None).unwrap_err();
        assert!(error.to_string().contains("frontier allocation failed"));
        assert!(out.is_empty()&&job_rx.try_recv().is_err());
    }
    #[test]
    fn final_large_cache_unsubscribe_releases_scheduler_high_water_and_rejects_old_worker(){
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(e.arena.token(root)),expected:None,cross:true,summary_only:false,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:false});
        e.seed(root,true).unwrap();let(tx,rx)=mpsc::sync_channel(1);e.claim(&tx);
        let Job::Scan{token,generation,..}=rx.try_recv().unwrap()else{panic!("expected old worker")};
        e.arena.names.reserve_exact(25*1024*1024);
        e.frontier.reserve(32768);e.work.reserve(32768);e.resolves.reserve(128);
        e.removals.reserve(32768);e.fatal.reserve(32768);e.serious.reserve(32768);
        e.remember_diagnostic(token,generation,scan_error("Read directory",Path::new("/owned-synthetic"),&io::Error::from_raw_os_error(libc::EIO)));
        e.serious.insert(token,generation);
        assert!(e.arena.estimate()>24*1024*1024);
        assert_eq!(e.fatal_count,1);assert!(e.frontier.capacity()>0&&e.work.capacity()>0&&e.resolves.capacity()>0&&e.removals.capacity()>0&&e.fatal.capacity()>0&&e.serious.capacity()>0);
        let mut out=Vec::new();e.command(json!({"op":"unsubscribe","id":1,"request":1}),&mut out).unwrap();
        assert!(e.arena.root.is_none());assert_eq!(e.inflight,1);
        assert_eq!((e.frontier.capacity(),e.work.capacity(),e.resolves.capacity(),e.removals.capacity(),e.fatal.capacity(),e.serious.capacity(),e.fatal_count),(0,0,0,0,0,0,0));
        let new=e.arena.allocate(NONE,b"",fake_meta(1,9,true,false,1)).unwrap();e.arena.root=Some(new);
        assert_ne!(e.arena.token(new),token);
        e.inflight-=1;
        e.merge(token,generation,ListingChunk{names:b"stale".to_vec(),entries:vec![Entry{offset:0,len:5,
            meta:fake_meta(1,10,false,false,3)}],errors:0,cursor:None,finished:true,fatal: None, diagnostics: Vec::new(),
            directory_meta:None,opened_membership:None}).unwrap();
        assert!(e.arena.find(new,b"stale").is_none());
    }
    #[test]
    fn repeated_recursive_invalidation_keeps_one_frontier_owner_per_live_directory() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        for i in 0..32u64{
            let child=e.arena.allocate(root,format!("dir{i:03}").as_bytes(),fake_meta(1,i+2,true,false,1)).unwrap();
            e.arena.add_child(root,child,false);
        }
        let root_token=e.arena.token(root);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/owned-synthetic".into(),
            root:Some(root_token),expected:None,cross:true,summary_only:true,force_pending:false,
            mode:Mode::Active,revision:0,status:"scanning",reset:false});
        e.seed(root,true).unwrap();
        assert_eq!(e.frontier.len(),33);
        let initial:HashSet<_>=e.frontier.iter().copied().collect();
        assert_eq!(initial.len(),33);
        for _ in 0..64{e.force(root,true,true).unwrap();}
        assert_eq!(e.frontier.len(),33,"duplicate pending claims after recursive invalidation");
        assert_eq!(e.frontier.iter().copied().collect::<HashSet<_>>(),initial);
        let (tx,rx)=mpsc::sync_channel(1);
        e.claim(&tx);
        let Job::Scan{token,generation,..}=rx.try_recv().unwrap()else{panic!("expected original scan");};
        assert_eq!(token,root_token);assert_eq!(e.frontier.len(),32);
        e.force(root,true,true).unwrap();
        let current_generation=e.arena.directory(root).generation;
        assert_ne!(generation,current_generation);
        assert_eq!(e.frontier.len(),33);
        assert_eq!(e.frontier.iter().filter(|&&t|t==root_token).count(),1);
        // Return an actual old-generation message after reset. Its invented
        // child must not be merged into the new root, and the queued latest
        // claim must remain owned until worker admission.
        let stale=ListingChunk{names:b"stale".to_vec(),entries:vec![Entry{offset:0,len:5,
            meta:fake_meta(1,10_000,false,false,7)}],errors:0,cursor:None,finished:true,
            fatal: None, diagnostics: Vec::new(),directory_meta:None,opened_membership:None};
        e.inflight-=1;e.merge(root_token,generation,stale).unwrap();
        assert!(e.arena.find(root,b"stale").is_none());
        assert!(e.arena.directory(root).queued);assert_eq!(e.arena.directory(root).generation,current_generation);
        let mut claimed=HashSet::new();
        for _ in 0..33{
            e.claim(&tx);
            let Job::Scan{token,generation,..}=rx.try_recv().unwrap()else{panic!("expected current scan");};
            assert!(claimed.insert(token),"same directory claimed twice");
            let id=e.arena.live(token).unwrap();assert!(!e.arena.directory(id).queued);
            if token==root_token{
                assert_eq!(generation,current_generation);
                assert!(e.frontier.is_empty());
                break;
            }
            e.inflight-=1;e.merge(token,generation,ListingChunk{names:vec![],entries:vec![],
                errors:0,cursor:None,finished:true,fatal: None, diagnostics: Vec::new(),directory_meta:None,opened_membership:None}).unwrap();
        }
        assert_eq!(claimed,initial);
    }
    #[test]
    fn retirement_index_reserve_failure_never_commits_partial_reusable_slots() {
        for index in [RetirementIndex::Node,RetirementIndex::Name,RetirementIndex::Directory,RetirementIndex::Key,RetirementIndex::WideInode] {
            let mut e=Engine::new(MAX_CACHE,1);let a=&mut e.arena;
            let root=a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();a.root=Some(root);
            let keep=a.allocate(root,b"keep",fake_meta(1,2,false,false,7)).unwrap();a.add_child(root,keep,false);
            let meta=match index {
                RetirementIndex::Directory=>fake_meta(1,3,true,false,1),
                RetirementIndex::Key=>fake_meta(2,3,false,false,3),
                RetirementIndex::WideInode=>fake_meta(1,(1u64<<40)+3,false,false,3),
                _=>fake_meta(1,3,false,false,3),
            };
            let target=a.allocate(root,b"target",meta).unwrap();a.add_child(root,target,false);
            let keep_token=a.token(keep);let old_token=a.token(target);
            a.retirement_fail_index=Some(index);
            let error=a.detach(target).unwrap_err();assert!(error.to_string().contains("index allocation failed"),"{index:?}: {error}");
            assert!(a.retirement_failed);assert_eq!(a.live(keep_token),Some(keep));assert_eq!(a.live(old_token),Some(target));
            assert!(a.free.is_empty()&&a.free_dirs.is_empty()&&a.free_keys.is_empty()&&a.free_wide_inodes.is_empty());
            assert!(a.free_names.iter().all(Vec::is_empty));
            assert!(a.allocate(root,b"must-not-reuse",fake_meta(1,4,false,false,1)).is_err());
            let mut output=Vec::<u8>::new();assert!(e.publish(&mut output).is_err());assert!(output.is_empty());
        }
    }
    #[test]
    fn usage_json_begin_carries_exact_root_receipt_and_replaced_root_token() {
        let mut e=Engine::new(MAX_CACHE,1);
        let dev=(1u64<<55)+7;let ino=(1u64<<56)+9;
        let root=e.arena.allocate(NONE,b"",fake_meta(dev,ino,true,false,1)).unwrap();e.arena.root=Some(root);
        let token=e.arena.token(root);e.arena.set_state(root,Listing::Done,0);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/".into(),root:Some(token),expected:None,cross:true,summary_only:false,force_pending:false,mode:Mode::Active,revision:0,status:"scanning",reset:true});
        let mut out=Vec::<u8>::new();e.publish(&mut out).unwrap();
        let begin:Value=serde_json::from_slice(out.split(|&b|b==b'\n').next().unwrap()).unwrap();
        assert_eq!(begin["root_dev"],dev.to_string());assert_eq!(begin["root_ino"],ino.to_string());assert_eq!(begin["root_token"],token.to_string());
        // A new root at the same path never inherits the prior serial.
        e.arena.detach(root).unwrap();let replacement=e.arena.allocate(NONE,b"",fake_meta(dev,ino+1,true,false,1)).unwrap();e.arena.root=Some(replacement);e.arena.set_state(replacement,Listing::Done,0);
        let next=e.arena.token(replacement);assert_ne!(token,next);
        let sub=e.subs.get_mut(&1).unwrap();sub.root=Some(next);sub.request=2;sub.epoch=2;sub.reset=true;
        out.clear();e.publish(&mut out).unwrap();let begin:Value=serde_json::from_slice(out.split(|&b|b==b'\n').next().unwrap()).unwrap();
        assert_eq!(begin["root_token"],next.to_string());assert_eq!(begin["root_dev"],dev.to_string());assert_eq!(begin["root_ino"],(ino+1).to_string());
        // Error/unknown-root begins do not provide restoration authority.
        out.clear();out.begin(1,3,3,Path::new("/"),None).unwrap();let invalid:Value=serde_json::from_slice(&out).unwrap();assert!(invalid.get("root_token").is_none());
    }
    #[test]
    fn pressure_cached_ensure_reclaims_cold_sibling_and_replaces_exact_directory() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let parent=e.arena.allocate(root,b"parent",fake_meta(1,2,true,false,1)).unwrap();e.arena.add_child(root,parent,false);
        let old=e.arena.allocate(parent,b"target",fake_meta(1,3,true,false,3)).unwrap();e.arena.add_child(parent,old,false);
        let cold=e.arena.allocate(root,b"cold",fake_meta(1,4,true,false,1)).unwrap();e.arena.add_child(root,cold,false);
        let old_token=e.arena.token(old);let parent_token=e.arena.token(parent);let cold_token=e.arena.token(cold);
        let mut n=0;
        while e.arena.nodes.len()<e.arena.nodes.capacity(){
            let id=e.arena.allocate(cold,format!("c{n:05}").as_bytes(),fake_meta(1,100+n,false,false,7)).unwrap();e.arena.add_child(cold,id,false);n+=1;
        }
        e.arena.set_state(old,Listing::Done,0);e.arena.sort_children(parent);e.arena.set_state(parent,Listing::Done,0);e.arena.sort_children(root);e.arena.set_state(root,Listing::Done,0);
        e.arena.budget=Budget::fixed(e.arena.estimate());
        let replacement=fake_meta(1,10_000,true,false,19);
        assert!(e.arena.replace_child(parent,old,None,b"target",replacement).is_err());
        // No resolved active subscription owns parent yet. Parent-only
        // protection could evict the old root while allocating its replacement.
        let current=e.ensure(vec![(OsString::new(),fake_meta(1,1,true,false,1)),("parent".into(),fake_meta(1,2,true,false,1)),("target".into(),replacement)]).unwrap();
        assert_eq!(e.arena.live(parent_token),Some(parent));assert!(e.arena.live(old_token).is_none());
        assert!(e.arena.live(cold_token).is_none());
        assert_eq!(e.arena.find(parent,b"target"),Some(current));assert!(e.arena.matches(current,replacement));
        assert_eq!(e.arena.directory(parent).children.len(),1);assert_eq!(e.arena.totals(parent).0.allocated,20);
    }
    #[test]
    fn pressure_owned_invalidation_marks_old_observation_incomplete_if_no_replacement_room() {
        // Real local file replacement, generated fixture only; force the
        // arena's node vector full with active cached entries so nothing can
        // be reclaimed. A failed allocation must not silently retain Done.
        let f=Fixture::new();let path=f.0.join("target.txt");fs::write(&path,b"old").unwrap();
        let mut e=Engine::new(MAX_CACHE,1);
        let (_,parts)=resolve(f.0.clone(),None).unwrap();let parent=e.ensure(parts).unwrap();
        let old=e.arena.allocate(parent,b"target.txt",Meta::from(fs::metadata(&path).unwrap())).unwrap();e.arena.add_child(parent,old,false);
        let old_token=e.arena.token(old);let mut n=0;
        while e.arena.nodes.len()<e.arena.nodes.capacity(){
            let id=e.arena.allocate(parent,format!("f{n:05}").as_bytes(),fake_meta(e.arena.key(parent).dev,100+n,false,false,1)).unwrap();e.arena.add_child(parent,id,false);n+=1;
        }
        e.arena.sort_children(parent);e.arena.set_state(parent,Listing::Done,0);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:f.0.clone(),root:Some(e.arena.token(parent)),expected:None,cross:true,summary_only:false,force_pending:false,mode:Mode::Active,revision:0,status:"complete",reset:false});
        let fresh=f.0.join("fresh");fs::write(&fresh,b"new exact bytes").unwrap();fs::rename(&fresh,&path).unwrap();
        assert!(!e.arena.matches(old,Meta::from(fs::metadata(&path).unwrap())));
        e.arena.budget=Budget::fixed(e.arena.estimate());
        e.invalidate(&path,false).unwrap();
        assert_eq!(e.arena.live(old_token),Some(old));
        assert_eq!(e.arena.directory(parent).state,Listing::Unknown);
        assert_eq!(e.arena.totals(parent).0.pending,1);
        assert!(e.arena.directory(parent).queued);
        assert!(e.frontier.contains(&e.arena.token(parent)));
        assert_eq!(fs::read(&path).unwrap(),b"new exact bytes");
    }
    #[test]
    fn pressure_cold_retirement_notifies_only_visible_mount_and_resets_stopped_views() {
        for protected_mode in [Mode::Paused,Mode::Active] {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let cold=e.arena.allocate(root,b"cold",fake_meta(2,2,true,false,1)).unwrap();e.arena.add_child(root,cold,false);
        let protected=e.arena.allocate(root,b"protected",fake_meta(3,3,true,false,1)).unwrap();e.arena.add_child(root,protected,false);
        let nested=e.arena.allocate(protected,b"nested",fake_meta(3,4,true,false,1)).unwrap();e.arena.add_child(protected,nested,false);
        let kept=e.arena.allocate(nested,b"kept.txt",fake_meta(3,5,false,false,5)).unwrap();e.arena.add_child(nested,kept,false);
        let protected_token=e.arena.token(protected);let nested_token=e.arena.token(nested);let kept_token=e.arena.token(kept);let cold_token=e.arena.token(cold);
        let mut dead=Vec::new();for n in 0..96u64{
            let leaf=e.arena.allocate(cold,format!("file{n:03}").as_bytes(),fake_meta(2,100+n,false,false,3)).unwrap();e.arena.add_child(cold,leaf,false);dead.push(e.arena.token(leaf));
        }
        for id in [cold,nested,protected,root]{e.arena.sort_children(id);e.arena.set_state(id,Listing::Done,0);}
        for (view,id,mode,cross) in [(1,root,Mode::Active,false),(2,cold,Mode::Stopped,true),(3,nested,protected_mode,true)]{
            e.subs.insert(view,Subscription{epoch:1,request:1,resolving:false,path:format!("/synthetic/{view}").into(),root:Some(e.arena.token(id)),expected:None,cross,summary_only:false,force_pending:false,mode,revision:0,status:"complete",reset:false});
        }
        let before=e.arena.totals(root);let _=e.arena.take_changes(&HashSet::new());
        assert!(e.arena.changed.is_empty());assert!(e.removals.is_empty());
        e.reclaim(root).unwrap();
        assert!(dead.iter().all(|&t|e.arena.live(t).is_none()));
        assert_eq!(e.arena.live(cold_token),Some(cold));assert_eq!(e.arena.live(protected_token),Some(protected));assert_eq!(e.arena.live(nested_token),Some(nested));assert_eq!(e.arena.live(kept_token),Some(kept));
        assert_eq!(e.arena.totals(root).0.allocated,before.0.allocated);
        assert_eq!(e.arena.totals(root).1.allocated,before.1.allocated-96*3);
        assert_eq!(e.arena.totals(cold).1.allocated,1);assert_eq!(e.arena.totals(cold).1.pending,1);
        assert!(e.removals.is_empty());assert!(e.arena.changed.iter().all(|&t|e.arena.live(t).is_some()));
        assert!(e.arena.changed.contains(&cold_token));assert!(e.arena.changed.len()<=2);
        let mut out=Vec::<u8>::new();e.publish(&mut out).unwrap();
        let read=|bytes:&[u8]|->Vec<Value>{bytes.split(|&x|x==b'\n').filter(|l|!l.is_empty()).map(|l|serde_json::from_slice(l).unwrap()).collect()};
        let events=read(&out);assert!(events.iter().any(|v|v["id"]==1 && v["type"]=="rows"));
        assert!(!events.iter().any(|v|v["type"]=="remove"));
        // Stopped and paused views resume with an explicit new begin/reset;
        // the cold view is now empty/pending, while the protected nested
        // view receives its exact surviving row identity.
        out.clear();e.command(json!({"op":"resume","id":2,"request":1}),&mut out).unwrap();e.command(json!({"op":"resume","id":3,"request":1}),&mut out).unwrap();e.publish(&mut out).unwrap();
        let events=read(&out);for id in [2,3]{assert!(events.iter().any(|v|v["id"]==id && v["type"]=="begin"));}
        assert!(!events.iter().any(|v|v["id"]==2 && v["type"]=="rows" && v["rows"].as_array().is_some_and(|r|!r.is_empty())));
        assert!(events.iter().any(|v|v["id"]==3 && v["type"]=="rows" && v["rows"].as_array().is_some_and(|rows|rows.iter().any(|r|r[0]==kept_token))));
        assert_eq!(e.arena.live(kept_token),Some(kept));
        // Actual new subscription path resolves to the same retained mount,
        // but obtains a full reset rather than inheriting retired old rows.
        out.clear();e.command(json!({"op":"subscribe","version":1,"id":4,"request":1,"path":"/cold","cross_mounts":true}),&mut out).unwrap();
        let Some(Job::Resolve{epoch,id,..})=e.resolves.pop_front() else {panic!("missing new resolve")};assert_eq!(id,4);
        e.resolved(id,epoch,Ok(("/cold".into(),vec![(OsString::new(),fake_meta(1,1,true,false,1)),("cold".into(),fake_meta(2,2,true,false,1))])),&mut out).unwrap();e.publish(&mut out).unwrap();
        assert_eq!(e.subs[&4].root,Some(cold_token));
        let events=read(&out);assert!(events.iter().any(|v|v["id"]==4 && v["type"]=="begin"));
        assert!(!events.iter().any(|v|v["id"]==4 && v["type"]=="rows" && v["rows"].as_array().is_some_and(|r|!r.is_empty())));
        }
    }
    #[test]
    fn pressure_candidate_batch_is_bounded_and_keeps_exact_oldest_order() {
        let mut candidates = ReclaimCandidates::new();
        let mut reference = Vec::new();
        for id in (0..100_003u32).rev() {
            let candidate = ((u64::from(id) * 1237) % 401, id);
            reference.push(candidate);
            candidates.insert(candidate);
        }
        reference.sort_unstable();
        assert!(std::mem::size_of::<ReclaimCandidates>() <= 1040);
        assert_eq!(candidates.iter().collect::<Vec<_>>(), reference[..RECLAIM_BATCH]);
    }
    #[test]
    fn pressure_reclaim_exact_oldest_batch_preserves_protected_branch() {
        let mut e = Engine::new(MAX_CACHE, 1);
        let root = e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();
        e.arena.root = Some(root);
        let mut tokens = Vec::new();
        for i in 0..96u32 {
            let p = e.arena.allocate(root,format!("cold-{i:02}").as_bytes(),fake_meta(1,u64::from(i)+2,true,false,1)).unwrap();
            e.arena.add_child(root,p,false);
            e.arena.set_state(p,Listing::Done,0);
            tokens.push(e.arena.token(p));
        }
        let protect = e.arena.live(tokens[0]).unwrap();
        e.arena.set_state(root,Listing::Done,0);
        e.reclaim(protect).unwrap();
        assert!(e.arena.live(tokens[0]).is_some());
        for (i, token) in tokens.iter().enumerate().skip(1) {
            assert_eq!(e.arena.live(*token).is_none(), i <= RECLAIM_BATCH);
        }
        assert_eq!(e.arena.free.len(), RECLAIM_BATCH);
        assert_eq!(e.arena.directory(root).children.len(), 96 - RECLAIM_BATCH);
    }
    #[test]
    fn pressure_reclaim_skips_empty_retained_mounts_and_keeps_immediate_rows() {
        let mut e = Engine::new(MAX_CACHE, 1);
        let root = e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();
        e.arena.root = Some(root);
        let mut mounts = Vec::new();
        let mut leaves = Vec::new();
        // These older empty mounts must not fill the bounded candidate batch.
        for i in 0..(RECLAIM_BATCH+16) {
            let m = e.arena.allocate(root,format!("empty-{i:02}").as_bytes(),fake_meta(2,(i+2) as u64,true,false,1)).unwrap();
            e.arena.add_child(root,m,false);
            e.arena.set_state(m,Listing::Done,0);
            mounts.push(e.arena.token(m));
        }
        for i in 0..RECLAIM_BATCH {
            let m = e.arena.allocate(root,format!("data-{i:02}").as_bytes(),fake_meta(2,(i+1000) as u64,true,false,1)).unwrap();
            e.arena.add_child(root,m,false);
            let leaf = e.arena.allocate(m,b"leaf",fake_meta(2,(i+2000) as u64,false,false,7)).unwrap();
            e.arena.add_child(m,leaf,false);
            e.arena.set_state(m,Listing::Done,0);
            mounts.push(e.arena.token(m));
            leaves.push(e.arena.token(leaf));
        }
        e.arena.set_state(root,Listing::Done,0);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/synthetic".into(),root:Some(e.arena.token(root)),expected:None,cross:false,summary_only:true,force_pending:false,mode:Mode::Active,revision:0,status:"scanning",reset:false});
        e.reclaim(root).unwrap();
        assert!(mounts.iter().all(|&token|e.arena.live(token).is_some()));
        assert!(leaves.iter().all(|&token|e.arena.live(token).is_none()));
        assert_eq!(e.arena.directory(root).children.len(),mounts.len());
        assert_eq!(e.arena.free.len(),RECLAIM_BATCH);
    }
    #[test]
    fn pressure_replacement_reuses_existing_full_parent_child_slot() {
        let mut a = Arena::new(Budget::fixed(MAX_CACHE));
        let root = a.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();
        a.root=Some(root);
        for i in 0..4u32 {
            let child=a.allocate(root,format!("file{i}").as_bytes(),fake_meta(1,u64::from(i)+2,false,false,3)).unwrap();
            a.add_child(root,child,false);
        }
        a.prepare(root);
        let cap=a.directory(root).children.capacity();
        assert_eq!(cap,a.directory(root).children.len());
        let (old,slot)=a.find_listed(root,b"file0").unwrap();
        let token=a.token(old);
        let before=a.totals(root).0.allocated;
        a.budget=Budget::fixed(a.estimate());
        // Baseline reserve assumed a fifth child although replacement only
        // edits an existing slot. Exact fixed budget rejects that growth.
        assert!(a.room(root,b"file0",false,false,false,None).is_err());
        let (new,removed)=a.replace_child(root,old,slot,b"file0",fake_meta(1,100,false,false,9)).unwrap();
        assert_eq!(removed,token);assert!(a.live(token).is_none());
        assert!(a.new_dirty_slots(root,Some(old)).is_err());
        assert_eq!(a.find_listed(root,b"file0"),Some((new,slot)));
        assert_eq!(a.directory(root).children.capacity(),cap);
        assert_eq!(a.totals(root).0.allocated,before+6);
    }
    #[test]
    fn pressure_replacement_reclaims_cold_cache_then_readmits_exact_live_slot() {
        let mut e=Engine::new(MAX_CACHE,1);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();e.arena.root=Some(root);
        let active=e.arena.allocate(root,b"active",fake_meta(1,2,true,false,1)).unwrap();e.arena.add_child(root,active,false);
        let cold=e.arena.allocate(root,b"cold",fake_meta(1,3,true,false,1)).unwrap();e.arena.add_child(root,cold,false);
        let old=e.arena.allocate(active,b"target",fake_meta(1,4,false,false,3)).unwrap();e.arena.add_child(active,old,false);
        let mut n=0;let mut cold_leaves=Vec::new();
        while e.arena.nodes.len()<e.arena.nodes.capacity() {
            let id=e.arena.allocate(cold,format!("c{n:05}").as_bytes(),fake_meta(1,100+n,false,false,7)).unwrap();
            e.arena.add_child(cold,id,false);cold_leaves.push(e.arena.token(id));n+=1;
        }
        assert!(!cold_leaves.is_empty());assert!(e.arena.free.is_empty());
        e.arena.set_state(cold,Listing::Done,0);e.arena.set_state(root,Listing::Done,0);
        e.arena.prepare(active);
        let token=e.arena.token(active);let old_token=e.arena.token(old);let cold_token=e.arena.token(cold);
        e.subs.insert(1,Subscription{epoch:1,request:1,resolving:false,path:"/synthetic/active".into(),root:Some(token),expected:None,cross:false,summary_only:true,force_pending:false,mode:Mode::Active,revision:0,status:"scanning",reset:false});
        let generation=e.arena.directory(active).generation;
        let (old_id,slot)=e.arena.find_listed(active,b"target").unwrap();assert_eq!(old_id,old);
        let meta=fake_meta(1,10_000,false,false,19);
        e.arena.budget=Budget::fixed(e.arena.estimate());
        // Prior Arena-only replacement would stop the actual directory scan.
        assert!(e.arena.replace_child(active,old,slot,b"target",meta).is_err());
        assert_eq!(e.arena.live(old_token),Some(old));
        // Invalid/replaced slot must not enter reclamation/alter unrelated cold cache.
        assert!(e.replace_listed(active,old,Some(999),b"target",meta).is_err());
        assert!(cold_leaves.iter().all(|&t|e.arena.live(t).is_some()));
        e.merge(token,generation,ListingChunk{names:b"target".to_vec(),entries:vec![Entry{offset:0,len:6,meta}],errors:0,cursor:None,finished:true,fatal: None, diagnostics: Vec::new(),directory_meta:None,opened_membership:None}).unwrap();
        assert_eq!(e.arena.directory(active).state,Listing::Done);
        assert!(e.arena.live(old_token).is_none());
        let replacement=e.arena.directory(active).children[0];
        assert!(e.arena.matches(replacement,meta));
        assert_eq!(e.arena.directory(active).children.len(),1);
        assert_eq!(e.arena.directory(active).generation,generation);
        assert_eq!(e.arena.totals(active).0.allocated,20);
        assert_eq!(e.arena.live(cold_token),Some(cold));
        assert!(cold_leaves.iter().all(|&t|e.arena.live(t).is_none()));
        assert_eq!(e.arena.totals(root).0.allocated,22);
        assert!(e.removals.contains(&(token,old_token)));
    }
    #[test]
    fn adaptive_active_tree_complete_beyond_previous_64mib_without_real_files() {
        // A generated many-directory scan drives the same merge/identity/totals
        // machinery as a real whole drive. No filesystem creation or traversal.
        let budget = Budget::synthetic(memory::Memory { available: 1024*1024*1024, capacity: 2*1024*1024*1024 });
        let mut e = Engine::with_budget(budget, 1);
        let root = e.arena.allocate(NONE, b"", fake_meta(1, 1, true, false, 1)).unwrap();
        e.arena.root = Some(root);
        let token = e.arena.token(root);
        e.subs.insert(1, Subscription { epoch: 1, request: 1, resolving: false,
            path: PathBuf::from("/synthetic"), root: Some(token), expected: None,
            cross: true, summary_only: true, force_pending: false, mode: Mode::Active,
            revision: 0, status: "scanning", reset: true });
        e.arena.prepare(root);
        const DIRS: usize = 128;
        const FILES: usize = 12_000;
        fn chunk(first: usize, count: usize, dirs: bool, base: u64, finished: bool) -> ListingChunk {
            let mut names = Vec::new(); let mut entries = Vec::new();
            for i in first..first+count {
                let name = format!("entry-{i:06x}");
                let offset = names.len() as u32;
                names.extend_from_slice(name.as_bytes());
                let inode = base + i as u64;
                entries.push(Entry { offset, len:name.len() as u16,
                    meta: fake_meta(1, inode, dirs, false, 1) });
            }
            ListingChunk { names, entries, errors: 0, cursor: None, finished, fatal: None, diagnostics: Vec::new(),
                directory_meta: None, opened_membership: None }
        }
        let generation = e.arena.directory(root).generation;
        e.merge(token, generation, chunk(0, DIRS, true, 2, true)).unwrap();
        assert_eq!(e.arena.directory(root).state, Listing::Done);
        let dirs = e.arena.directory(root).children.clone();
        assert_eq!(dirs.len(), DIRS);
        let no_rows = HashSet::new();
        for (index, child) in dirs.into_iter().enumerate() {
            e.frontier.clear();
            e.arena.directory_mut(child).queued = false;
            e.arena.prepare(child);
            let child_token = e.arena.token(child);
            let generation = e.arena.directory(child).generation;
            for first in (0..FILES).step_by(CHUNK) {
                let count = CHUNK.min(FILES-first);
                let base = u64::from(u32::MAX) + 100_000 + (index*FILES) as u64;
                e.merge(child_token, generation, chunk(first,count,false,base,first+count==FILES)).unwrap();
                assert_ne!(e.arena.directory(child).state, Listing::Error);
                e.frontier.clear(); e.arena.directory_mut(child).queued = false;
                e.arena.take_changes(&no_rows);
            }
            assert_eq!(e.arena.directory(child).state, Listing::Done);
            assert!(e.arena.directory(child).work.is_none());
        }
        let total = e.arena.totals(root).1;
        let expected = 1 + DIRS + DIRS*FILES;
        assert_eq!(total.items, expected as u32);
        assert_eq!(total.allocated, expected as u64);
        assert_eq!(total.pending, 0); assert_eq!(total.errors, 0);
        assert!(e.fatal.is_empty());
        assert!(e.arena.estimate() > MAX_CACHE, "the old arbitrary cap was crossed");
        assert!(e.arena.estimate() / expected < 128, "packed capacity bytes per entry");
        assert_eq!(e.arena.directory_bytes,e.arena.dirs.iter().flatten().map(Directory::heap_bytes).sum::<usize>());
        assert_eq!(e.arena.directory_slack,e.arena.dirs.iter().flatten().map(Directory::slack_bytes).sum::<usize>());
        eprintln!("USAGE_SYNTHETIC_COMPLETE entries={expected} capacity_bytes={} capacity_per_entry={} node_bytes={} directory_bytes={}",
            e.arena.estimate(), e.arena.estimate()/expected, std::mem::size_of::<Node>(), std::mem::size_of::<Directory>());
    }
    #[test]
    fn refresh_reuses_sorted_slots_and_handles_external_entries() {
        let mut e = Engine::new(MAX_CACHE, 1);
        let a = &mut e.arena;
        let root = a.allocate(NONE, b"", fake_meta(1, 1, true, false, 1)).unwrap();
        a.root = Some(root);
        for i in (0..512u64).rev() {
            let name = format!("f{i:04}");
            let id = a.allocate(root, name.as_bytes(), fake_meta(1, i + 2, false, false, 1)).unwrap();
            a.add_child(root, id, false);
        }
        a.prepare(root);
        let extra = a.allocate(root, b"x", fake_meta(1, 900, false, false, 1)).unwrap();
        a.add_child(root, extra, true);
        for i in (0..512u64).rev() {
            let name = format!("f{i:04}");
            let (old, slot) = a.find_listed(root, name.as_bytes()).unwrap();
            assert_eq!(slot, Some(i as usize));
            let m = fake_meta(1, i + 1000, false, false, 2);
            let (new, token) = a.replace_child(root, old, slot, name.as_bytes(), m).unwrap();
            assert!(a.live(token).is_none());
            assert_eq!(a.find_listed(root, name.as_bytes()), Some((new, slot)));
            assert!(a.matches(new, m));
        }
        let (old, slot) = a.find_listed(root, b"x").unwrap();
        assert_eq!((old, slot), (extra, None));
        let m = fake_meta(1, 999, false, false, 3);
        let (new, _) = a.replace_child(root, old, slot, b"x", m).unwrap();
        assert_eq!(a.find_listed(root, b"x"), Some((new, None)));
        assert_eq!(a.totals(root).0.allocated, 1028);
        // A delayed child invalidation after a directory became a file.
        e.invalidate(Path::new("/x/stale"), false).unwrap();
        assert_eq!(e.arena.lookup(Path::new("/x")), Some(new));
    }

    #[test]
    fn checked_pause_before_resolution_waits_for_verified_begin() {
        let (events, rx) = mpsc::sync_channel(16);
        let mut out = NativeSink {
            events,
            wake: Arc::new(create_wake().unwrap()),
            rows: None,
        };
        let mut e = Engine::new(MAX_CACHE, 1);
        let (cmd, path, expected) = Request::SubscribeChecked {
            view: 1, request: 7, path: "/".into(), cross_mounts: false,
            force: false, dev: 1, ino: 2,
        }.into_command();
        e.command_path(cmd, path, expected, &mut out).unwrap();
        e.command(json!({"op":"pause","id":1,"request":7}), &mut out).unwrap();
        assert!(matches!(rx.try_recv(), Ok(Event::State { status: Status::Paused, .. })));
        let Some(Job::Resolve { epoch, .. }) = e.resolves.pop_front() else { panic!() };
        let parts = vec![(OsString::new(), fake_meta(1, 2, true, false, 1))];
        e.resolved(1, epoch, Ok(("/".into(), parts)), &mut out).unwrap();
        e.publish(&mut out).unwrap();
        assert!(rx.try_recv().is_err());
        e.command(json!({"op":"resume","id":1,"request":7}), &mut out).unwrap();
        e.publish(&mut out).unwrap();
        assert!(matches!(rx.try_recv(), Ok(Event::Begin { root_identity: Some((1, 2)), .. })));
    }

    #[test]
    fn explicit_stop_rejects_late_parent_listing_without_losing_child() {
        let mut e = Engine::new(MAX_CACHE, 1);
        let mut out = Vec::new();
        let base = (OsString::new(), fake_meta(1, 1, true, false, 1));
        let sub = (OsString::from("sub"), fake_meta(1, 2, true, false, 1));
        for (view, path, parts) in [(1, "/", vec![base.clone()]), (2, "/sub", vec![base, sub])] {
            e.command(json!({"op":"subscribe","version":PROTOCOL,"id":view,
                "request":view,"path":path}), &mut out).unwrap();
            let Some(Job::Resolve { epoch, .. }) = e.resolves.pop_front() else { panic!() };
            e.resolved(view, epoch, Ok((path.into(), parts)), &mut out).unwrap();
        }
        let root = e.root(&e.subs[&1]).unwrap();
        let child = e.root(&e.subs[&2]).unwrap();
        for id in [root, child] {
            e.arena.prepare(id);
            e.arena.directory_mut(id).inflight = true;
            e.work.insert(e.arena.token(id));
        }
        let token = e.arena.token(root);
        let generation = e.arena.directory(root).generation;
        e.command(json!({"op":"pause","id":1}), &mut out).unwrap();
        e.cancel_unused(None);
        assert!(e.work.contains(&token));
        e.command(json!({"op":"stop","id":1}), &mut out).unwrap();
        assert!(!e.work.contains(&token));
        assert_ne!(generation, e.arena.directory(root).generation);
        e.merge(token, generation, ListingChunk {
            names: vec![], entries: vec![], errors: 0, cursor: None,
            finished: true, fatal: None, diagnostics: Vec::new(), directory_meta: None, opened_membership: None,
        }).unwrap();
        assert_eq!(e.root(&e.subs[&2]), Some(child));
        assert!(e.work.contains(&e.arena.token(child)));
        assert_eq!(e.arena.directory(root).state, Listing::Unknown);
        assert_eq!(e.arena.directory(child).state, Listing::Reading);
    }

    #[test]
    fn mount_scope_and_cycle_filtering() {
        let mut e = Engine::new(MAX_CACHE, 2);
        let root = e
            .arena
            .allocate(NONE, b"", fake_meta(1, 1, true, false, 1))
            .unwrap();
        e.arena.root = Some(root);
        assert!(std::mem::size_of::<Node>() <= 40);
        assert!(std::mem::size_of::<Totals>() <= 32);
        assert!(e.arena.directory(root).all.is_none());
        let mount = e
            .arena
            .allocate(root, b"mnt", fake_meta(2, 2, true, false, 2))
            .unwrap();
        e.arena.add_child(root, mount, false);
        let leaf = e
            .arena
            .allocate(mount, b"leaf", fake_meta(2, 0, false, false, 20))
            .unwrap();
        e.arena.add_child(mount, leaf, false);
        let ordinary = e
            .arena
            .allocate(root, b"file", fake_meta(1, 0, false, false, 10))
            .unwrap();
        e.arena.add_child(root, ordinary, false);
        let cycle = e
            .arena
            .allocate(root, b"loop", fake_meta(1, 1, true, false, 1))
            .unwrap();
        e.arena.add_child(root, cycle, false);
        assert_eq!(e.arena.directory(cycle).state, Listing::Error);
        assert!(e.arena.node(cycle).flags & CYCLE != 0);
        let (same, all) = e.arena.totals(root);
        assert_eq!((same.allocated, all.allocated), (12, 34));
        assert!(e.arena.directory(root).all.is_some());
        assert_eq!((same.pending, all.pending), (1, 2));
        assert!(!e.arena.contains(root, mount, false));
        assert!(e.arena.contains(root, mount, true));
        let tok = e.arena.token(root);
        for (id, cross) in [(1, false), (2, true)] {
            e.subs.insert(
                id,
                Subscription {
                    epoch: id,
                    request: id,
                    resolving: false,
                    path: PathBuf::from("/fixture"),
                    root: Some(tok),
                    expected: None,
                    cross,
                    summary_only: false,
                    force_pending: false,
                    mode: Mode::Active,
                    revision: 0,
                    status: "scanning",
                    reset: true,
                },
            );
            if id == 1 {
                assert!(!e.demand(mount));
            } else {
                assert!(e.demand(mount));
            }
        }
        e.seed(root, false).unwrap();
        assert!(!e.arena.directory(mount).queued);
        e.seed(root, true).unwrap();
        assert!(e.arena.directory(mount).queued);
        let mut out = Vec::new();
        e.publish(&mut out).unwrap();
        let events = expand_events(&out);
        let row = |i| {
            events
                .iter()
                .find(|v| v["type"] == "row" && v["id"] == i && v["name"] == "mnt")
                .unwrap()
        };
        assert_eq!(row(1)["allocated"], 0);
        assert_eq!(row(1)["excluded"], true);
        assert_eq!(row(2)["allocated"], 22);
        assert_eq!(row(2)["excluded"], false);
    }
    #[test]
    fn cross_mount_properties_refresh_only_uncovered_completed_cache() {
        let mut e=Engine::new(MAX_CACHE,2);
        let root=e.arena.allocate(NONE,b"",fake_meta(1,1,true,false,1)).unwrap();
        e.arena.root=Some(root);
        let local=e.arena.allocate(root,b"local",fake_meta(1,2,true,false,2)).unwrap();
        e.arena.add_child(root,local,false);
        let local_file=e.arena.allocate(local,b"leaf",fake_meta(1,3,false,false,10)).unwrap();
        e.arena.add_child(local,local_file,false);
        let pending=e.arena.allocate(root,b"pending",fake_meta(1,4,true,false,3)).unwrap();
        e.arena.add_child(root,pending,false);
        let mount=e.arena.allocate(root,b"mount",fake_meta(2,1,true,false,4)).unwrap();
        e.arena.add_child(root,mount,false);
        let mount_leaf=e.arena.allocate(mount,b"leaf",fake_meta(2,2,false,false,20)).unwrap();
        e.arena.add_child(mount,mount_leaf,false);
        // Returning to the original device below a different-device
        // ancestor does NOT make this subtree part of a partition scan.
        let nested=e.arena.allocate(mount,b"nested",fake_meta(1,5,true,false,5)).unwrap();
        e.arena.add_child(mount,nested,false);
        let nested_leaf=e.arena.allocate(nested,b"leaf",fake_meta(1,6,false,false,30)).unwrap();
        e.arena.add_child(nested,nested_leaf,false);
        for id in [root,local,mount,nested] {e.arena.set_state(id,Listing::Done,0);}
        assert!(e.arena.directory(root).same.pending>0);
        assert!(!e.arena.contains(root,nested,false));
        for (view,cross,summary_only) in [(1,false,false),(2,true,true)] {
            e.subs.insert(view,Subscription {
                epoch:view,request:view,resolving:false,path:e.arena.path(root),
                root:Some(e.arena.token(root)),expected:None,cross,summary_only,
                force_pending:false,mode:Mode::Active,revision:0,status:"scanning",reset:true,
            });
        }
        e.force_summary(2,root,true).unwrap();
        e.seed(root,true).unwrap();
        for id in [root,local] {
            assert_eq!(e.arena.directory(id).state,Listing::Done);
            assert!(!e.arena.directory(id).queued);
        }
        for id in [pending,mount,nested] {
            assert_eq!(e.arena.directory(id).state,Listing::Unknown);
            assert!(e.arena.directory(id).queued);
        }
        // Count the actual scheduler's initial Scan jobs. Feed synthetic
        // worker results, with changed mounted leaves, rather than touching
        // a real mount or relying on privilege to create one.
        let (tx,rx)=mpsc::sync_channel(2);
        let mut opened=HashMap::<Id,usize>::new();
        let mut out=Vec::new();
        for _ in 0..8 {
            e.claim(&tx);
            let Ok(Job::Scan { token,generation,cursor,.. })=rx.try_recv() else {break};
            e.inflight-=1;
            assert!(cursor.is_none());
            let id=e.arena.live(token).unwrap();
            *opened.entry(id).or_default()+=1;
            let entries:Vec<(&[u8],Meta)>=if id==pending {
                vec![(b"leaf",fake_meta(1,7,false,false,7))]
            }else if id==mount {
                vec![(b"leaf",fake_meta(2,2,false,false,50)),(b"nested",fake_meta(1,5,true,false,5))]
            }else if id==nested {
                vec![(b"leaf",fake_meta(1,6,false,false,60))]
            }else {panic!("unexpected repeated scan")};
            let mut names=Vec::new();
            let mut batch=Vec::new();
            for (name,meta) in entries {
                batch.push(Entry{offset:names.len() as u32,len:name.len() as u16,meta});
                names.extend_from_slice(name);
            }
            e.merge(token,generation,ListingChunk{names,entries:batch,errors:0,cursor:None,finished:true,
                fatal: None, diagnostics: Vec::new(),directory_meta:None,opened_membership:None}).unwrap();
            e.publish(&mut out).unwrap();
        }
        assert_eq!(opened,HashMap::from([(pending,1),(mount,1),(nested,1)]));
        assert_eq!(e.subs[&1].status,"complete");
        assert_eq!(e.subs[&2].status,"complete");
        let events=expand_events(&out);
        let total=events.iter().filter(|v|v["id"]==2&&v["type"]=="summary").last().unwrap();
        assert_eq!(total["status"],"complete");
        assert_eq!(total["allocated"],"141");
        assert_eq!(total["apparent"],"141");
        assert_eq!(total["items"],8);
        assert_eq!(total["errors"],0);
    }

    #[test]
    fn filesystem_refresh_preserves_cached_other_mount_and_its_view() {
        let mut e = Engine::new(MAX_CACHE, 2);
        let root = e
            .arena
            .allocate(NONE, b"", fake_meta(1, 1, true, false, 1))
            .unwrap();
        e.arena.root = Some(root);
        let local = e
            .arena
            .allocate(root, b"local", fake_meta(1, 2, true, false, 2))
            .unwrap();
        e.arena.add_child(root, local, false);
        let mount = e
            .arena
            .allocate(root, b"mount", fake_meta(2, 1, true, false, 3))
            .unwrap();
        e.arena.add_child(root, mount, false);
        let nested = e
            .arena
            .allocate(mount, b"nested", fake_meta(2, 2, true, false, 4))
            .unwrap();
        e.arena.add_child(mount, nested, false);
        let leaf = e
            .arena
            .allocate(nested, b"leaf", fake_meta(2, 3, false, false, 20))
            .unwrap();
        e.arena.add_child(nested, leaf, false);
        for id in [local, nested, mount, root] {
            e.arena.set_state(id, Listing::Done, 0);
        }
        for (view, id, cross) in [(1, root, false), (2, mount, false), (3, root, true)] {
            e.subs.insert(
                view,
                Subscription {
                    epoch: view,
                    request: view,
                    resolving: false,
                    path: e.arena.path(id),
                    root: Some(e.arena.token(id)),
                    expected: None,
                    cross,
                    summary_only: false,
                    force_pending: false,
                    mode: Mode::Active,
                    revision: 0,
                    status: "scanning",
                    reset: true,
                },
            );
        }
        let before = [mount, nested].map(|id| {
            let d = e.arena.directory(id);
            (d.generation, d.rev, d.pair())
        });
        e.force(root, false, false).unwrap();
        for id in [local, root] {
            assert_eq!(e.arena.directory(id).state, Listing::Unknown);
            assert!(e.arena.directory(id).queued);
        }
        for (i, id) in [mount, nested].into_iter().enumerate() {
            let d = e.arena.directory(id);
            assert_eq!((d.generation, d.rev, d.pair()), before[i]);
            assert_eq!(d.state, Listing::Done);
            assert!(!d.queued);
        }
        // Include mounted folders is explicitly a different refresh scope.
        e.force(root, true, false).unwrap();
        for id in [mount, nested] {
            assert_eq!(e.arena.directory(id).state, Listing::Unknown);
            assert!(e.arena.directory(id).queued);
        }
    }

    #[test]
    fn refresh_intent_survives_pause_and_stop_before_root_resolution() {
        for race in ["paused", "stopped_queued", "stopped_inflight"] {
            let f = Fixture::new();
            let child = f.0.join("child");
            fs::create_dir(&child).unwrap();
            let payload = child.join("payload");
            fs::write(&payload, b"a").unwrap();
            let mut h = Harness::new(MAX_CACHE);
            h.subscribe(1, &f.0, false, 1);
            h.drain();
            let old = h.opened.clone();
            let old_size = h.rows(1)["child"]["apparent"].as_u64().unwrap();
            // Changing a regular file in-place does not change directory membership;
            // only a requested refresh should discover these bytes.
            fs::write(&payload, vec![b'z'; 8192]).unwrap();
            h.command(json!({"op":"subscribe","version":PROTOCOL,"id":1,"path":f.0.to_str().unwrap(),"request":2,"force":true}));
            if race == "stopped_inflight" {
                h.e.claim(&h.tx);
                let Job::Resolve {
                    id,
                    epoch,
                    path,
                    expected,
                } = h.rx.try_recv().unwrap()
                else {
                    panic!("missing resolver");
                };
                h.command(json!({"op":"stop","id":1,"request":2}));
                h.e.inflight -= 1;
                h.e.resolved(id, epoch, resolve(path, expected), &mut h.out)
                    .unwrap();
                assert_eq!(h.e.subs[&1].mode, Mode::Stopped);
            } else if race == "stopped_queued" {
                h.command(json!({"op":"stop","id":1,"request":2}));
                assert_eq!(h.e.subs[&1].mode, Mode::Stopped);
                assert!(!h.e.subs[&1].resolving);
            } else {
                h.command(json!({"op":"pause","id":1,"request":2}));
                assert!(h.step()); // resolver completes, but refresh must remain parked
                assert_eq!(h.e.subs[&1].mode, Mode::Paused);
            }
            h.drain();
            assert!(h.e.subs[&1].force_pending);
            assert_eq!(h.opened, old);
            h.command(json!({"op":"resume","id":1,"request":2}));
            h.drain();
            assert_eq!(h.opened[&f.0], old[&f.0] + 1);
            assert_eq!(h.opened[&child], old[&child] + 1);
            assert_eq!(h.rows(1)["child"]["apparent"], old_size + 8191);
            assert_eq!(h.state(1), "complete");
            assert!(!h.e.subs[&1].force_pending);
            let refreshed = h.opened.clone();
            h.command(json!({"op":"pause","id":1,"request":2}));
            h.command(json!({"op":"resume","id":1,"request":2}));
            h.drain();
            assert_eq!(h.opened, refreshed); // consume the force exactly once
        }
    }

    #[test]
    fn stale_cursor_rejects_replaced_directory_and_symlink() {
        let f = Fixture::new();
        let a = f.0.join("slot");
        fs::create_dir(&a).unwrap();
        for i in 0..(CHUNK + 4) {
            fs::write(a.join(format!("{i:04}")), b"x").unwrap();
        }
        let key = Meta::from(fs::metadata(&a).unwrap()).key;
        let first = enumerate(&a, key, None);
        assert!(!first.finished);
        let moved = f.0.join("old");
        fs::rename(&a, &moved).unwrap();
        fs::create_dir(&a).unwrap();
        let later = enumerate(&a, key, first.cursor);
        assert!(later.finished && later.fatal.is_some());
        // A symlink even in an intermediate component must never be opened
        // by a worker; explicit root canonicalization is separate.
        let link = f.0.join("symlink");
        std::os::unix::fs::symlink(&moved, &link).unwrap();
        assert!(open_directory(&link).is_err());
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &a, false, 1);
        h.drain();
        let old = h.e.subs[&1].root.unwrap();
        fs::rename(&a, f.0.join("replaced")).unwrap();
        fs::create_dir(&a).unwrap();
        h.subscribe(2, &a, false, 2);
        h.drain();
        assert!(h.e.arena.live(old).is_none());
        assert_eq!(h.state(1), "error");
        assert_eq!(h.state(2), "complete");
    }
    #[test]
    fn raw_names_safe_and_memory_limit_explicit() {
        let f = Fixture::new();
        fs::write(f.0.join(OsString::from_vec(vec![b'x', 0xff])), b"abc").unwrap();
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &f.0, false, 7);
        h.drain();
        let row = h.rows(1).into_values().next().unwrap();
        assert_eq!(row["name_hex"], "78ff");
        assert_eq!(row["safe"], false);
        assert_eq!(row["request"], 7);
        for i in 0..3000 {
            fs::write(f.0.join(format!("{i:05}-filename")), b"x").unwrap();
        }
        let mut small = Harness::new(64 * 1024);
        small.subscribe(1, &f.0, false, 1);
        small.drain();
        assert_eq!(small.state(1), "error");
        assert!(small.e.arena.estimate() <= 64 * 1024);
    }
    #[test]
    fn exact_mutation_during_old_chunk_never_reopens_directory() {
        let f = Fixture::new();
        for i in 0..700 {
            fs::write(f.0.join(format!("{i:04}")), b"x").unwrap();
        }
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &f.0, false, 1);
        assert!(h.step());
        h.e.claim(&h.tx);
        let Job::Scan {
            token,
            generation,
            path,
            key,
            cursor,
        } = h.rx.try_recv().unwrap()
        else {
            panic!("missing first cursor")
        };
        assert!(cursor.is_none());
        h.opened.insert(path.clone(), 1);
        let chunk = enumerate(&path, key, cursor);
        let e = &chunk.entries[0];
        let deleted = path.join(OsStr::from_bytes(
            &chunk.names[e.offset as usize..e.offset as usize + e.len as usize],
        ));
        fs::remove_file(&deleted).unwrap();
        h.command(json!({"op":"invalidate","path":deleted.to_str().unwrap(),"recursive":false}));
        let root = h.e.arena.live(token).unwrap();
        assert_eq!(h.e.arena.directory(root).generation, generation);
        h.e.inflight -= 1;
        h.e.merge(token, generation, chunk).unwrap();
        h.e.publish(&mut h.out).unwrap();
        assert!(h.e.arena.lookup(&deleted).is_none());
        // Also remove an entry already merged into the index.
        let name =
            h.e.arena
                .name(h.e.arena.directory(root).children[0])
                .to_vec();
        let second = path.join(OsStr::from_bytes(&name));
        fs::remove_file(&second).unwrap();
        h.command(json!({"op":"invalidate","path":second.to_str().unwrap(),"recursive":false}));
        assert_eq!(h.e.arena.directory(root).generation, generation);
        h.drain();
        assert_eq!(h.opened[&f.0], 1);
        assert_eq!(h.rows(1).len(), 698);
        assert_eq!(h.state(1), "complete");
    }
    #[test]
    fn paused_only_cursor_resume_and_stale_request() {
        let f = Fixture::new();
        for i in 0..600 {
            fs::write(f.0.join(format!("{i:04}")), b"x").unwrap();
        }
        let mut h = Harness::new(MAX_CACHE);
        h.subscribe(1, &f.0, false, 7);
        assert!(h.step());
        assert!(h.step());
        h.command(json!({"op":"pause","id":1,"request":6})); // stale UI command
        assert_eq!(h.e.subs[&1].mode, Mode::Active);
        h.command(json!({"op":"pause","id":1,"request":7}));
        h.drain();
        assert_eq!(h.state(1), "paused");
        assert_eq!(h.opened[&f.0], 1);
        h.command(json!({"op":"resume","id":1,"request":7}));
        h.drain();
        assert_eq!(h.state(1), "complete");
        assert_eq!(h.opened[&f.0], 1);
        assert_eq!(h.rows(1).len(), 600);
    }
}
