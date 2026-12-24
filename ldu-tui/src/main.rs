//! Standalone terminal UI over the same RAM scheduler used by MyFM.
//! Compatibility reference: SmallThingz/ldu d8684d871d74732c719886518918d1cce617fb0e (MIT).
#[cfg(target_os = "linux")]
mod fileops;
#[cfg(all(unix, not(target_os = "linux")))]
#[path = "fileops_portable.rs"]
mod fileops;
mod model;
mod render;
mod terminal;
use crossterm::event::{
    self, Event as Input, KeyCode, KeyEvent, KeyEventKind, KeyModifiers, MouseButton, MouseEvent,
    MouseEventKind,
};
use fileops::{Confirmed, DeleteControl, Event as FileEvent, FileOps, Job, Target};
use model::{Bookmark, Cursor, Sort, View};
use myfm_usage::{Event, Request, Session, Status};
use render::{Dialog, DialogChoice, Frame};
use std::{
    collections::{HashMap, VecDeque},
    io::{self, IsTerminal, Read, Write},
    os::fd::AsFd,
    path::{Path, PathBuf},
    sync::{
        Arc,
        mpsc::{TryRecvError, TrySendError},
    },
    time::{Duration, Instant},
};
const ROOT: u64 = 1;
const BROWSE: u64 = 2;
const PREVIEW: u64 = 3;
const FRAME: Duration = Duration::from_millis(100);
const HELP: &str = "ldu [PATH] [--apparent-size[=false]] [--cross-mounts] [--no-mouse] [-o FILE|-]\n  Arrow keys / hjkl: move or open / back    /: fuzzy filter\n  v: visual selection   d: confirmed delete   D: queue\n  r: refresh selected folder   R: refresh view   p: pause/resume\n  a: apparent/allocated   n/s/c: name/size/items   e: hidden\n  ?: help   q: quit   Ctrl-Z: suspend safely\n  --output/-o writes ncdu JSON; -0 is accepted for batch output.";
#[derive(Default)]
struct Options {
    path: PathBuf,
    apparent: bool,
    cross: bool,
    mouse: bool,
    debounce: u64,
    delay: u64,
    threads: Option<usize>,
    output: Option<PathBuf>,
}
fn invalid(s: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, s.into())
}
fn boolean(s: &str) -> io::Result<bool> {
    match s {
        "true" => Ok(true),
        "false" => Ok(false),
        _ => Err(invalid("Expected true or false")),
    }
}
fn config() -> io::Result<Options> {
    let mut o = Options {
        path: ".".into(),
        mouse: true,
        debounce: 250,
        delay: 1250,
        ..Default::default()
    };
    let Some(base) = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
    else {
        return Ok(o);
    };
    let p = base.join("ldu/config");
    let mut f = match std::fs::File::open(&p) {
        Ok(f) => f,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(o),
        Err(e) => return Err(e),
    };
    let mut text = String::new();
    Read::by_ref(&mut f).take(65537).read_to_string(&mut text)?;
    if text.len() > 65536 {
        return Err(invalid("LDU config exceeds 64 KiB"));
    }
    for (line, s) in text.lines().enumerate() {
        let s = s.split('#').next().unwrap_or("").trim();
        if s.is_empty() {
            continue;
        }
        let (k, v) = s
            .split_once('=')
            .ok_or_else(|| invalid(format!("{}:{} expected key=value", p.display(), line + 1)))?;
        let (k, v) = (k.trim(), v.trim());
        match k {
            "mouse" => o.mouse = boolean(v)?,
            "apparent_size" => o.apparent = boolean(v)?,
            "mouse_debounce_ms" => {
                o.debounce = v
                    .parse()
                    .map_err(|_| invalid("Invalid mouse_debounce_ms"))?
            }
            "mouse_debounce_delay_ms" => {
                o.delay = v
                    .parse()
                    .map_err(|_| invalid("Invalid mouse_debounce_delay_ms"))?
            }
            // Old scanner tuning is not copied into the shared scheduler, and the
            // safe confirmation warning cannot be disabled by a cosmetic setting.
            "threads" => o.threads = Some(v.parse().map_err(|_| invalid("Invalid threads"))?),
            "backend" | "batch_size" | "buffer_size" | "color" | "mouse_debounce_warning" => {}
            _ => {
                return Err(invalid(format!(
                    "{}:{} unknown option {k}",
                    p.display(),
                    line + 1
                )));
            }
        }
    }
    if o.debounce > 60_000 || o.delay > 60_000 {
        return Err(invalid("Mouse confirmation delay exceeds 60 seconds"));
    }
    Ok(o)
}
fn args() -> io::Result<Option<Options>> {
    let raw: Vec<_> = std::env::args_os().skip(1).collect();
    if raw
        .iter()
        .take_while(|a| *a != "--")
        .any(|a| a == "--help" || a == "-h")
    {
        println!("{HELP}");
        return Ok(None);
    }
    if raw
        .iter()
        .take_while(|a| *a != "--")
        .any(|a| a == "--version" || a == "-V" || a == "-v")
    {
        println!("ldu {}", env!("CARGO_PKG_VERSION"));
        return Ok(None);
    }
    let mut o = config()?;
    let mut positional = false;
    let mut literal = false;
    let mut quiet = false;
    let mut iter = raw.into_iter();
    while let Some(a) = iter.next() {
        if !literal {
            match a.to_str() {
                Some("--") => {
                    literal = true;
                    continue;
                }
                Some("--apparent-size") => {
                    o.apparent = true;
                    continue;
                }
                Some("--apparent-size=false") => {
                    o.apparent = false;
                    continue;
                }
                Some("--apparent-size=true") => {
                    o.apparent = true;
                    continue;
                }
                Some("--cross-mounts") => {
                    o.cross = true;
                    continue;
                }
                Some("--no-mouse" | "--mouse=false") => {
                    o.mouse = false;
                    continue;
                }
                Some("--mouse" | "--mouse=true") => {
                    o.mouse = true;
                    continue;
                }
                Some("-0") => {
                    quiet = true;
                    continue;
                }
                Some("-t" | "-j" | "--threads") => {
                    o.threads = Some(
                        iter.next()
                            .and_then(|v| v.to_str().and_then(|v| v.parse().ok()))
                            .ok_or_else(|| invalid("Invalid thread count"))?,
                    );
                    continue;
                }
                Some("-o" | "--output") => {
                    o.output = Some(
                        iter.next()
                            .ok_or_else(|| invalid("Missing output path"))?
                            .into(),
                    );
                    continue;
                }
                Some(s) if s.starts_with("--output=") => {
                    o.output = Some(PathBuf::from(&s[9..]));
                    continue;
                }
                Some(s) if s.starts_with('-') => {
                    return Err(invalid(format!("Unsupported option {s}; use --help")));
                }
                _ => {}
            }
        }
        if positional {
            return Err(invalid("Only one scan root is supported"));
        }
        o.path = a.into();
        positional = true;
    }
    if quiet && o.output.is_none() {
        return Err(invalid("-0 requires -o"));
    }
    if o.threads.is_some_and(|n| !(1..=128).contains(&n)) {
        return Err(invalid("threads must be 1–128"));
    }
    o.path = std::path::absolute(o.path)?;
    Ok(Some(o))
}
fn scan_request(
    view: u64,
    request: u64,
    path: PathBuf,
    cross_mounts: bool,
    force: bool,
) -> Request {
    Request::Subscribe {
        view,
        request,
        path,
        cross_mounts,
        force,
    }
}
fn checked_scan_request(
    view: u64,
    request: u64,
    path: PathBuf,
    cross_mounts: bool,
    force: bool,
    identity: (u64, u64),
) -> Request {
    Request::SubscribeChecked {
        view,
        request,
        path,
        cross_mounts,
        force,
        dev: identity.0,
        ino: identity.1,
    }
}
fn send_initial(session: &Session, request: Request) -> io::Result<()> {
    session
        .try_send(request)
        .map_err(|_| io::Error::other("Usage engine did not accept initial request"))
}
fn session(threads: Option<usize>) -> io::Result<Session> {
    match threads {
        Some(n) => Session::with_threads(n),
        None => Session::new(),
    }
}
fn export_leaf(leaf: myfm_usage::LeafRoot, output: &Path) -> io::Result<bool> {
    if output.as_os_str() == "-" {
        leaf.write_ncdu(io::stdout().lock())?;
        return Ok(true);
    }
    let path = std::path::absolute(output)?;
    let parent = path
        .parent()
        .ok_or_else(|| invalid("Invalid output path"))?;
    let mut staged = tempfile::NamedTempFile::new_in(parent)?;
    leaf.write_ncdu(staged.as_file_mut())?;
    staged.as_file_mut().sync_all()?;
    let current = myfm_usage::inspect_leaf_root(&leaf.path)?
        .ok_or_else(|| io::Error::other("Leaf changed before export"))?;
    if (current.dev, current.ino) != (leaf.dev, leaf.ino) {
        return Err(io::Error::other("Leaf changed before export"));
    }
    staged.persist_noclobber(path).map_err(|e| e.error)?;
    Ok(true)
}
fn export(o: Options) -> io::Result<bool> {
    let (path, identity) = match myfm_usage::inspect_root(&o.path)? {
        myfm_usage::RootInspection::Leaf(leaf) => {
            return export_leaf(leaf, o.output.as_ref().unwrap());
        }
        myfm_usage::RootInspection::Directory { path, dev, ino } => (path, (dev, ino)),
    };
    let session = session(o.threads)?;
    send_initial(
        &session,
        checked_scan_request(ROOT, 1, path, o.cross, false, identity),
    )?;
    let signals = terminal::Signals::new()?;
    let mut signals = signals;
    let mut observed_root: Option<(PathBuf, (u64, u64))> = None;
    let mut requested = false;
    let mut received = false;
    let output = o.output.unwrap();
    // Stage new output only after the scan has settled, so an export inside
    // the tree does not count its own output. Never overwrite an existing file.
    let stdout = output.as_os_str() == "-";
    let mut temporary: Option<tempfile::NamedTempFile> = None;
    let mut out = io::stdout().lock();
    loop {
        session.drain_wake()?;
        let mut backlog = false;
        for i in 0..64 {
            match session.try_recv() {
                Ok(Event::Begin {
                    view: ROOT,
                    request: 1,
                    root_identity,
                    path,
                    ..
                }) => observed_root = root_identity.map(|identity| (path, identity)),
                Ok(Event::State {
                    view: ROOT,
                    request: 1,
                    status: Status::Complete | Status::Error,
                    message,
                    ..
                }) if !requested => {
                    if observed_root.is_none() {
                        return Err(io::Error::other(
                            message.unwrap_or_else(|| "Unable to open usage root".into()),
                        ));
                    }
                    if !stdout {
                        let path = std::path::absolute(&output)?;
                        let parent = path
                            .parent()
                            .ok_or_else(|| invalid("Invalid output path"))?;
                        if path.symlink_metadata().is_ok() {
                            return Err(io::Error::new(
                                io::ErrorKind::AlreadyExists,
                                "Output already exists; choose a new file",
                            ));
                        }
                        temporary = Some(tempfile::NamedTempFile::new_in(parent)?);
                    }
                    send_initial(
                        &session,
                        Request::Export {
                            view: ROOT,
                            request: 1,
                        },
                    )?;
                    requested = true;
                }
                Ok(Event::ExportChunk {
                    view: ROOT,
                    request: 1,
                    bytes,
                }) => {
                    received = true;
                    if let Some(file) = temporary.as_mut() {
                        file.write_all(&bytes)?;
                    } else {
                        out.write_all(&bytes)?;
                    }
                }
                Ok(Event::ExportDone {
                    view: ROOT,
                    request: 1,
                    complete,
                    message,
                }) => {
                    if !received {
                        return Err(io::Error::other(
                            message.unwrap_or_else(|| "Export produced no document".into()),
                        ));
                    }
                    if let Some(mut file) = temporary.take() {
                        file.flush()?;
                        file.as_file().sync_all()?;
                        let (root, (dev, ino)) = observed_root
                            .as_ref()
                            .ok_or_else(|| io::Error::other("Usage root identity unavailable"))?;
                        myfm_usage::verify_directory_identity(root, *dev, *ino)?;
                        file.persist_noclobber(&output).map_err(|e| e.error)?;
                    } else {
                        out.flush()?;
                    }
                    if let Some(message) = message {
                        eprintln!("ldu: {message}");
                    }
                    return Ok(complete);
                }
                Ok(_) => {}
                Err(TryRecvError::Disconnected) => {
                    return Err(io::Error::other("Usage engine exited before export"));
                }
                Err(TryRecvError::Empty) => break,
            }
            if i == 63 {
                backlog = true;
            }
        }
        if signals.take()?.quit {
            return Ok(false);
        }
        if !backlog {
            let _ = terminal::wait([session.wake_fd(), signals.fd()], None)?;
        }
    }
}

enum Modal {
    Help,
    Info(String),
    Queue,
    Quit,
    Confirm {
        request: u64,
        targets: Vec<(u64, u64, u64, PathBuf)>,
        ready: Option<Vec<Confirmed>>,
        guard: Option<Instant>,
        armed: bool,
        scroll: usize,
    },
}
struct Active {
    node: u64,
    path: PathBuf,
    control: Arc<DeleteControl>,
}
struct Press {
    cursor: Cursor,
    request: u64,
    button: MouseButton,
    modifiers: KeyModifiers,
    add: bool,
    dragged: bool,
    baseline: Vec<(Cursor, bool)>,
}
struct App {
    root: PathBuf,
    root_identity: Option<(u64, u64)>,
    view_expected: Option<(u64, u64)>,
    known_dirs: HashMap<PathBuf, (u64, u64)>,
    view: View,
    view_id: u64,
    root_request: u64,
    next: u64,
    preview: Option<View>,
    preview_request: Option<u64>,
    preview_target: Option<(u64, u64, u64, PathBuf)>,
    preview_text: Vec<String>,
    bookmarks: HashMap<PathBuf, Bookmark>,
    cross: bool,
    mouse: bool,
    paused: bool,
    quit: bool,
    closing: bool,
    pending: VecDeque<Request>,
    pending_file: Option<Job>,
    pending_preview: Option<Job>,
    modal: Option<Modal>,
    queue: VecDeque<Confirmed>,
    active: Option<Active>,
    queue_paused: bool,
    queue_index: usize,
    status: String,
    query_edit: bool,
    hover: Option<(u64, Instant)>,
    debounce: Duration,
    delay: Duration,
    frame: Frame,
    reviewable: bool,
    press: Option<Press>,
    dialog_press: Option<DialogChoice>,
    dirty: bool,
    immediate: bool,
}
impl App {
    fn new(o: &Options) -> Self {
        let view = View::new(o.path.clone(), 1, o.apparent);
        Self {
            root: o.path.clone(),
            root_identity: None,
            view_expected: None,
            known_dirs: HashMap::new(),
            view,
            view_id: ROOT,
            root_request: 1,
            next: 1,
            preview: None,
            preview_request: None,
            preview_target: None,
            preview_text: Vec::new(),
            bookmarks: HashMap::new(),
            cross: o.cross,
            mouse: o.mouse,
            paused: false,
            quit: false,
            closing: false,
            pending: VecDeque::new(),
            pending_file: None,
            pending_preview: None,
            modal: None,
            queue: VecDeque::new(),
            active: None,
            queue_paused: false,
            queue_index: 0,
            status: String::new(),
            query_edit: false,
            hover: None,
            debounce: Duration::from_millis(o.debounce),
            delay: Duration::from_millis(o.delay),
            frame: Frame::default(),
            reviewable: false,
            press: None,
            dialog_press: None,
            dirty: true,
            immediate: true,
        }
    }
    fn id(&mut self) -> u64 {
        self.next = self
            .next
            .checked_add(1)
            .expect("request generation exhausted");
        self.next
    }
    fn redraw(&mut self, immediate: bool) {
        self.dirty = true;
        self.immediate |= immediate;
    }
    fn message(&mut self, text: impl Into<String>) {
        self.status = text.into();
        self.redraw(true);
    }
    fn queue_scan(&mut self, r: Request) {
        if let Request::Subscribe { view, .. } | Request::SubscribeChecked { view, .. } = &r {
            self.pending.retain(|old|!matches!(old,Request::Subscribe{view:v,..}|Request::SubscribeChecked{view:v,..}|Request::Unsubscribe{view:v,..}|Request::Pause{view:v,..}|Request::Resume{view:v,..}|Request::Stop{view:v,..} if v==view));
        }
        if self.pending.len() < 128 {
            self.pending.push_back(r);
        } else {
            self.message("Too many pending scan actions; wait for the current request");
        }
    }
    fn drain_requests(&mut self, session: &Session, ops: Option<&FileOps>) -> io::Result<()> {
        while let Some(r) = self.pending.pop_front() {
            match session.try_send(r) {
                Ok(()) => {}
                Err(TrySendError::Full(r)) => {
                    self.pending.push_front(r);
                    break;
                }
                Err(TrySendError::Disconnected(_)) => {
                    return Err(io::Error::other("Usage engine disconnected"));
                }
            }
        }
        if let Some(ops) = ops {
            for slot in [&mut self.pending_file, &mut self.pending_preview] {
                if let Some(job) = slot.take() {
                    match ops.try_send(job) {
                        Ok(()) => {}
                        Err(TrySendError::Full(j)) => *slot = Some(j),
                        Err(TrySendError::Disconnected(_)) => {
                            return Err(io::Error::other("File worker disconnected"));
                        }
                    }
                }
            }
            if self.active.is_none() && !self.queue_paused {
                if let Some(confirmed) = self.queue.pop_front() {
                    let node = confirmed.node();
                    let path = confirmed.path().to_owned();
                    let control = Arc::new(DeleteControl::default());
                    match ops.try_send(Job::Delete {
                        confirmed,
                        control: control.clone(),
                    }) {
                        Ok(()) => {
                            self.active = Some(Active {
                                node,
                                path,
                                control,
                            });
                            self.redraw(true);
                        }
                        Err(TrySendError::Full(Job::Delete { confirmed, .. })) => {
                            self.queue.push_front(confirmed)
                        }
                        Err(TrySendError::Disconnected(_)) => {
                            return Err(io::Error::other("Delete worker disconnected"));
                        }
                        Err(TrySendError::Full(_)) => unreachable!(),
                    }
                }
            }
        }
        Ok(())
    }
    fn visible_height(size: (u16, u16)) -> usize {
        size.1.saturating_sub(2) as usize
    }
    fn remember_dir(&mut self, path: PathBuf, identity: (u64, u64)) {
        if self.known_dirs.len() >= 512 && !self.known_dirs.contains_key(&path) {
            self.known_dirs
                .retain(|p, _| self.view.path.starts_with(p) || p == &self.root);
        }
        self.known_dirs.insert(path, identity);
    }
    fn subscribe(&mut self, path: PathBuf, force: bool) {
        if !path.starts_with(&self.root) {
            return;
        }
        let expected = self.known_dirs.get(&path).copied();
        if expected.is_none() && path != self.root {
            self.message("Directory identity is unavailable; select it again from its parent");
            return;
        }
        if self.bookmarks.len() == 64 && !self.bookmarks.contains_key(&self.view.path) {
            self.bookmarks.clear();
        }
        self.bookmarks
            .insert(self.view.path.clone(), self.view.bookmark());
        let desired = self.bookmarks.get(&path).cloned();
        let request = self.id();
        let new_view = if path == self.root { ROOT } else { BROWSE };
        if self.view_id == BROWSE && new_view == ROOT {
            self.queue_scan(Request::Unsubscribe {
                view: BROWSE,
                request: self.view.request,
            });
        }
        if new_view == ROOT {
            self.root_request = request;
        }
        self.view_id = new_view;
        self.view_expected = expected;
        self.view.navigate(path.clone(), request, desired);
        if let Some(old) = self
            .preview_request
            .take()
            .filter(|_| self.preview.is_some())
        {
            self.queue_scan(Request::Unsubscribe {
                view: PREVIEW,
                request: old,
            });
        }
        self.preview = None;
        self.preview_text.clear();
        self.pending_preview = None;
        self.queue_scan(match expected {
            Some(identity) => {
                checked_scan_request(new_view, request, path, self.cross, force, identity)
            }
            None => scan_request(new_view, request, path, self.cross, force),
        });
        if self.paused {
            self.queue_scan(Request::Pause {
                view: new_view,
                request,
            });
        }
        self.query_edit = false;
        self.press = None;
        self.hover = None;
        self.status.clear();
        self.preview_target = None;
        self.redraw(true);
    }
    fn parent(&mut self) {
        if self.view.path != self.root {
            if let Some(path) = self.view.path.parent().map(Path::to_owned) {
                self.subscribe(path, false);
            }
        }
    }
    fn enter(&mut self) {
        if self.view.visual {
            self.view.mark_cursor();
            self.redraw(true);
            return;
        }
        if self.view.cursor == Cursor::Parent {
            self.parent();
            return;
        }
        if let Some(e) = self.view.selected() {
            if e.directory && !e.excluded {
                let path = self.view.path.join(e.name.as_ref());
                let identity = (e.dev, e.ino);
                if identity.1 == 0 {
                    self.message("Directory identity unavailable");
                    return;
                }
                self.remember_dir(path.clone(), identity);
                self.subscribe(path, false);
            }
        }
    }
    fn target(&self, e: &model::Entry) -> Option<Target> {
        if e.excluded || e.dev == 0 || e.ino == 0 {
            return None;
        }
        let path = self
            .view
            .path
            .join(e.name.as_ref())
            .strip_prefix(&self.root)
            .ok()?
            .to_owned();
        if path.as_os_str().is_empty() {
            return None;
        }
        Some(Target {
            node: e.id,
            path,
            dev: e.dev,
            ino: e.ino,
        })
    }
    fn sync_preview(&mut self, width: u16, ops: Option<&FileOps>) {
        if self.closing {
            return;
        }
        if width >= 96
            && self.view.selected().is_some_and(|e| {
                self.preview_target
                    .as_ref()
                    .is_some_and(|(id, dev, ino, path)| {
                        *id == e.id
                            && *dev == e.dev
                            && *ino == e.ino
                            && path.file_name() == Some(e.name.as_ref())
                    })
            })
        {
            if let Some(preview) = self.preview.as_mut() {
                if preview.apparent != self.view.apparent {
                    preview.toggle_size();
                    self.redraw(true);
                }
            }
            return;
        }
        let selected = if width >= 96 {
            self.view
                .selected()
                .and_then(|e| self.target(e))
                .map(|target| {
                    let dir = self.view.selected().is_some_and(|e| e.directory);
                    (target, dir)
                })
        } else {
            None
        };
        let signature = selected
            .as_ref()
            .map(|(t, _)| (t.node, t.dev, t.ino, t.path.clone()));
        if signature == self.preview_target
            && (signature.is_some() || self.preview_request.is_none())
        {
            if let Some(preview) = self.preview.as_mut() {
                if preview.apparent != self.view.apparent {
                    preview.toggle_size();
                    self.redraw(true);
                }
            }
            return;
        }
        self.preview_target = signature;
        self.pending_preview = None;
        self.preview_text.clear();
        if let Some(request) = self
            .preview_request
            .take()
            .filter(|_| self.preview.is_some())
        {
            self.queue_scan(Request::Unsubscribe {
                view: PREVIEW,
                request,
            });
        }
        self.preview = None;
        let Some((target, directory)) = selected else {
            self.redraw(true);
            return;
        };
        let request = self.id();
        self.preview_request = Some(request);
        if directory {
            let path = self.root.join(&target.path);
            self.preview = Some(View::new(path.clone(), request, self.view.apparent));
            self.queue_scan(checked_scan_request(
                PREVIEW,
                request,
                path,
                self.cross,
                false,
                (target.dev, target.ino),
            ));
            if self.paused {
                self.queue_scan(Request::Pause {
                    view: PREVIEW,
                    request,
                });
            }
        } else if ops.is_some() {
            self.pending_preview = Some(Job::Preview { request, target });
            self.preview_text.push("Loading preview…".into());
        } else {
            self.preview_text.push("File preview unavailable".into());
        }
        self.redraw(true);
    }
    fn scan_event(&mut self, event: Event) {
        match event {
            Event::Begin {
                view,
                request,
                epoch,
                path,
                root_identity,
            } => {
                if view == ROOT && request == self.root_request {
                    if self.root_identity.is_some()
                        && (root_identity != self.root_identity || path != self.root)
                    {
                        self.root_identity = None;
                        self.queue_scan(Request::Unsubscribe { view, request });
                        self.view.set_status(
                            Status::Error,
                            Some("Scan root identity changed".into()),
                            1,
                        );
                        self.redraw(true);
                        return;
                    }
                    self.root = path.clone();
                    self.root_identity = root_identity;
                }
                if view == self.view_id
                    && request == self.view.request
                    && (!path.starts_with(&self.root)
                        || (view != ROOT && path != self.view.path)
                        || self
                            .view_expected
                            .is_some_and(|identity| root_identity != Some(identity)))
                {
                    self.queue_scan(Request::Unsubscribe { view, request });
                    self.view.set_status(
                        Status::Error,
                        Some("Directory changed while navigating".into()),
                        1,
                    );
                    self.redraw(true);
                    return;
                }
                if view == PREVIEW && self.preview.as_ref().is_some_and(|v| v.request == request) {
                    let valid =
                        self.preview_target
                            .as_ref()
                            .is_some_and(|(_, dev, ino, relative)| {
                                root_identity == Some((*dev, *ino))
                                    && path == self.root.join(relative)
                            });
                    if !valid {
                        self.queue_scan(Request::Unsubscribe { view, request });
                        self.preview = None;
                        self.preview_text = vec!["Preview target changed".into()];
                        self.redraw(true);
                        return;
                    }
                }
                if view == self.view_id && request == self.view.request {
                    if let Some(identity) = root_identity {
                        self.remember_dir(path.clone(), identity);
                    }
                    self.view.begin(epoch, path);
                    self.redraw(true);
                } else if view == PREVIEW
                    && self.preview.as_ref().is_some_and(|v| v.request == request)
                {
                    self.preview.as_mut().unwrap().begin(epoch, path);
                    self.redraw(false);
                }
            }
            Event::Rows {
                view,
                request,
                epoch,
                rows,
            } => {
                if view == self.view_id && self.view.accepts(request, epoch) {
                    self.view.rows(rows);
                    self.redraw(false);
                } else if view == PREVIEW
                    && self
                        .preview
                        .as_ref()
                        .is_some_and(|v| v.accepts(request, epoch))
                {
                    self.preview.as_mut().unwrap().rows(rows);
                    self.redraw(false);
                }
            }
            Event::Remove {
                view,
                request,
                epoch,
                node,
            } => {
                if view == self.view_id && self.view.accepts(request, epoch) {
                    self.view.remove(node);
                    self.redraw(false);
                } else if view == PREVIEW
                    && self
                        .preview
                        .as_ref()
                        .is_some_and(|v| v.accepts(request, epoch))
                {
                    self.preview.as_mut().unwrap().remove(node);
                    self.redraw(false);
                }
            }
            Event::State {
                view,
                request,
                epoch,
                status,
                message,
                errors,
            } => {
                if view == self.view_id
                    && request == self.view.request
                    && (self.view.epoch.is_none() || self.view.accepts(request, epoch))
                {
                    self.view.set_status(status, message, errors);
                    self.redraw(true);
                } else if view == PREVIEW
                    && self.preview.as_ref().is_some_and(|v| v.request == request)
                {
                    self.preview
                        .as_mut()
                        .unwrap()
                        .set_status(status, message, errors);
                    self.redraw(false);
                }
            }
            _ => {}
        }
    }
    fn start_capture(&mut self, ops: Option<&FileOps>) {
        if ops.is_none() {
            self.message("Safe file operations unavailable; nothing was deleted");
            return;
        }
        if self.pending_file.is_some() {
            self.message("A confirmation is still being prepared");
            return;
        }
        if self.view.visual && matches!(self.view.status, Status::Scanning) {
            self.message("Wait for the scan to settle before a batch delete");
            return;
        }
        let targets: Result<Vec<_>, &str> = (|| {
            let mut targets = Vec::new();
            for e in self.view.selected_targets() {
                if targets.len() >= 4096 {
                    return Err("Batch exceeds the 4096-target safety limit");
                }
                let Some(target) = self.target(e) else {
                    return Err("Selection includes an excluded or unverified entry");
                };
                targets.push(target);
            }
            Ok(targets)
        })();
        let mut targets = match targets {
            Ok(t) => t,
            Err(e) => {
                self.message(e);
                return;
            }
        };
        if targets.is_empty() {
            return;
        }
        targets.sort_by(|a, b| {
            let a = self.view.entry(a.node).unwrap();
            let b = self.view.entry(b.node).unwrap();
            let order = match self.view.sort {
                Sort::Size => b.size(self.view.apparent).cmp(&a.size(self.view.apparent)),
                Sort::Items => b.items.cmp(&a.items),
                Sort::Name => std::cmp::Ordering::Equal,
            };
            order.then_with(|| a.name.cmp(&b.name))
        });
        let snapshot = targets
            .iter()
            .map(|t| (t.node, t.dev, t.ino, t.path.clone()))
            .collect();
        let request = self.id();
        let guard = if !self.view.visual
            && self.hover.is_some_and(|(id, at)| {
                self.view.cursor == Cursor::Node(id) && at.elapsed() < self.debounce
            }) {
            Some(Instant::now() + self.delay)
        } else {
            None
        };
        self.modal = Some(Modal::Confirm {
            request,
            targets: snapshot,
            ready: None,
            guard,
            armed: false,
            scroll: 0,
        });
        self.pending_file = Some(Job::Capture { request, targets });
        self.reviewable = false;
        self.press = None;
        self.dialog_press = None;
        self.redraw(true);
    }
    fn file_event(&mut self, event: FileEvent) {
        match event {
            FileEvent::Preview { request, result } => {
                if self.preview_request == Some(request) && self.preview.is_none() {
                    self.preview_text = match result {
                        Ok(p) => p.text.lines().map(str::to_owned).collect(),
                        Err(e) => vec![e],
                    };
                    self.redraw(false);
                }
            }
            FileEvent::Captured { request, result } => {
                if let Some(Modal::Confirm {
                    request: current,
                    ready,
                    armed,
                    ..
                }) = self.modal.as_mut()
                {
                    if *current == request {
                        match result {
                            Ok(c) => {
                                *ready = Some(c);
                                *armed = false;
                                self.reviewable = false;
                                self.dialog_press = None;
                            }
                            Err(e) => {
                                self.modal = None;
                                self.message(e);
                            }
                        }
                        self.redraw(true);
                    }
                }
            }
            FileEvent::Deleted { node, path, result } => {
                if self
                    .active
                    .as_ref()
                    .is_some_and(|a| a.node == node && a.path == path)
                {
                    self.active = None;
                }
                self.queue_scan(Request::Invalidate {
                    path: self.root.join(&path),
                    recursive: true,
                });
                if let Some(parent) = self.root.join(&path).parent().map(Path::to_owned) {
                    self.queue_scan(Request::Invalidate {
                        path: parent,
                        recursive: false,
                    });
                }
                if let Err(e) = result {
                    self.message(format!("{} ({} removed)", e.message, e.removed));
                } else {
                    self.message("Deletion finished");
                }
            }
            FileEvent::RootReady { .. } => {} // handled by root-identity admission in the event loop
        }
    }
    // Never arm against a previously drawn button after terminal geometry or
    // ownership changed. A fresh input-idle boundary and visible frame is
    // required before approving again.
    fn disarm_confirmation(&mut self) {
        if let Some(Modal::Confirm { armed, .. }) = self.modal.as_mut() {
            *armed = false;
            self.reviewable = false;
            self.dialog_press = None;
        }
    }
    fn needs_confirmation_fence(&self) -> bool {
        matches!(
            self.modal,
            Some(Modal::Confirm {
                ready: Some(_),
                guard: None,
                armed: false,
                ..
            })
        )
    }
    fn arm_confirmation(&mut self) {
        if self.needs_confirmation_fence() {
            if let Some(Modal::Confirm { armed, .. }) = self.modal.as_mut() {
                *armed = true;
            }
            self.dialog_press = None;
            self.redraw(true);
        }
    }
    fn confirm(&mut self) {
        let valid = match self.modal.as_ref() {
            Some(Modal::Confirm {
                ready: Some(_),
                targets,
                guard: None,
                armed: true,
                ..
            }) if self.reviewable => targets.iter().all(|(node, dev, ino, path)| {
                self.view
                    .entry(*node)
                    .and_then(|e| self.target(e))
                    .is_some_and(|t| t.dev == *dev && t.ino == *ino && t.path == *path)
            }),
            _ => false,
        };
        if !valid {
            if matches!(
                self.modal,
                Some(Modal::Confirm {
                    ready: Some(_),
                    guard: None,
                    ..
                })
            ) && self.reviewable
            {
                self.cancel_modal();
                self.message("Selection changed before approval; confirm again");
            }
            return;
        }
        if let Some(Modal::Confirm {
            ready: Some(confirmed),
            ..
        }) = self.modal.take()
        {
            self.queue.extend(confirmed);
            self.view.visual = false;
            self.view.marks.clear();
            self.reviewable = false;
            self.redraw(true);
        }
    }
    fn pause(&mut self) {
        self.paused = !self.paused;
        let mut views = vec![(ROOT, self.root_request)];
        if self.view_id != ROOT {
            views.push((self.view_id, self.view.request));
        }
        if self.preview.is_some() {
            if let Some(r) = self.preview_request {
                views.push((PREVIEW, r));
            }
        }
        for (view, request) in views {
            self.queue_scan(if self.paused {
                Request::Pause { view, request }
            } else {
                Request::Resume { view, request }
            });
        }
        self.redraw(true);
    }
    fn stop_scan(&mut self) {
        self.queue_scan(Request::Stop {
            view: ROOT,
            request: self.root_request,
        });
        if self.view_id != ROOT {
            self.queue_scan(Request::Stop {
                view: self.view_id,
                request: self.view.request,
            });
        }
        if self.preview.is_some() {
            if let Some(request) = self.preview_request {
                self.queue_scan(Request::Stop {
                    view: PREVIEW,
                    request,
                });
            }
        }
    }
    fn request_quit(&mut self) {
        if self.active.is_none() && self.queue.is_empty() {
            self.quit = true;
            return;
        }
        if self.closing {
            if let Some(a) = self.active.as_ref() {
                a.control.cancel();
            }
            self.queue.clear();
            self.quit = true;
            return;
        }
        self.closing = true;
        self.modal = None;
        self.stop_scan();
        self.message("Finishing confirmed deletions; Ctrl-C cancels remaining work");
    }
    fn cancel_modal(&mut self) {
        self.modal = None;
        self.pending_file = None;
        self.reviewable = false;
        self.press = None;
        self.dialog_press = None;
        self.redraw(true);
    }
    fn key(&mut self, key: KeyEvent, size: (u16, u16), ops: Option<&FileOps>) -> bool {
        if key.kind == KeyEventKind::Release {
            return false;
        }
        let c = key.code;
        let shift = key.modifiers.contains(KeyModifiers::SHIFT);
        let ctrl = key.modifiers.contains(KeyModifiers::CONTROL);
        self.dialog_press = None;
        if ctrl && c == KeyCode::Char('z') {
            return true;
        }
        if ctrl && c == KeyCode::Char('c') {
            self.request_quit();
            return false;
        }
        if self.closing && self.modal.is_none() && !matches!(c, KeyCode::Char('D' | 'q')) {
            return false;
        }
        if self.modal.is_some() {
            match self.modal.as_ref() {
                Some(Modal::Confirm { .. }) => match c {
                    KeyCode::Esc | KeyCode::Char('n') => self.cancel_modal(),
                    KeyCode::Enter | KeyCode::Char('y') if key.kind == KeyEventKind::Press => {
                        self.confirm()
                    }
                    KeyCode::Up | KeyCode::Down => {
                        if let Some(Modal::Confirm { scroll, .. }) = self.modal.as_mut() {
                            *scroll = if c == KeyCode::Up {
                                scroll.saturating_sub(1)
                            } else {
                                scroll.saturating_add(1)
                            };
                        }
                    }
                    _ => {}
                },
                Some(Modal::Queue) => match c {
                    KeyCode::Esc | KeyCode::Char('D' | 'q') => self.cancel_modal(),
                    KeyCode::Char(' ' | 'p') => self.queue_paused = !self.queue_paused,
                    KeyCode::Char('c') => {
                        if let Some(a) = self.active.as_ref() {
                            a.control.cancel();
                        }
                    }
                    KeyCode::Char('d' | 'x') | KeyCode::Delete => {
                        let offset = usize::from(self.active.is_some());
                        if self.queue_index < offset {
                            if let Some(a) = self.active.as_ref() {
                                a.control.cancel();
                            }
                        } else {
                            self.queue.remove(self.queue_index - offset);
                        }
                    }
                    KeyCode::Up | KeyCode::Down if shift => {
                        let offset = usize::from(self.active.is_some());
                        let index = self.queue_index.saturating_sub(offset);
                        if self.queue_index >= offset && index < self.queue.len() {
                            let next = if c == KeyCode::Up {
                                index.saturating_sub(1)
                            } else {
                                (index + 1).min(self.queue.len() - 1)
                            };
                            self.queue.swap(index, next);
                            self.queue_index = next + offset;
                        }
                    }
                    KeyCode::Up | KeyCode::Char('k') => {
                        self.queue_index = self.queue_index.saturating_sub(1)
                    }
                    KeyCode::Down | KeyCode::Char('j') => {
                        self.queue_index = self.queue_index.saturating_add(1).min(
                            (self.queue.len() + usize::from(self.active.is_some()))
                                .saturating_sub(1),
                        )
                    }
                    _ => {}
                },
                Some(Modal::Quit) => match c {
                    KeyCode::Esc | KeyCode::Char('n') => self.cancel_modal(),
                    KeyCode::Enter | KeyCode::Char('y') if self.reviewable => self.request_quit(),
                    _ => {}
                },
                _ => {
                    if matches!(
                        c,
                        KeyCode::Esc | KeyCode::Enter | KeyCode::Char('?' | 'q' | 'i')
                    ) {
                        self.cancel_modal()
                    }
                }
            }
            self.redraw(true);
            return false;
        }
        if self.query_edit {
            match c {
                KeyCode::Esc => {
                    self.query_edit = false;
                    self.view.set_query(String::new());
                }
                KeyCode::Enter => self.query_edit = false,
                KeyCode::Backspace => {
                    let mut q = self.view.query.clone();
                    q.pop();
                    self.view.set_query(q);
                }
                KeyCode::Char(c) if !ctrl && self.view.query.len() < 4096 => {
                    let mut q = self.view.query.clone();
                    q.push(c);
                    self.view.set_query(q);
                }
                _ => {}
            }
            self.redraw(true);
            return false;
        }
        if !matches!(c, KeyCode::Char('d' | 'D') | KeyCode::Delete) {
            self.hover = None;
        }
        self.press = None;
        let page = Self::visible_height(size).max(1) as isize;
        match c {
            KeyCode::Char('q') => self.request_quit(),
            KeyCode::Char('?') => self.modal = Some(Modal::Help),
            KeyCode::Char('i') => {
                if let Some(e) = self.view.selected() {
                    self.modal = Some(Modal::Info(format!(
                        "{}\nAllocated: {} bytes\nApparent: {} bytes\nItems: {}\nErrors: {}",
                        terminal::escape_name(&e.name),
                        e.allocated,
                        e.apparent,
                        e.items,
                        e.errors
                    )));
                }
            }
            KeyCode::Char('/') => {
                self.query_edit = true;
                self.view.set_query(String::new());
            }
            KeyCode::Esc => {
                if self.view.visual {
                    self.view.toggle_visual();
                } else {
                    self.view.set_query(String::new());
                }
            }
            KeyCode::Char('v' | 'V') => self.view.toggle_visual(),
            KeyCode::Up | KeyCode::Char('k') => self.view.move_by(
                if shift && !self.view.visual {
                    -page
                } else {
                    -1
                },
                shift,
            ),
            KeyCode::Down | KeyCode::Char('j') => self
                .view
                .move_by(if shift && !self.view.visual { page } else { 1 }, shift),
            KeyCode::PageUp => self.view.move_by(-page, shift),
            KeyCode::PageDown => self.view.move_by(page, shift),
            KeyCode::Home | KeyCode::Char('g') => self.view.end(false),
            KeyCode::End | KeyCode::Char('G') => self.view.end(true),
            KeyCode::Enter | KeyCode::Right | KeyCode::Char('l') => self.enter(),
            KeyCode::Left | KeyCode::Backspace | KeyCode::Char('h' | '<') => self.parent(),
            KeyCode::Char('a') => self.view.toggle_size(),
            KeyCode::Char('e') => self.view.toggle_hidden(),
            KeyCode::Char('n') => self.view.set_sort(Sort::Name),
            KeyCode::Char('s') => self.view.set_sort(Sort::Size),
            KeyCode::Char('c') => self.view.set_sort(Sort::Items),
            KeyCode::Char('p') => self.pause(),
            KeyCode::Char('R') => self.subscribe(self.view.path.clone(), true),
            KeyCode::Char('r') => {
                if let Some(e) = self.view.selected() {
                    if e.directory && !e.excluded {
                        self.queue_scan(Request::Invalidate {
                            path: self.view.path.join(e.name.as_ref()),
                            recursive: true,
                        });
                    }
                }
            }
            KeyCode::Char('d') | KeyCode::Delete => self.start_capture(ops),
            KeyCode::Char('D') => {
                if self.view.visual && !self.closing {
                    self.start_capture(ops);
                } else {
                    self.modal = Some(Modal::Queue);
                    self.queue_index = 0;
                }
            }
            _ => {}
        }
        self.view.reveal(Self::visible_height(size));
        self.redraw(true);
        false
    }
    fn mouse(&mut self, m: MouseEvent, size: (u16, u16), ops: Option<&FileOps>) {
        if !self.mouse || self.closing && self.modal.is_none() {
            return;
        }
        let height = Self::visible_height(size);
        if self.modal.is_some() {
            match m.kind {
                MouseEventKind::Down(MouseButton::Left) => {
                    self.dialog_press = self
                        .frame
                        .dialog_at(m.column, m.row)
                        .filter(|choice| *choice != DialogChoice::Accept || self.reviewable);
                }
                MouseEventKind::Up(MouseButton::Left) => {
                    let pressed = self.dialog_press.take();
                    let hit = self.frame.dialog_at(m.column, m.row);
                    if pressed == hit {
                        match hit {
                            Some(DialogChoice::Accept) if self.reviewable => {
                                if matches!(self.modal, Some(Modal::Quit)) {
                                    self.request_quit();
                                } else {
                                    self.confirm();
                                }
                            }
                            Some(DialogChoice::Cancel) => self.cancel_modal(),
                            _ => {}
                        }
                    }
                }
                MouseEventKind::ScrollUp | MouseEventKind::ScrollDown => {
                    if let Some(Modal::Confirm { scroll, .. }) = self.modal.as_mut() {
                        *scroll = if m.kind == MouseEventKind::ScrollUp {
                            scroll.saturating_sub(1)
                        } else {
                            scroll.saturating_add(1)
                        };
                    }
                }
                _ => {}
            }
            self.redraw(true);
            return;
        }
        match m.kind {
            MouseEventKind::Moved => {
                if let Some(c) = self.frame.row_at(m.column, m.row) {
                    if self.view.cursor != c && self.view.set_cursor(c) {
                        if let Cursor::Node(id) = c {
                            self.hover = Some((id, Instant::now()));
                        }
                    }
                }
            }
            MouseEventKind::ScrollUp | MouseEventKind::ScrollDown => {
                self.view.scroll(
                    if m.kind == MouseEventKind::ScrollUp {
                        -3
                    } else {
                        3
                    },
                    height,
                );
                if let Some(c) = self
                    .view
                    .visible(height)
                    .get(m.row.saturating_sub(1) as usize)
                    .copied()
                {
                    self.view.set_cursor(c);
                    if let Cursor::Node(id) = c {
                        self.hover = Some((id, Instant::now()));
                    }
                }
            }
            MouseEventKind::Down(button @ (MouseButton::Left | MouseButton::Right)) => {
                if let Some(c) = self.frame.row_at(m.column, m.row) {
                    let selected = matches!(c,Cursor::Node(id) if self.view.visual&&self.view.marks.contains(id));
                    let add = !m.modifiers.contains(KeyModifiers::CONTROL) && !selected;
                    let baseline=self.frame.rows.iter().map(|&c|(c,matches!(c,Cursor::Node(id) if self.view.visual&&self.view.marks.contains(id)))).collect();
                    self.press = Some(Press {
                        cursor: c,
                        request: self.view.request,
                        button,
                        modifiers: m.modifiers,
                        add,
                        dragged: false,
                        baseline,
                    });
                } else if m.row == 0 && button == MouseButton::Right {
                    self.modal = Some(Modal::Quit);
                    self.reviewable = false;
                }
            }
            MouseEventKind::Up(button @ (MouseButton::Left | MouseButton::Right)) => {
                if let Some(press) = self.press.take() {
                    let c = press.cursor;
                    if !press.dragged
                        && button == press.button
                        && press.request == self.view.request
                        && self.frame.row_at(m.column, m.row) == Some(c)
                        && self.view.set_cursor(c)
                    {
                        if button == MouseButton::Right {
                            if !self.view.visual {
                                self.view.visual = true;
                            }
                            match c {
                                Cursor::Node(id) => self.view.marks.set(id, true),
                                Cursor::Parent => {
                                    self.view.set_query(String::new());
                                    self.view.visual = true;
                                    if !self.view.show_hidden {
                                        self.view.toggle_hidden();
                                    }
                                    self.view.marks.select_all();
                                }
                            }
                        } else if self.view.visual {
                            if let Cursor::Node(id) = c {
                                if press.modifiers.contains(KeyModifiers::CONTROL) {
                                    self.view.marks.set(id, false);
                                } else if press.modifiers.contains(KeyModifiers::SHIFT) {
                                    self.view.marks.set(id, true);
                                } else {
                                    self.view.mark_cursor();
                                }
                            } else {
                                self.view.mark_cursor();
                            }
                        } else {
                            self.enter();
                        }
                    }
                } else if button == MouseButton::Left {
                    if let Some(path) = self.frame.breadcrumb_at(m.column, m.row) {
                        self.subscribe(path, false);
                    } else if m.row == size.1.saturating_sub(1) && m.column < 10 {
                        self.modal = Some(Modal::Help);
                    }
                }
            }
            MouseEventKind::Drag(button @ (MouseButton::Left | MouseButton::Right)) => {
                if let Some(press) = self.press.as_mut() {
                    if press.button == button && press.request == self.view.request {
                        if let Some(target) = self.frame.row_at(m.column, m.row) {
                            if let (Some(a), Some(b)) = (
                                press.baseline.iter().position(|(r, _)| *r == press.cursor),
                                press.baseline.iter().position(|(r, _)| *r == target),
                            ) {
                                if !press.dragged && a == b {
                                    return;
                                }
                                press.dragged = true;
                                self.view.visual = true;
                                for (i, (c, selected)) in press.baseline.iter().enumerate() {
                                    if let Cursor::Node(id) = c {
                                        if self.view.entry(*id).is_some() {
                                            self.view.marks.set(
                                                *id,
                                                if (a.min(b)..=a.max(b)).contains(&i) {
                                                    press.add
                                                } else {
                                                    *selected
                                                },
                                            );
                                        }
                                    }
                                }
                                self.view.set_cursor(target);
                            }
                        }
                    }
                }
            }
            _ => {}
        }
        self.redraw(true);
        let _ = ops;
    }
    fn paint(&mut self, terminal: &mut terminal::Terminal, phase: usize) -> io::Result<()> {
        if self.press.is_none() && self.hover.is_none() {
            self.view.reveal(Self::visible_height(terminal.size()));
        }
        let count = self.view.marks.count(self.view.total_entries());
        let state = if self.paused {
            "paused"
        } else {
            match self.view.status {
                Status::Scanning => "scanning…",
                Status::Complete => "",
                Status::Error => "incomplete",
                Status::Paused => "paused",
                Status::Stopped => "stopped",
            }
        };
        let queue = if !self.queue.is_empty() {
            format!("  {} queued [D]", self.queue.len())
        } else if self.active.is_some() {
            "  deleting… [D]".into()
        } else {
            String::new()
        };
        let footer = if self.query_edit {
            format!("/{}", self.view.query)
        } else if self.view.visual {
            format!(
                "? help  {count} selected [d] delete  {state}{queue} {}",
                self.status
            )
        } else {
            format!(
                "? help  {state}{queue} {} {}",
                self.status,
                self.view.message.as_deref().unwrap_or("")
            )
        };
        let mut rows = Vec::new();
        let dialog = match self.modal.as_ref() {
            Some(Modal::Help) => {
                rows = HELP.lines().map(str::to_owned).collect();
                Some(Dialog {
                    title: "Help",
                    rows: &rows,
                    footer: "[Esc] Close",
                    confirm: false,
                    selected: None,
                })
            }
            Some(Modal::Info(info)) => {
                rows = info.lines().map(str::to_owned).collect();
                Some(Dialog {
                    title: "Information",
                    rows: &rows,
                    footer: "[Esc] Close",
                    confirm: false,
                    selected: None,
                })
            }
            Some(Modal::Queue) => {
                if let Some(a) = &self.active {
                    rows.push(format!(
                        "Active: {} ({} removed)",
                        terminal::escape_name(a.path.as_os_str()),
                        a.control.removed()
                    ));
                }
                rows.extend(
                    self.queue
                        .iter()
                        .map(|q| terminal::escape_name(q.path().as_os_str())),
                );
                if rows.is_empty() {
                    rows.push("Queue is empty".into());
                }
                Some(Dialog {
                    title: if self.queue_paused {
                        "Queue (paused)"
                    } else {
                        "Deletion queue"
                    },
                    rows: &rows,
                    footer: "Space pause • d remove/cancel • Shift ↑↓ reorder • Esc",
                    confirm: false,
                    selected: Some(self.queue_index),
                })
            }
            Some(Modal::Quit) => {
                rows.push("Quit LDU?".into());
                Some(Dialog {
                    title: "Quit",
                    rows: &rows,
                    footer: "",
                    confirm: true,
                    selected: None,
                })
            }
            Some(Modal::Confirm {
                targets,
                ready,
                guard,
                armed,
                scroll,
                ..
            }) => {
                let max_rows = terminal.size().1.saturating_sub(5) as usize;
                rows.push(format!(
                    "Permanently delete {} selected item(s)?",
                    targets.len()
                ));
                rows.extend(
                    targets
                        .iter()
                        .skip(
                            (*scroll).min(targets.len().saturating_sub(max_rows.saturating_sub(1))),
                        )
                        .take(max_rows.saturating_sub(1))
                        .map(|(_, _, _, p)| terminal::escape_name(p.as_os_str())),
                );
                if guard.is_some() {
                    rows.push("Mouse changed selection recently. Wait before confirming.".into());
                } else if ready.is_none() {
                    rows.push("Checking identities…".into());
                }
                Some(Dialog {
                    title: "Confirm deletion",
                    rows: &rows,
                    footer: "[Esc] Cancel",
                    confirm: ready.is_some() && guard.is_none() && *armed,
                    selected: None,
                })
            }
            None => None,
        };
        self.frame = render::build(
            &self.root,
            &self.view,
            self.preview.as_ref(),
            &self.preview_text,
            terminal.size(),
            phase,
            footer,
            dialog,
        );
        self.reviewable = self.frame.reviewable;
        terminal.paint(std::mem::take(&mut self.frame.lines))?;
        self.dirty = false;
        self.immediate = false;
        Ok(())
    }
}

fn interactive(o: Options) -> io::Result<()> {
    if !io::stdin().is_terminal() || !io::stdout().is_terminal() {
        return Err(io::Error::other(
            "Interactive browsing requires stdin and stdout terminals; use -o - for batch output",
        ));
    }
    let mut signals = terminal::Signals::new()?;
    let mut terminal = terminal::Terminal::enter(o.mouse)?;
    let mut app = App::new(&o);
    app.paint(&mut terminal, 0)?; // First frame before any scan or file opening.
    let (path, identity) = match myfm_usage::inspect_root(&o.path)? {
        myfm_usage::RootInspection::Directory { path, dev, ino } => (path, (dev, ino)),
        myfm_usage::RootInspection::Leaf(leaf) => {
            app.view.begin(1, leaf.path.clone());
            app.view.rows(vec![myfm_usage::Row {
                node: 1,
                dev: leaf.dev,
                ino: leaf.ino,
                name: leaf.name.clone(),
                directory: false,
                allocated: leaf.allocated,
                apparent: leaf.apparent,
                items: 1,
                errors: 0,
                done: true,
                excluded: false,
            }]);
            app.view.set_status(Status::Complete, None, 0);
            app.message("Single-file root (read only); q to quit");
            app.paint(&mut terminal, 0)?;
            let stdin = io::stdin();
            loop {
                let ready = terminal::wait([stdin.as_fd(), signals.fd()], None)?;
                if !ready[1].is_empty() {
                    let s = signals.take()?;
                    if s.quit {
                        break;
                    }
                    if s.suspend {
                        terminal::suspend(&mut terminal)?;
                    }
                    if s.resize {
                        terminal.resize()?;
                    }
                }
                if ready[0]
                    .intersects(rustix::event::PollFlags::HUP | rustix::event::PollFlags::ERR)
                {
                    break;
                }
                if !ready[0].is_empty() || !ready[1].is_empty() {
                    while event::poll(Duration::from_millis(1))? {
                        match event::read()? {
                            Input::Key(k) if k.kind != KeyEventKind::Release => match k.code {
                                KeyCode::Char('q') => {
                                    app.quit = true;
                                    break;
                                }
                                KeyCode::Char('c')
                                    if k.modifiers.contains(KeyModifiers::CONTROL) =>
                                {
                                    app.quit = true;
                                    break;
                                }
                                KeyCode::Char('z')
                                    if k.modifiers.contains(KeyModifiers::CONTROL) =>
                                {
                                    terminal::suspend(&mut terminal)?
                                }
                                KeyCode::Char('a') => app.view.toggle_size(),
                                _ => {}
                            },
                            Input::Resize(_, _) => terminal.resize()?,
                            _ => {}
                        }
                    }
                }
                if app.quit {
                    break;
                }
                app.paint(&mut terminal, 0)?;
            }
            return terminal.restore();
        }
    };
    let session = session(o.threads)?;
    send_initial(
        &session,
        checked_scan_request(ROOT, 1, path, o.cross, false, identity),
    )?;
    let mut ops: Option<FileOps> = None;
    let mut ops_attempted = false;
    let stdin = io::stdin();
    let mut next_frame = Instant::now() + FRAME;
    let mut phase = 0;
    let mut parser_ready = true;
    let mut ready = [rustix::event::PollFlags::empty(); 4];
    loop {
        if !ready[3].is_empty() {
            let event = signals.take()?;
            if event.terminate {
                break;
            }
            if event.quit {
                app.request_quit();
            }
            if event.suspend && !app.quit {
                app.disarm_confirmation();
                terminal::suspend(&mut terminal)?;
                app.redraw(true);
            }
            if event.resize {
                app.disarm_confirmation();
                terminal.resize()?;
                app.redraw(true);
            }
        }
        if ready[0].intersects(rustix::event::PollFlags::HUP | rustix::event::PollFlags::ERR) {
            return Err(io::Error::other("Terminal input disconnected"));
        }
        // Drain the parser's own buffered events with a small positive timeout
        // only after input or resize readiness, never periodically while idle.
        if parser_ready || !ready[0].is_empty() || !ready[3].is_empty() {
            parser_ready = false;
            for _ in 0..64 {
                if !event::poll(Duration::from_millis(1))? {
                    break;
                }
                let root_identity = app.root_identity;
                let admitted = ops
                    .as_ref()
                    .filter(|f| f.root_identity().is_some() && f.root_identity() == root_identity);
                match event::read()? {
                    Input::Key(k) => {
                        if app.key(k, terminal.size(), admitted) {
                            app.disarm_confirmation();
                            terminal::suspend(&mut terminal)?;
                            app.redraw(true);
                        }
                    }
                    Input::Mouse(m) => app.mouse(m, terminal.size(), admitted),
                    Input::Resize(_, _) => {
                        app.disarm_confirmation();
                        terminal.resize()?;
                        app.redraw(true);
                    }
                    Input::Paste(s) if app.query_edit => {
                        let mut q = app.view.query.clone();
                        q.extend(s.chars().filter(|c| !c.is_control()).take(1024));
                        app.view.set_query(q);
                        app.redraw(true);
                    }
                    _ => {}
                }
                parser_ready = true;
                if app.immediate {
                    break;
                }
            }
        }
        if app.quit {
            break;
        }
        session.drain_wake()?;
        let mut scan_backlog = false;
        for i in 0..16 {
            match session.try_recv() {
                Ok(e) => {
                    app.scan_event(e);
                    if i == 15 {
                        scan_backlog = true;
                    }
                }
                Err(TryRecvError::Empty) => break,
                Err(TryRecvError::Disconnected) => {
                    return Err(io::Error::other("Usage engine stopped"));
                }
            }
        }
        if !ops_attempted && app.root_identity.is_some() {
            ops_attempted = true;
            match FileOps::new(app.root.clone()) {
                Ok(f) => ops = Some(f),
                Err(e) => {
                    app.message(format!("Safe file actions unavailable: {e}"));
                }
            }
        }
        let mut drop_ops = false;
        let mut file_backlog = false;
        if let Some(file) = ops.as_ref() {
            file.drain_wake()?;
            for i in 0..16 {
                match file.try_recv() {
                    Ok(FileEvent::RootReady {
                        result: Ok(identity),
                    }) => {
                        if Some(identity) != app.root_identity {
                            drop_ops = true;
                            app.message("Scan root changed before file actions became ready");
                        } else {
                            app.preview_target = None;
                            app.redraw(true);
                        }
                    }
                    Ok(FileEvent::RootReady { result: Err(e) }) => {
                        drop_ops = true;
                        app.message(format!("Safe file actions unavailable: {e}"));
                    }
                    Ok(e) => app.file_event(e),
                    Err(TryRecvError::Empty) => break,
                    Err(TryRecvError::Disconnected) => {
                        drop_ops = true;
                        app.message("File worker stopped");
                        break;
                    }
                }
                if i == 15 {
                    file_backlog = true;
                }
            }
            if file.root_identity().is_some() && file.root_identity() != app.root_identity {
                drop_ops = true;
                app.message("Scan root identity changed; file actions cancelled");
            }
        }
        if drop_ops {
            if let Some(active) = app.active.take() {
                active.control.cancel();
            }
            app.queue.clear();
            app.pending_file = None;
            app.pending_preview = None;
            app.cancel_modal();
            ops = None;
        }
        let verified = ops
            .as_ref()
            .filter(|f| f.root_identity().is_some() && f.root_identity() == app.root_identity);
        app.sync_preview(terminal.size().0, verified);
        app.drain_requests(&session, verified)?;
        if app.closing && app.active.is_none() && app.queue.is_empty() {
            app.quit = true;
        }
        if app.quit {
            break;
        }
        let now = Instant::now();
        // Expiry is a real deadline; early queued Enter was consumed before this.
        if let Some(Modal::Confirm { guard, .. }) = app.modal.as_mut() {
            if guard.is_some_and(|d| now >= d) && !parser_ready {
                *guard = None;
                app.reviewable = false;
                app.redraw(true);
            }
        }
        // A worker may return its identities in the same iteration as 'd'.
        // Immediate painting intentionally interrupts parser draining, so a
        // buffered Enter/y from that input burst must not approve the modal.
        // Probe the parser itself (not just the tty fd: it can hold decoded
        // events) once before enabling the button, and drain any backlog
        // while the confirmation remains disarmed. No permanent idle polling.
        if app.needs_confirmation_fence() && !parser_ready {
            if event::poll(Duration::from_millis(1))? {
                parser_ready = true;
            } else {
                app.arm_confirmation();
            }
        }
        let active_scan = (matches!(app.view.status, Status::Scanning)
            || app
                .preview
                .as_ref()
                .is_some_and(|v| matches!(v.status, Status::Scanning)))
            && !app.paused;
        let animate =
            active_scan || app.active.is_some() && matches!(app.modal, Some(Modal::Queue));
        if now >= next_frame && animate {
            phase = (phase + 1) % 10;
            app.dirty = true;
        }
        if app.immediate || app.dirty && now >= next_frame {
            app.paint(&mut terminal, phase)?;
            next_frame = now + FRAME;
        }
        if scan_backlog || file_backlog || parser_ready {
            ready = [rustix::event::PollFlags::empty(); 4];
            continue;
        }
        let mut deadline = if animate || app.dirty {
            Some(next_frame)
        } else {
            None
        };
        if !app.pending.is_empty() || app.pending_file.is_some() || app.pending_preview.is_some() {
            let retry = now + Duration::from_millis(20);
            deadline = Some(deadline.map_or(retry, |d| d.min(retry)));
        }
        if let Some(Modal::Confirm { guard: Some(d), .. }) = app.modal.as_ref() {
            deadline = Some(deadline.map_or(*d, |n| n.min(*d)));
        }
        let file_fd = ops.as_ref().map_or_else(|| signals.fd(), FileOps::wake_fd);
        ready = terminal::wait(
            [stdin.as_fd(), session.wake_fd(), file_fd, signals.fd()],
            deadline,
        )?;
    }
    if let Some(active) = app.active.as_ref() {
        active.control.cancel();
    }
    terminal.restore()
}
fn main() {
    let result = args().and_then(|o| match o {
        None => Ok(true),
        Some(o) if o.output.is_some() => export(o),
        Some(o) => interactive(o).map(|()| true),
    });
    match result {
        Ok(true) => {}
        Ok(false) => std::process::exit(2),
        Err(e) => {
            eprintln!("ldu: {e}");
            std::process::exit(1);
        }
    }
}
