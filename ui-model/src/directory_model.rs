use std::{cmp::Ordering, collections::HashMap, slice, sync::Arc};
const RECORD: usize = 32;
const MAX_CHANGES: usize = 4096;
const NEW: u32 = 1 << 31;
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Entry {
    size: u64,
    time: i64,
    offset: u32,
    len: u32,
    flags: u32,
    id: u32,
}
#[derive(Default)]
struct Set {
    items: Vec<Entry>,
    arena: Vec<u8>,
}
impl Set {
    fn parse(raw: &[u8]) -> Option<Self> {
        let n = u32::from_le_bytes(raw.get(..4)?.try_into().ok()?) as usize;
        if n >= NEW as usize {
            return None;
        }
        let end = 4usize.checked_add(n.checked_mul(RECORD)?)?;
        let arena = raw.get(end..)?;
        let mut items = Vec::new();
        items.try_reserve_exact(n).ok()?;
        for a in raw[4..end].chunks_exact(RECORD) {
            let e = Entry {
                size: u64::from_le_bytes(a[0..8].try_into().ok()?),
                time: i64::from_le_bytes(a[8..16].try_into().ok()?),
                offset: u32::from_le_bytes(a[16..20].try_into().ok()?),
                len: u32::from_le_bytes(a[20..24].try_into().ok()?),
                flags: u32::from_le_bytes(a[24..28].try_into().ok()?),
                id: u32::from_le_bytes(a[28..32].try_into().ok()?),
            };
            let start = e.offset as usize;
            let end = start.checked_add(e.len as usize)?;
            let icon_end = end.checked_add((e.flags >> 8) as usize)?;
            if e.len == 0 || icon_end > arena.len() {
                return None;
            }
            // Raw names may contain non-UTF8 bytes; don't lossy-decode in the model.
            if arena[start..end].contains(&0) {
                return None;
            }
            items.push(e);
        }
        let mut owned = Vec::new();
        owned.try_reserve_exact(arena.len()).ok()?;
        owned.extend_from_slice(arena);
        Some(Self {
            items,
            arena: owned,
        })
    }
    fn name(&self, e: Entry) -> &[u8] {
        &self.arena[e.offset as usize..e.offset as usize + e.len as usize]
    }
    fn icon(&self, e: Entry) -> &[u8] {
        let start = e.offset as usize + e.len as usize;
        &self.arena[start..start + (e.flags >> 8) as usize]
    }
    fn identity(&self, i: u32) -> (&[u8], u32) {
        let e = self.items[i as usize];
        (self.name(e), e.id)
    }
}
#[derive(Default)]
pub struct Snapshot {
    set: Arc<Set>,
    rows: Vec<u32>,
}
impl Snapshot {
    fn try_sorted(set: Arc<Set>, hidden: bool, col: u32, desc: bool) -> Option<Self> {
        let mut rows = Vec::new();
        rows.try_reserve_exact(set.items.len()).ok()?;
        rows.extend(
            set.items
                .iter()
                .enumerate()
                .filter(|(_, e)| hidden || set.name(**e)[0] != b'.')
                .map(|(i, _)| i as u32),
        );
        rows.sort_unstable_by(|&i, &j| {
            let a = set.items[i as usize];
            let b = set.items[j as usize];
            let dir = (b.flags & 1).cmp(&(a.flags & 1));
            if dir != Ordering::Equal {
                return dir;
            }
            let an = set.name(a);
            let bn = set.name(b);
            let by_name = || {
                an.iter()
                    .map(u8::to_ascii_lowercase)
                    .cmp(bn.iter().map(u8::to_ascii_lowercase))
                    .then_with(|| an.cmp(bn))
                    .then_with(|| a.id.cmp(&b.id))
            };
            let v = match col {
                1 => a.size.cmp(&b.size).then_with(by_name),
                2 => a.time.cmp(&b.time).then_with(by_name),
                _ => by_name(),
            };
            if desc { v.reverse() } else { v }
        });
        Some(Self { set, rows })
    }
    #[cfg(test)]
    fn sorted(set: Arc<Set>, hidden: bool, col: u32, desc: bool) -> Self {
        Self::try_sorted(set, hidden, col, desc).unwrap()
    }
    fn view(&self, i: u32, source: u32) -> Option<Row> {
        let e = *self.set.items.get(i as usize)?;
        let name = self.set.name(e);
        let icon = self.set.icon(e);
        Some(Row {
            size: e.size,
            time: e.time,
            flags: e.flags,
            id: e.id,
            source,
            name: name.as_ptr(),
            name_len: e.len,
            icon: icon.as_ptr(),
            icon_len: icon.len() as u32,
        })
    }
    fn changed(&self, a: u32, other: &Self, b: u32) -> bool {
        let x = self.set.items[a as usize];
        let y = other.set.items[b as usize];
        x.size != y.size
            || x.time != y.time
            || x.flags != y.flags
            || x.id != y.id
            || self.set.icon(x) != other.set.icon(y)
    }
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Row {
    pub size: u64,
    pub time: i64,
    pub name: *const u8,
    pub icon: *const u8,
    pub name_len: u32,
    pub icon_len: u32,
    pub flags: u32,
    pub id: u32,
    pub source: u32,
}
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Op {
    pub kind: u32,
    pub first: u32,
    pub last: u32,
}
const RESET: u32 = 0;
const SAME: u32 = 1;
const INCREMENTAL: u32 = 2;
const REMOVE: u32 = 1;
const INSERT: u32 = 2;
const CHANGE: u32 = 3;
pub struct Transition {
    old: Arc<Snapshot>,
    new: Arc<Snapshot>,
    mode: u32,
    rows: Vec<u32>,
    ops: Vec<Op>,
    next: usize,
}
fn runs(flags: impl IntoIterator<Item = bool>, kind: u32) -> Option<Vec<Op>> {
    let mut ops = Vec::<Op>::new();
    for (i, flag) in flags.into_iter().enumerate() {
        if flag {
            let i = i as u32;
            if let Some(last) = ops.last_mut().filter(|last| last.last + 1 == i) {
                last.last = i;
            } else {
                if ops.len() >= MAX_CHANGES || ops.try_reserve(1).is_err() {
                    return None;
                }
                ops.push(Op {
                    kind,
                    first: i,
                    last: i,
                });
            }
        }
    }
    Some(ops)
}
fn try_flags(len: usize) -> Option<Vec<bool>> {
    let mut out = Vec::new();
    out.try_reserve_exact(len).ok()?;
    out.resize(len, false);
    Some(out)
}
impl Transition {
    fn new(old: Arc<Snapshot>, new: Arc<Snapshot>) -> Self {
        let mut t = Self {
            old,
            new,
            mode: RESET,
            rows: Vec::new(),
            ops: Vec::new(),
            next: 0,
        };
        let a = &t.old;
        let b = &t.new;
        // Resorts and hidden-file toggles share the immutable arena. Its
        // indices identify entries exactly, even when MTP names repeat.
        if Arc::ptr_eq(&a.set, &b.set) {
            if a.rows == b.rows {
                t.mode = SAME;
                return t;
            }
            let (long, short, kind) = if a.rows.len() > b.rows.len() {
                (&a.rows, &b.rows, REMOVE)
            } else {
                (&b.rows, &a.rows, INSERT)
            };
            if long.len() == short.len() || long.len() - short.len() > MAX_CHANGES {
                return t;
            }
            // A visibility-only change preserves the order of every retained
            // row. A simultaneous reorder still requires a model reset.
            let mut retained = short.iter().peekable();
            let edits = long.iter().map(|id| retained.next_if_eq(&id).is_none());
            let Some(mut ops) = runs(edits, kind) else {
                return t;
            };
            if retained.next().is_some() || t.rows.try_reserve_exact(long.len()).is_err() {
                return t;
            }
            if kind == REMOVE {
                ops.reverse();
            }
            t.rows.extend_from_slice(&a.rows);
            t.ops = ops;
            t.mode = INCREMENTAL;
            return t;
        }
        if a.rows.len() == b.rows.len()
            && a.rows
                .iter()
                .zip(&b.rows)
                .all(|(&i, &j)| a.set.identity(i) == b.set.identity(j))
        {
            if let Some(ops) = runs(
                a.rows
                    .iter()
                    .zip(&b.rows)
                    .map(|(&i, &j)| a.changed(i, b, j)),
                CHANGE,
            ) {
                t.mode = SAME;
                t.ops = ops;
            } else if !a.rows.is_empty() && t.ops.try_reserve_exact(1).is_ok() {
                // The identity sequence did not change. Coalesce pathological
                // alternating metadata updates without a reset or large op list.
                t.mode = SAME;
                t.ops.push(Op {
                    kind: CHANGE,
                    first: 0,
                    last: a.rows.len() as u32 - 1,
                });
            }
            return t;
        }
        let mut lookup = HashMap::new();
        if lookup.try_reserve(a.rows.len()).is_err() {
            return t;
        }
        for (i, &id) in a.rows.iter().enumerate() {
            if lookup.insert(a.set.identity(id), i).is_some() {
                return t;
            }
        }
        let (Some(mut keep), Some(mut insert)) = (try_flags(a.rows.len()), try_flags(b.rows.len()))
        else {
            return t;
        };
        let mut previous = None;
        let mut changes = 0;
        for (i, &id) in b.rows.iter().enumerate() {
            if let Some(&orig) = lookup.get(&b.set.identity(id)) {
                if previous.is_some_and(|p| orig <= p) {
                    return t;
                }
                previous = Some(orig);
                keep[orig] = true
            } else {
                insert[i] = true;
                changes += 1;
                if changes > MAX_CHANGES {
                    return t;
                }
            }
        }
        changes += keep.iter().filter(|&&v| !v).count();
        if changes > MAX_CHANGES {
            return t;
        }
        let (Some(mut removes), Some(inserts)) = (
            runs(keep.into_iter().map(|v| !v), REMOVE),
            runs(insert, INSERT),
        ) else {
            return t;
        };
        if removes.try_reserve(inserts.len()).is_err()
            || t.rows
                .try_reserve_exact(a.rows.len().max(b.rows.len()))
                .is_err()
        {
            return t;
        }
        t.mode = INCREMENTAL;
        t.rows.extend_from_slice(&a.rows);
        removes.reverse();
        removes.extend(inserts);
        t.ops = removes;
        t
    }
    fn step(&mut self) -> bool {
        let Some(&op) = self.ops.get(self.next) else {
            return false;
        };
        let a = op.first as usize;
        let b = op.last as usize + 1;
        match op.kind {
            REMOVE => {
                if b > self.rows.len() {
                    return false;
                }
                self.rows.drain(a..b);
            }
            INSERT => {
                if a > self.rows.len() || b > self.new.rows.len() {
                    return false;
                }
                self.rows
                    .splice(a..a, self.new.rows[a..b].iter().map(|i| i | NEW));
            }
            CHANGE => {}
            _ => return false,
        };
        self.next += 1;
        true
    }
    fn row(&self, r: usize) -> Option<Row> {
        let id = *self.rows.get(r)?;
        if id & NEW != 0 {
            self.new.view(id & !NEW, 1)
        } else {
            self.old.view(id, 0)
        }
    }
}
// FFI ownership: snapshot handles are Box<Arc<Snapshot>> and immutable. The
// GUI keeps an owning shared_ptr while a worker uses a handle. Rows borrow
// the snapshot arena; consume immediately and never retain after release.
// Transitions are unique, GUI-thread handles; old/new snapshots are held
// internally until drop. C++ must call step only inside matching Qt begin/end.
fn boxed(s: Snapshot) -> *mut Arc<Snapshot> {
    Box::into_raw(Box::new(Arc::new(s)))
}
#[unsafe(no_mangle)]
pub extern "C" fn myfm_snapshot_empty() -> *mut Arc<Snapshot> {
    boxed(Snapshot::default())
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_parse(
    raw: *const u8,
    len: usize,
    hidden: bool,
    col: u32,
    desc: bool,
) -> *mut Arc<Snapshot> {
    if raw.is_null() || len > isize::MAX as usize {
        return std::ptr::null_mut();
    }
    let bytes = unsafe { slice::from_raw_parts(raw, len) };
    Set::parse(bytes)
        .and_then(|s| Snapshot::try_sorted(Arc::new(s), hidden, col, desc))
        .map_or(std::ptr::null_mut(), boxed)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_resort(
    s: *const Arc<Snapshot>,
    hidden: bool,
    col: u32,
    desc: bool,
) -> *mut Arc<Snapshot> {
    let Some(s) = (unsafe { s.as_ref() }) else {
        return std::ptr::null_mut();
    };
    Snapshot::try_sorted(s.set.clone(), hidden, col, desc).map_or(std::ptr::null_mut(), boxed)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_drop(s: *mut Arc<Snapshot>) {
    if !s.is_null() {
        drop(unsafe { Box::from_raw(s) })
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_count(s: *const Arc<Snapshot>, all: bool) -> u32 {
    unsafe { s.as_ref() }.map_or(0, |s| {
        if all {
            s.set.items.len() as u32
        } else {
            s.rows.len() as u32
        }
    })
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_row(
    s: *const Arc<Snapshot>,
    index: u32,
    all: bool,
    out: *mut Row,
) -> bool {
    let Some(s) = (unsafe { s.as_ref() }) else {
        return false;
    };
    let id = if all {
        index
    } else {
        let Some(&i) = s.rows.get(index as usize) else {
            return false;
        };
        i
    };
    let Some(row) = s.view(id, 0) else {
        return false;
    };
    if out.is_null() {
        return false;
    }
    unsafe { out.write(row) };
    true
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_new(
    old: *const Arc<Snapshot>,
    new: *const Arc<Snapshot>,
) -> *mut Transition {
    let (Some(a), Some(b)) = (unsafe { old.as_ref() }, unsafe { new.as_ref() }) else {
        return std::ptr::null_mut();
    };
    Box::into_raw(Box::new(Transition::new(a.clone(), b.clone())))
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_drop(t: *mut Transition) {
    if !t.is_null() {
        drop(unsafe { Box::from_raw(t) })
    }
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_mode(t: *const Transition) -> u32 {
    unsafe { t.as_ref() }.map_or(RESET, |t| t.mode)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_count(t: *const Transition) -> u32 {
    unsafe { t.as_ref() }.map_or(0, |t| t.rows.len() as u32)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_row(t: *const Transition, i: u32, out: *mut Row) -> bool {
    let Some(t) = (unsafe { t.as_ref() }) else {
        return false;
    };
    let Some(row) = t.row(i as usize) else {
        return false;
    };
    if out.is_null() {
        return false;
    }
    unsafe { out.write(row) };
    true
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_next(t: *const Transition, out: *mut Op) -> bool {
    let Some(t) = (unsafe { t.as_ref() }) else {
        return false;
    };
    let Some(&op) = t.ops.get(t.next) else {
        return false;
    };
    if out.is_null() {
        return false;
    }
    unsafe { out.write(op) };
    true
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_step(t: *mut Transition) -> bool {
    unsafe { t.as_mut() }.is_some_and(Transition::step)
}

#[cfg(test)]
mod tests {
    use super::*;
    fn make(rows: &[(&[u8], u64, i64, u32, u32, &[u8])]) -> Vec<u8> {
        let mut raw = (rows.len() as u32).to_le_bytes().to_vec();
        let mut arena = Vec::new();
        for &(name, size, time, flags, id, icon) in rows {
            raw.extend(size.to_le_bytes());
            raw.extend(time.to_le_bytes());
            raw.extend((arena.len() as u32).to_le_bytes());
            raw.extend((name.len() as u32).to_le_bytes());
            raw.extend((flags | ((icon.len() as u32) << 8)).to_le_bytes());
            raw.extend(id.to_le_bytes());
            arena.extend_from_slice(name);
            arena.extend_from_slice(icon);
        }
        raw.extend(arena);
        raw
    }
    fn snapshot(names: &[&[u8]]) -> Arc<Snapshot> {
        let rows = names
            .iter()
            .map(|n| (*n, 0, 0, 0, 0, &b""[..]))
            .collect::<Vec<_>>();
        Arc::new(Snapshot::sorted(
            Arc::new(Set::parse(&make(&rows)).unwrap()),
            true,
            0,
            false,
        ))
    }
    fn names(s: &Snapshot) -> Vec<&[u8]> {
        s.rows.iter().map(|&i| s.set.identity(i).0).collect()
    }
    #[test]
    fn parser_bounds_and_nonutf8() {
        let raw = make(&[(b"\xffx", 1, 2, 0, 0, b"icon")]);
        assert_eq!(
            Set::parse(&raw)
                .unwrap()
                .name(Set::parse(&raw).unwrap().items[0]),
            b"\xffx"
        );
        for i in 0..raw.len() {
            assert!(Set::parse(&raw[..i]).is_none(), "{i}")
        }
        let mut bad = raw.clone();
        bad[20..24].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(Set::parse(&bad).is_none());
        let mut bad = raw.clone();
        bad[24..28].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(Set::parse(&bad).is_none());
        assert!(Set::parse(&make(&[(b"a\0b", 0, 0, 0, 0, b"")])).is_none());
    }
    #[test]
    fn sorting_hidden_dir_and_stable_ties() {
        let set = Arc::new(
            Set::parse(&make(&[
                (b"b", 1, 0, 0, 0, b""),
                (b"A", 1, 0, 0, 0, b""),
                (b"a", 1, 0, 0, 0, b""),
                (b".hidden", 0, 0, 0, 0, b""),
                (b"z", 100, 0, 1, 0, b""),
            ]))
            .unwrap(),
        );
        let f = Snapshot::sorted(set.clone(), false, 0, false);
        assert_eq!(names(&f), vec![b"z", b"A", b"a", b"b"]);
        let f = Snapshot::sorted(set.clone(), false, 1, true);
        assert_eq!(names(&f), vec![b"z", b"b", b"a", b"A"]);
        assert_eq!(Snapshot::sorted(set, true, 0, false).rows.len(), 5);
    }
    #[test]
    fn shared_arena_visibility_preserves_exact_indices_and_order() {
        let all = snapshot(&[b".x", b"a", b"b", b".y"]);
        let visible = Arc::new(Snapshot::sorted(all.set.clone(), false, 0, false));
        let reversed = Arc::new(Snapshot::sorted(all.set.clone(), false, 0, true));
        assert_eq!(Transition::new(all.clone(), reversed.clone()).mode, RESET);
        assert_eq!(Transition::new(visible.clone(), reversed).mode, RESET);
        assert_eq!(Transition::new(all.clone(), all.clone()).mode, SAME);
        for (old, new) in [(&all, &visible), (&visible, &all)] {
            let mut t = Transition::new(old.clone(), new.clone());
            assert_eq!(t.mode, INCREMENTAL);
            while t.step() {}
            assert!(t.rows.iter().map(|i| i & !NEW).eq(new.rows.iter().copied()));
        }
    }
    #[test]
    fn incremental_remove_insert_matches_every_intermediate() {
        let old = snapshot(&[b"a", b"c", b"d", b"f", b"h"]);
        let new = snapshot(&[b"b", b"c", b"e", b"f", b"g", b"i"]);
        let mut t = Transition::new(old.clone(), new.clone());
        assert_eq!(t.mode, INCREMENTAL);
        let expected = vec![
            Op {
                kind: REMOVE,
                first: 4,
                last: 4,
            },
            Op {
                kind: REMOVE,
                first: 2,
                last: 2,
            },
            Op {
                kind: REMOVE,
                first: 0,
                last: 0,
            },
            Op {
                kind: INSERT,
                first: 0,
                last: 0,
            },
            Op {
                kind: INSERT,
                first: 2,
                last: 2,
            },
            Op {
                kind: INSERT,
                first: 4,
                last: 5,
            },
        ];
        assert_eq!(t.ops, expected);
        let mut oracle = names(&old);
        for op in expected {
            let a = op.first as usize;
            let b = op.last as usize + 1;
            if op.kind == REMOVE {
                oracle.drain(a..b);
            } else {
                oracle.splice(a..a, names(&new)[a..b].iter().copied());
            }
            assert!(t.step());
            let actual = t
                .rows
                .iter()
                .map(|&i| {
                    if i & NEW != 0 {
                        new.set.identity(i & !NEW).0
                    } else {
                        old.set.identity(i).0
                    }
                })
                .collect::<Vec<_>>();
            assert_eq!(actual, oracle)
        }
        assert_eq!(oracle, names(&new));
        assert!(!t.step());
    }
    #[test]
    fn metadata_runs_and_reordered_reset() {
        let old = snapshot(&[b"a", b"b", b"c", b"d"]);
        let rows = [
            (&b"a"[..], 1, 1, 0, 0, &b""[..]),
            (b"b", 0, 0, 0, 0, b"icon"),
            (b"c", 0, 0, 0, 0, b""),
            (b"d", 4, 0, 0, 0, b""),
        ];
        let new = Arc::new(Snapshot::sorted(
            Arc::new(Set::parse(&make(&rows)).unwrap()),
            true,
            0,
            false,
        ));
        let t = Transition::new(old.clone(), new.clone());
        assert_eq!(t.mode, SAME);
        assert_eq!(
            t.ops,
            [
                Op {
                    kind: CHANGE,
                    first: 0,
                    last: 1
                },
                Op {
                    kind: CHANGE,
                    first: 3,
                    last: 3
                }
            ]
        );
        let reversed = Arc::new(Snapshot::sorted(new.set.clone(), true, 0, true));
        assert_eq!(Transition::new(old, reversed).mode, RESET);
    }
    #[test]
    fn mtu_object_identity_and_duplicate_key_reset() {
        let set = |ids: &[u32]| {
            Arc::new(Snapshot::sorted(
                Arc::new(
                    Set::parse(&make(
                        &ids.iter()
                            .map(|&id| (&b"same"[..], 0, 0, 0, id, &b""[..]))
                            .collect::<Vec<_>>(),
                    ))
                    .unwrap(),
                ),
                true,
                0,
                false,
            ))
        };
        let t = Transition::new(set(&[1, 2]), set(&[2, 3]));
        assert_eq!(t.mode, INCREMENTAL);
        assert_eq!(
            t.ops,
            [
                Op {
                    kind: REMOVE,
                    first: 0,
                    last: 0
                },
                Op {
                    kind: INSERT,
                    first: 1,
                    last: 1
                }
            ]
        );
        assert_eq!(Transition::new(set(&[1, 1]), set(&[1, 2])).mode, RESET);
    }
    #[test]
    fn adversarial_metadata_runs_coalesce_without_reset() {
        let names = (0..(MAX_CHANGES * 2 + 4))
            .map(|i| format!("x{i:06}"))
            .collect::<Vec<_>>();
        let make_set = |changed: bool| {
            let rows = names
                .iter()
                .enumerate()
                .map(|(i, name)| {
                    (
                        name.as_bytes(),
                        u64::from(changed && i % 2 == 0),
                        0,
                        0,
                        0,
                        &b""[..],
                    )
                })
                .collect::<Vec<_>>();
            Arc::new(Snapshot::sorted(
                Arc::new(Set::parse(&make(&rows)).unwrap()),
                true,
                0,
                false,
            ))
        };
        let t = Transition::new(make_set(false), make_set(true));
        assert_eq!(t.mode, SAME);
        assert_eq!(
            t.ops,
            [Op {
                kind: CHANGE,
                first: 0,
                last: names.len() as u32 - 1
            }]
        );
    }
    #[test]
    fn abi_invalid_pointers_and_borrowed_rows() {
        unsafe {
            assert!(myfm_snapshot_parse(std::ptr::null(), 1, true, 0, false).is_null());
            assert_eq!(myfm_snapshot_count(std::ptr::null(), false), 0);
            let raw = make(&[(b"leaf", 3, 4, 0, 9, b"icon")]);
            let s = myfm_snapshot_parse(raw.as_ptr(), raw.len(), true, 0, false);
            assert!(!s.is_null());
            let mut row = std::mem::MaybeUninit::uninit();
            assert!(!myfm_snapshot_row(s, 10, false, row.as_mut_ptr()));
            assert!(!myfm_snapshot_row(s, 0, false, std::ptr::null_mut()));
            assert!(myfm_snapshot_row(s, 0, false, row.as_mut_ptr()));
            let row = row.assume_init();
            assert_eq!(
                slice::from_raw_parts(row.name, row.name_len as usize),
                b"leaf"
            );
            assert_eq!(
                slice::from_raw_parts(row.icon, row.icon_len as usize),
                b"icon"
            );
            assert_eq!(row.id, 9);
            myfm_snapshot_drop(s);
        }
    }
}

/// Rare asynchronous MIME completion after a reorder. Compare borrowed raw
/// arena bytes, not a per-row QString conversion or permanently duplicated map.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_snapshot_find_name(
    s: *const Arc<Snapshot>,
    name: *const u8,
    len: usize,
) -> i32 {
    let Some(s) = (unsafe { s.as_ref() }) else {
        return -1;
    };
    if name.is_null() || len > isize::MAX as usize {
        return -1;
    }
    let name = unsafe { slice::from_raw_parts(name, len) };
    s.rows
        .iter()
        .position(|&i| s.set.identity(i).0 == name)
        .map_or(-1, |i| i as i32)
}
#[unsafe(no_mangle)]
pub unsafe extern "C" fn myfm_transition_find_name(
    t: *const Transition,
    name: *const u8,
    len: usize,
) -> i32 {
    let Some(t) = (unsafe { t.as_ref() }) else {
        return -1;
    };
    if name.is_null() || len > isize::MAX as usize {
        return -1;
    }
    let name = unsafe { slice::from_raw_parts(name, len) };
    t.rows
        .iter()
        .position(|&i| {
            if i & NEW != 0 {
                t.new.set.identity(i & !NEW).0 == name
            } else {
                t.old.set.identity(i).0 == name
            }
        })
        .map_or(-1, |i| i as i32)
}
