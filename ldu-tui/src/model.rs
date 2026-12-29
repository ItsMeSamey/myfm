//! Only the current directory's presentation state lives here. The shared
//! usage engine owns traversal, accounting, cancellation and cached children.
use myfm_usage::{Row, Status};
use std::{
    cmp::Reverse,
    collections::{BTreeSet, HashMap, HashSet},
    ffi::OsStr,
    ops::Bound::{Excluded, Unbounded},
    path::PathBuf,
    sync::Arc,
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cursor {
    Parent,
    Node(u64),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Sort {
    Size,
    Name,
    Items,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    pub id: u64,
    pub dev: u64,
    pub ino: u64,
    pub name: Arc<OsStr>,
    pub directory: bool,
    pub allocated: u64,
    pub apparent: u64,
    pub items: u32,
    pub errors: u32,
    pub done: bool,
    pub excluded: bool,
}
impl Entry {
    fn from_row(row: Row) -> Self {
        Self {
            id: row.node,
            dev: row.dev,
            ino: row.ino,
            name: Arc::from(row.name),
            directory: row.directory,
            allocated: row.allocated,
            apparent: row.apparent,
            items: row.items,
            errors: row.errors,
            done: row.done,
            excluded: row.excluded,
        }
    }
    pub fn size(&self, apparent: bool) -> u64 {
        if apparent {
            self.apparent
        } else {
            self.allocated
        }
    }
}
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Graph {
    Bar,
    Percent,
    Off,
}

#[derive(Clone, Debug, Eq, PartialEq)]
struct Key {
    file: bool,
    reversed: bool,
    rank: Reverse<u64>,
    name: Arc<OsStr>,
    id: u64,
}
impl Ord for Key {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        (self.file, self.reversed)
            .cmp(&(other.file, other.reversed))
            .then_with(|| {
                let order =
                    (self.rank, &self.name, self.id).cmp(&(other.rank, &other.name, other.id));
                if self.reversed {
                    order.reverse()
                } else {
                    order
                }
            })
    }
}
impl PartialOrd for Key {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

#[derive(Default)]
pub struct Marks {
    all: bool,
    toggled: HashSet<u64>,
}
impl Marks {
    pub fn contains(&self, id: u64) -> bool {
        self.all ^ self.toggled.contains(&id)
    }
    pub fn toggle(&mut self, id: u64) {
        if !self.toggled.insert(id) {
            self.toggled.remove(&id);
        }
    }
    pub fn set(&mut self, id: u64, value: bool) {
        if self.contains(id) != value {
            self.toggle(id);
        }
    }
    pub fn toggle_all(&mut self, entries: usize) {
        let clear = self.count(entries) == entries;
        self.all = !clear;
        self.toggled.clear();
    }
    pub fn select_all(&mut self) {
        self.all = true;
        self.toggled.clear();
    }
    pub fn clear(&mut self) {
        self.all = false;
        self.toggled.clear();
    }
    pub fn remove(&mut self, id: u64) {
        self.toggled.remove(&id);
    }
    pub fn count(&self, entries: usize) -> usize {
        if self.all {
            entries.saturating_sub(self.toggled.len())
        } else {
            self.toggled.len()
        }
    }
}

#[derive(Clone, Default)]
pub struct Bookmark {
    pub focus: Option<Arc<OsStr>>,
    pub top: Option<Arc<OsStr>>,
    pub parent: bool,
}

pub struct View {
    pub path: PathBuf,
    pub request: u64,
    pub epoch: Option<u64>,
    entries: HashMap<u64, Entry>,
    sorted: BTreeSet<Key>,
    bytes: u128,
    pub reversed: bool,
    pub dirs_first: bool,
    pub graph: Graph,
    pub counts: bool,
    anchor: Option<u64>,
    pub cursor: Cursor,
    top: Cursor,
    pub apparent: bool,
    pub sort: Sort,
    pub show_hidden: bool,
    pub query: String,
    query_chars: Vec<char>,
    smart_case: bool,
    pub status: Status,
    pub message: Option<String>,
    pub errors: u32,
    pub diagnostics: HashMap<u64,String>,
    pub visual: bool,
    pub marks: Marks,
    untouched: bool,
    desired: Option<Bookmark>,
}
impl View {
    pub fn new(path: PathBuf, request: u64, apparent: bool) -> Self {
        Self {
            path,
            request,
            epoch: None,
            entries: HashMap::new(),
            sorted: BTreeSet::new(),
            bytes: 0,
            reversed: false,
            dirs_first: false,
            graph: Graph::Bar,
            counts: false,
            anchor: None,
            cursor: Cursor::Parent,
            top: Cursor::Parent,
            apparent,
            sort: Sort::Size,
            show_hidden: true,
            query: String::new(),
            query_chars: Vec::new(),
            smart_case: false,
            status: Status::Scanning,
            message: None,
            errors: 0,
            diagnostics: HashMap::new(),
            visual: false,
            marks: Marks::default(),
            untouched: true,
            desired: None,
        }
    }
    pub fn navigate(&mut self, path: PathBuf, request: u64, desired: Option<Bookmark>) {
        self.path = path;
        self.request = request;
        self.epoch = None;
        self.status = Status::Scanning;
        self.message = None;
        self.errors = 0;
        self.query.clear();
        self.query_chars.clear();
        self.reset();
        self.untouched = desired.is_none();
        self.desired = desired;
    }
    fn reset(&mut self) {
        self.diagnostics.clear();
        self.entries.clear();
        self.sorted.clear();
        self.bytes = 0;
        self.anchor = None;
        self.cursor = Cursor::Parent;
        self.top = Cursor::Parent;
        self.visual = false;
        self.marks.clear();
    }
    pub fn begin(&mut self, epoch: u64, path: PathBuf) {
        self.epoch = Some(epoch);
        self.path = path;
        self.reset();
    }
    pub fn accepts(&self, request: u64, epoch: u64) -> bool {
        self.request == request && self.epoch == Some(epoch)
    }
    pub fn entry(&self, id: u64) -> Option<&Entry> {
        self.entries.get(&id)
    }
    pub fn total_entries(&self) -> usize {
        self.entries.len()
    }
    pub fn selected(&self) -> Option<&Entry> {
        match self.cursor {
            Cursor::Parent => None,
            Cursor::Node(id) => self.entry(id),
        }
    }
    pub fn bookmark(&self) -> Bookmark {
        let name = |cursor| match cursor {
            Cursor::Parent => None,
            Cursor::Node(id) => self.entries.get(&id).map(|e| e.name.clone()),
        };
        Bookmark {
            focus: name(self.cursor),
            top: name(self.top),
            parent: self.cursor == Cursor::Parent,
        }
    }
    fn rank(&self, e: &Entry) -> Key {
        let rank = match self.sort {
            Sort::Size => e.size(self.apparent),
            Sort::Name => 0,
            Sort::Items => u64::from(e.items),
        };
        Key {
            file: self.dirs_first && !e.directory,
            reversed: self.reversed,
            rank: Reverse(rank),
            name: e.name.clone(),
            id: e.id,
        }
    }
    fn allowed(&self, e: &Entry) -> bool {
        use std::os::unix::ffi::OsStrExt;
        if !self.show_hidden && e.name.as_bytes().first() == Some(&b'.') {
            return false;
        }
        self.query.is_empty()
            || fuzzy(
                &e.name.to_string_lossy(),
                &self.query_chars,
                self.smart_case,
            )
    }
    fn key(&self, cursor: Cursor) -> Option<Key> {
        match cursor {
            Cursor::Parent => None,
            Cursor::Node(id) => self
                .entries
                .get(&id)
                .filter(|e| self.allowed(e))
                .map(|e| self.rank(e)),
        }
    }
    pub fn rows(&mut self, rows: Vec<Row>) {
        for row in rows {
            let entry = Entry::from_row(row);
            if let Some(old) = self.entries.get(&entry.id) {
                if old == &entry {
                    continue;
                }
                if old.name == entry.name
                    && self.rank(old) == self.rank(&entry)
                    && old.size(self.apparent) == entry.size(self.apparent)
                {
                    self.entries.insert(entry.id, entry);
                    continue;
                }
                self.bytes -= old.size(self.apparent) as u128;
                if self.allowed(old) {
                    let key = self.rank(old);
                    self.sorted.remove(&key);
                }
            }
            self.bytes += entry.size(self.apparent) as u128;
            if self.allowed(&entry) {
                let key = self.rank(&entry);
                self.sorted.insert(key);
                if let Some(bookmark) = self.desired.as_ref() {
                    if !bookmark.parent && bookmark.focus.as_deref() == Some(entry.name.as_ref()) {
                        self.cursor = Cursor::Node(entry.id);
                    }
                    if bookmark.top.as_deref() == Some(entry.name.as_ref()) {
                        self.top = Cursor::Node(entry.id);
                    }
                }
            }
            self.entries.insert(entry.id, entry);
        }
        self.normalize();
    }
    pub fn remove(&mut self, id: u64) {
        self.diagnostics.remove(&id);
        let replacement = if self.cursor == Cursor::Node(id) {
            self.next(self.cursor, true)
                .or_else(|| self.next(self.cursor, false))
        } else {
            None
        };
        if let Some(old) = self.entries.remove(&id) {
            let key = self.rank(&old);
            self.sorted.remove(&key);
            self.bytes -= old.size(self.apparent) as u128;
        }
        self.marks.remove(id);
        if let Some(next) = replacement {
            self.cursor = next;
        }
        self.normalize();
    }
    pub fn set_status(&mut self, status: Status, message: Option<String>, errors: u32) {
        self.status = status;
        self.message = message;
        self.errors = errors;
        if matches!(
            self.status,
            Status::Complete | Status::Partial | Status::Error | Status::Stopped
        ) {
            if self.cursor == Cursor::Parent && self.desired.as_ref().is_some_and(|b| !b.parent) {
                self.cursor = self
                    .sorted
                    .first()
                    .map_or(Cursor::Parent, |k| Cursor::Node(k.id));
            }
            self.desired = None;
        }
    }
    fn normalize(&mut self) {
        if self.untouched
            || matches!(self.cursor, Cursor::Node(_)) && self.key(self.cursor).is_none()
        {
            self.cursor = self
                .sorted
                .first()
                .map_or(Cursor::Parent, |k| Cursor::Node(k.id));
        }
        if matches!(self.top, Cursor::Node(_)) && self.key(self.top).is_none() {
            self.top = Cursor::Parent;
        }
    }
    fn rebuild(&mut self) {
        self.sorted = self
            .entries
            .values()
            .filter(|e| self.allowed(e))
            .map(|e| self.rank(e))
            .collect();
        self.normalize();
    }
    pub fn count(&self) -> usize {
        self.sorted.len()
    }
    pub fn bytes(&self) -> u64 {
        self.bytes.min(u64::MAX as u128) as u64
    }
    pub fn sync_display(&mut self, source: &Self) {
        self.graph = source.graph;
        self.counts = source.counts;
        let display = |v: &Self| (v.apparent, v.sort, v.reversed, v.show_hidden, v.dirs_first);
        if display(self) != display(source) {
            (
                self.apparent,
                self.sort,
                self.reversed,
                self.show_hidden,
                self.dirs_first,
            ) = display(source);
            self.rebuild_sizes();
        }
    }
    fn rebuild_sizes(&mut self) {
        self.bytes = self
            .entries
            .values()
            .map(|e| e.size(self.apparent) as u128)
            .sum();
        self.rebuild();
    }
    pub fn set_query(&mut self, query: String) {
        self.smart_case = query.chars().any(char::is_uppercase);
        self.query_chars = query.chars().collect();
        self.query = query;
        self.anchor = None;
        self.marks.clear();
        self.untouched = false;
        self.desired = None;
        self.rebuild();
        if self.cursor == Cursor::Parent {
            self.cursor = self
                .sorted
                .first()
                .map_or(Cursor::Parent, |k| Cursor::Node(k.id));
        }
    }
    pub fn toggle_hidden(&mut self) {
        self.untouched = false;
        self.show_hidden = !self.show_hidden;
        self.rebuild();
    }
    pub fn toggle_size(&mut self) {
        self.apparent = !self.apparent;
        self.rebuild_sizes();
    }
    pub fn set_sort(&mut self, sort: Sort) {
        self.reversed = self.sort == sort && !self.reversed;
        self.sort = sort;
        self.rebuild();
    }
    pub fn toggle_dirs(&mut self) {
        self.dirs_first = !self.dirs_first;
        self.rebuild();
    }
    pub fn cycle_graph(&mut self) {
        self.graph = match self.graph {
            Graph::Bar => Graph::Percent,
            Graph::Percent => Graph::Off,
            Graph::Off => Graph::Bar,
        };
    }
    pub fn compare(&self, a: &Entry, b: &Entry) -> std::cmp::Ordering {
        self.rank(a).cmp(&self.rank(b))
    }
    fn next(&self, cursor: Cursor, forward: bool) -> Option<Cursor> {
        match (self.key(cursor), forward) {
            (None, true) => self.sorted.first().map(|k| Cursor::Node(k.id)),
            (None, false) => None,
            (Some(key), true) => self
                .sorted
                .range((Excluded(key), Unbounded))
                .next()
                .map(|k| Cursor::Node(k.id)),
            (Some(key), false) => Some(
                self.sorted
                    .range((Unbounded, Excluded(key)))
                    .next_back()
                    .map_or(Cursor::Parent, |k| Cursor::Node(k.id)),
            ),
        }
    }
    pub fn set_cursor(&mut self, cursor: Cursor) -> bool {
        if cursor != Cursor::Parent && self.key(cursor).is_none() {
            return false;
        }
        self.untouched = false;
        self.desired = None;
        self.cursor = cursor;
        true
    }
    pub fn move_by(&mut self, n: isize, extend: bool) {
        let forward = n > 0;
        self.untouched = false;
        self.desired = None;
        for _ in 0..n.unsigned_abs().min(1024) {
            let Some(next) = self.next(self.cursor, forward) else {
                break;
            };
            self.cursor = next;
            if extend && self.visual {
                if let Cursor::Node(id) = next {
                    self.marks.set(id, true);
                }
            }
        }
    }
    pub fn end(&mut self, end: bool) {
        let cursor = if end {
            self.sorted
                .last()
                .map_or(Cursor::Parent, |k| Cursor::Node(k.id))
        } else {
            Cursor::Parent
        };
        self.set_cursor(cursor);
    }
    pub fn visible(&self, height: usize) -> Vec<Cursor> {
        let mut rows = Vec::with_capacity(height.min(4096));
        if height == 0 {
            return rows;
        }
        match self.key(self.top) {
            None => {
                rows.push(Cursor::Parent);
                rows.extend(
                    self.sorted
                        .iter()
                        .take(height - 1)
                        .map(|k| Cursor::Node(k.id)),
                );
            }
            Some(key) => rows.extend(
                self.sorted
                    .range(key..)
                    .take(height)
                    .map(|k| Cursor::Node(k.id)),
            ),
        }
        rows
    }
    pub fn reveal(&mut self, height: usize) {
        if height == 0 {
            return;
        }
        let margin = 3.min((height - 1) / 2);
        let shown = self.visible(height);
        let position = shown.iter().position(|&c| c == self.cursor);
        if position.is_some_and(|i| i >= margin && i < height.saturating_sub(margin)) {
            return;
        }
        if self.cursor == Cursor::Parent {
            self.top = Cursor::Parent;
            return;
        }
        let above = position.is_some_and(|i| i < margin)
            || position.is_none() && self.key(self.cursor) < self.key(self.top);
        let offset = if above {
            margin
        } else {
            height.saturating_sub(1 + margin)
        };
        let mut top = self.cursor;
        for _ in 0..offset {
            if let Some(prev) = self.next(top, false) {
                top = prev;
            } else {
                break;
            }
        }
        self.top = top;
    }
    pub fn scroll(&mut self, n: isize, height: usize) {
        let forward = n > 0;
        for _ in 0..n.unsigned_abs().min(1024) {
            if forward
                && match self.key(self.top) {
                    None => self.sorted.len() + 1 <= height,
                    Some(key) => self.sorted.range(key..).nth(height).is_none(),
                }
            {
                break;
            }
            let Some(next) = self.next(self.top, forward) else {
                break;
            };
            self.top = next;
        }
    }
    pub fn mark_cursor(&mut self) {
        match self.cursor {
            Cursor::Node(id) => {
                self.anchor = Some(id);
                self.marks.toggle(id)
            }
            Cursor::Parent => {
                self.query.clear();
                self.query_chars.clear();
                self.show_hidden = true;
                self.rebuild();
                self.marks.toggle_all(self.entries.len());
            }
        }
    }
    pub fn toggle_visual(&mut self) {
        self.untouched = false;
        self.desired = None;
        self.anchor = None;
        self.visual = !self.visual;
        self.marks.clear();
        if self.visual {
            self.mark_cursor();
        }
    }
    pub fn selected_targets(&self) -> impl Iterator<Item = &Entry> {
        self.entries.values().filter(|entry| {
            if self.visual {
                self.marks.contains(entry.id)
            } else {
                self.cursor == Cursor::Node(entry.id)
            }
        })
    }
    pub fn mark_range(&mut self, id: u64) {
        if let (Some(a), Some(b)) = (
            self.anchor.and_then(|a| self.key(Cursor::Node(a))),
            self.key(Cursor::Node(id)),
        ) {
            let range = if a <= b { a..=b } else { b..=a };
            for k in self.sorted.range(range) {
                self.marks.set(k.id, true);
            }
        } else {
            self.anchor = Some(id);
            self.marks.set(id, true);
        }
    }
}

fn fuzzy(text: &str, query: &[char], sensitive: bool) -> bool {
    let mut chars = text.chars();
    query.iter().all(|q| {
        chars.any(|c| {
            if sensitive {
                c == *q
            } else {
                c.eq_ignore_ascii_case(q)
            }
        })
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::OsString;
    fn row(id: u64, name: &str, size: u64) -> Row {
        Row {
            node: id,
            dev: 1,
            ino: id,
            name: OsString::from(name),
            directory: false,
            allocated: size,
            apparent: size,
            items: 1,
            errors: 0,
            done: true,
            excluded: false,
        }
    }
    #[test]
    fn live_resort_preserves_target_after_input() {
        let mut view = View::new("/tmp".into(), 1, false);
        view.begin(4, "/tmp".into());
        view.rows(vec![row(1, "large", 9), row(2, "small", 1)]);
        assert_eq!(view.cursor, Cursor::Node(1));
        view.rows(vec![row(2, "small", 10)]);
        assert_eq!(view.cursor, Cursor::Node(2));
        view.move_by(1, false);
        assert_eq!(view.cursor, Cursor::Node(1));
        view.rows(vec![row(1, "large", 12)]);
        assert_eq!(view.cursor, Cursor::Node(1));
        view.remove(1);
        assert_eq!(view.cursor, Cursor::Node(2));
    }
    #[test]
    fn filtering_and_parent_selection_do_not_drop_hidden_children() {
        let mut v = View::new("/tmp".into(), 1, false);
        v.rows(vec![row(1, ".hidden", 1), row(2, "alpha", 2)]);
        v.set_query("al".into());
        assert_eq!(v.visible(8), vec![Cursor::Parent, Cursor::Node(2)]);
        v.set_cursor(Cursor::Parent);
        v.toggle_visual();
        assert_eq!(v.marks.count(v.total_entries()), 2);
        assert_eq!(v.selected_targets().count(), 2);
        v.toggle_visual();
        assert_eq!(v.marks.count(v.total_entries()), 0);
    }

    #[test]
    fn filters_and_live_replacements_preserve_total_bytes() {
        let mut v = View::new("/tmp".into(), 1, false);
        v.rows(vec![row(1, ".hidden", 7), row(2, "visible", 3)]);
        assert_eq!(v.count(), 2);
        v.toggle_hidden();
        assert_eq!((v.count(), v.bytes()), (1, 10));
        v.rows(vec![row(1, ".hidden", 9)]);
        v.set_query("missing".into());
        assert_eq!((v.count(), v.bytes()), (0, 12));
        v.remove(1);
        assert_eq!(v.bytes(), 3);
    }

    #[test]
    fn reverse_sort_keeps_directories_first_and_marks_follow_ids() {
        let mut v = View::new("/tmp".into(), 1, false);
        let mut folder = row(2, "folder", 2);
        folder.directory = true;
        v.rows(vec![row(1, "alpha", 1), folder, row(3, "zulu", 3)]);
        v.set_sort(Sort::Name);
        v.toggle_visual();
        v.mark_range(3);
        v.toggle_dirs();
        v.set_sort(Sort::Name);
        assert_eq!(
            v.visible(4),
            vec![
                Cursor::Parent,
                Cursor::Node(2),
                Cursor::Node(3),
                Cursor::Node(1)
            ]
        );
        assert_eq!(v.cursor, Cursor::Node(1));
        assert_eq!(v.selected_targets().count(), 3);
        v.set_query("alpha".into());
        assert!(v.visual);
        assert_eq!(v.selected_targets().count(), 0);
    }
}
