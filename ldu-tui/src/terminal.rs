//! Terminal ownership and rendering only. No filesystem traversal here.
//! The signal self-pipe wakes the same blocking poll as the shared scan.
use crate::theme::Theme;
use crossterm::{
    cursor::{Hide, MoveTo, Show},
    event::{DisableBracketedPaste, DisableMouseCapture, EnableBracketedPaste, EnableMouseCapture},
    execute, queue,
    style::{Attribute, Print, ResetColor, SetAttribute, SetStyle},
    terminal::{
        self, Clear, ClearType, DisableLineWrap, EnableLineWrap, EnterAlternateScreen,
        LeaveAlternateScreen,
    },
};
use signal_hook::{
    SigId,
    consts::{SIGCONT, SIGHUP, SIGINT, SIGTERM, SIGTSTP, SIGWINCH},
    low_level,
};
use std::{
    io::{self, IsTerminal, Read, Write},
    os::fd::{AsFd, BorrowedFd},
    os::unix::net::UnixStream,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
};
use unicode_segmentation::UnicodeSegmentation;
use unicode_width::UnicodeWidthStr;

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum Tone {
    #[default]
    Normal,
    Muted,
    Header,
    Error,
    Selected,
    Marked,
    Dialog,
    DialogTitle,
    DialogSelected,
    Footer,
    Directory,
}

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct Line {
    pub left: String,
    pub right: String,
    pub tone: Tone,
    pub split: u16,
    pub overlay: Option<(u16, String, Tone)>,
}
impl Line {
    pub fn plain(text: String, tone: Tone) -> Self {
        Self {
            left: text,
            right: String::new(),
            tone,
            split: 0,
            overlay: None,
        }
    }
}

pub fn escape_name(name: &std::ffi::OsStr) -> String {
    use std::{fmt::Write, os::unix::ffi::OsStrExt};
    let mut out = String::new();
    for chunk in name.as_bytes().utf8_chunks() {
        for c in chunk.valid().chars() {
            // Terminal control sequences, line separators, and directional
            // overrides are data, never formatting instructions or fake names.
            if c.is_control()
                || matches!(c,'\u{2028}'|'\u{2029}'|'\u{202a}'..='\u{202e}'|'\u{2066}'..='\u{2069}')
            {
                out.extend(c.escape_default());
            } else {
                out.push(c);
            }
        }
        for b in chunk.invalid() {
            let _ = write!(&mut out, "\\x{b:02X}");
        }
    }
    out
}

pub fn fit(text: &str, cells: usize) -> String {
    if cells == 0 {
        return String::new();
    }
    if UnicodeWidthStr::width(text) <= cells {
        return text.to_owned();
    }
    let mut out = String::new();
    let mut used = 0;
    for g in text.graphemes(true) {
        let n = UnicodeWidthStr::width(g);
        if used + n > cells - 1 {
            break;
        }
        used += n;
        out.push_str(g);
    }
    out.push('…');
    out
}

pub struct Terminal {
    output: io::Stdout,
    theme: Theme,
    mouse: bool,
    active: bool,
    previous: Vec<Line>,
    dimensions: (u16, u16),
}
impl Terminal {
    pub fn enter(mouse: bool) -> io::Result<Self> {
        if !io::stdin().is_terminal() || !io::stdout().is_terminal() {
            return Err(io::Error::other(
                "Interactive browsing requires a terminal on both stdin and stdout",
            ));
        }
        let mut terminal = Self {
            output: io::stdout(),
            theme: Theme::default(),
            mouse,
            active: false,
            previous: Vec::new(),
            dimensions: (0, 0),
        };
        terminal.resume()?;
        Ok(terminal)
    }
    pub fn resume(&mut self) -> io::Result<()> {
        if self.active {
            return Ok(());
        }
        self.theme = Theme::detect();
        terminal::enable_raw_mode()?;
        // Set before issuing the command so any partial setup is unwound.
        self.active = true;
        {
            use rustix::termios::{OptionalActions, SpecialCodeIndex, tcgetattr, tcsetattr};
            let stdin = io::stdin();
            let mut mode = tcgetattr(stdin.as_fd())?;
            mode.special_codes[SpecialCodeIndex::VMIN] = 0;
            mode.special_codes[SpecialCodeIndex::VTIME] = 0;
            tcsetattr(stdin.as_fd(), OptionalActions::Now, &mode)?;
        }
        execute!(
            self.output,
            EnterAlternateScreen,
            DisableLineWrap,
            Hide,
            EnableBracketedPaste
        )?;
        if self.mouse {
            execute!(self.output, EnableMouseCapture)?;
        }
        let (w, h) = terminal::size()?;
        self.dimensions = (w.min(4096), h.min(4096));
        self.previous.clear();
        Ok(())
    }
    pub fn restore(&mut self) -> io::Result<()> {
        if !self.active {
            return Ok(());
        }
        self.active = false;
        let mouse = if self.mouse {
            execute!(self.output, DisableMouseCapture)
        } else {
            Ok(())
        };
        let screen = execute!(
            self.output,
            SetAttribute(Attribute::Reset),
            ResetColor,
            Show,
            DisableBracketedPaste,
            EnableLineWrap,
            LeaveAlternateScreen
        );
        // Always restore termios even if the terminal's output disappeared.
        let raw = terminal::disable_raw_mode();
        mouse.and(screen).and(raw)
    }
    pub fn resize(&mut self) -> io::Result<()> {
        let (w, h) = terminal::size()?;
        let new = (w.min(4096), h.min(4096));
        if new != self.dimensions {
            self.dimensions = new;
            self.previous.clear();
        }
        Ok(())
    }
    pub fn size(&self) -> (u16, u16) {
        self.dimensions
    }
    pub fn paint(&mut self, mut lines: Vec<Line>) -> io::Result<()> {
        let (width, height) = self.dimensions;
        lines.resize(height as usize, Line::default());
        if self.previous == lines {
            return Ok(());
        }
        let mut out = self.output.lock();
        for (y, line) in lines.iter().enumerate() {
            if self.previous.get(y) == Some(line) {
                continue;
            }
            queue!(
                out,
                MoveTo(0, y as u16),
                SetAttribute(Attribute::Reset),
                SetStyle(self.theme.style(Tone::Normal)),
                Clear(ClearType::CurrentLine)
            )?;
            if line.tone != Tone::Normal {
                queue!(out, SetStyle(self.theme.style(line.tone)))?;
            }
            let left_width = if line.split == 0 {
                width
            } else {
                line.split.min(width)
            } as usize;
            let left = fit(&line.left, left_width);
            queue!(out, Print(&left))?;
            if matches!(line.tone, Tone::Selected | Tone::Marked) {
                let padding = left_width.saturating_sub(UnicodeWidthStr::width(left.as_str()));
                queue!(out, Print(" ".repeat(padding)))?;
            }
            if line.split != 0 && line.split < width {
                queue!(out, MoveTo(line.split, y as u16))?;
                queue!(
                    out,
                    SetAttribute(Attribute::Reset),
                    SetStyle(self.theme.style(Tone::Normal))
                )?;
                queue!(out, Print(fit(&line.right, (width - line.split) as usize)))?;
            }
            if let Some((x, text, tone)) = &line.overlay
                && *x < width
            {
                queue!(
                    out,
                    MoveTo(*x, y as u16),
                    SetAttribute(Attribute::Reset),
                    SetStyle(self.theme.style(*tone)),
                    Print(fit(text, (width - *x) as usize))
                )?;
            }
        }
        queue!(out, SetAttribute(Attribute::Reset), ResetColor)?;
        out.flush()?;
        self.previous = lines;
        Ok(())
    }
}
impl Drop for Terminal {
    fn drop(&mut self) {
        let _ = self.restore();
    }
}

pub struct Signals {
    reader: UnixStream,
    registrations: Vec<SigId>,
    quit: Arc<AtomicBool>,
    terminate: Arc<AtomicBool>,
    suspend: Arc<AtomicBool>,
    resize: Arc<AtomicBool>,
}
#[derive(Default)]
pub struct SignalState {
    pub quit: bool,
    pub terminate: bool,
    pub suspend: bool,
    pub resize: bool,
}
impl Signals {
    pub fn new() -> io::Result<Self> {
        let (reader, writer) = UnixStream::pair()?;
        reader.set_nonblocking(true)?;
        writer.set_nonblocking(true)?;
        #[cfg(target_os = "macos")]
        rustix::net::sockopt::set_socket_nosigpipe(&writer, true)?;
        let mut signals = Self {
            reader,
            registrations: Vec::new(),
            quit: Arc::new(AtomicBool::new(false)),
            terminate: Arc::new(AtomicBool::new(false)),
            suspend: Arc::new(AtomicBool::new(false)),
            resize: Arc::new(AtomicBool::new(false)),
        };
        for (signal, flag) in [
            (SIGINT, &signals.quit),
            (SIGTERM, &signals.terminate),
            (SIGHUP, &signals.terminate),
            (SIGTSTP, &signals.suspend),
            (SIGCONT, &signals.resize),
            (SIGWINCH, &signals.resize),
        ] {
            signals
                .registrations
                .push(signal_hook::flag::register(signal, Arc::clone(flag))?);
            signals
                .registrations
                .push(low_level::pipe::register(signal, writer.try_clone()?)?);
        }
        Ok(signals)
    }
    pub fn fd(&self) -> BorrowedFd<'_> {
        self.reader.as_fd()
    }
    pub fn take(&mut self) -> io::Result<SignalState> {
        let mut buf = [0; 256];
        loop {
            match self.reader.read(&mut buf) {
                Ok(0) => return Err(io::Error::other("signal pipe closed")),
                Ok(_) => {}
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(e) => return Err(e),
            }
        }
        let terminate = self.terminate.swap(false, Ordering::AcqRel);
        Ok(SignalState {
            quit: self.quit.swap(false, Ordering::AcqRel) || terminate,
            terminate,
            suspend: self.suspend.swap(false, Ordering::AcqRel),
            resize: self.resize.swap(false, Ordering::AcqRel),
        })
    }
}
impl Drop for Signals {
    fn drop(&mut self) {
        for id in self.registrations.drain(..) {
            low_level::unregister(id);
        }
    }
}

/// Wait indefinitely when neither scan, file actions, input nor resize is
/// pending. A deadline is used only for active coalesced rendering or a
/// real confirmation hold, never a permanent 25ms signal/resize probe.
pub fn wait<const N: usize>(
    fds: [BorrowedFd<'_>; N],
    deadline: Option<std::time::Instant>,
) -> io::Result<[rustix::event::PollFlags; N]> {
    use rustix::event::{PollFd, PollFlags, Timespec, poll};
    let mut descriptors = fds.map(|fd| PollFd::from_borrowed_fd(fd, PollFlags::IN));
    let timeout = deadline.map(|d| {
        let t = d.saturating_duration_since(std::time::Instant::now());
        Timespec {
            tv_sec: t.as_secs().try_into().unwrap_or(i64::MAX),
            tv_nsec: t.subsec_nanos().into(),
        }
    });
    match poll(&mut descriptors, timeout.as_ref()) {
        Ok(_) => Ok(std::array::from_fn(|i| descriptors[i].revents())),
        Err(rustix::io::Errno::INTR) => Ok([PollFlags::empty(); N]),
        Err(e) => Err(e.into()),
    }
}

pub fn suspend(terminal: &mut Terminal) -> io::Result<()> {
    terminal.restore()?;
    // SIGSTOP cannot reenter our SIGTSTP handler. The shell resumes us
    // normally, after which raw/alternate-screen ownership is reacquired.
    rustix::process::kill_process(rustix::process::getpid(), rustix::process::Signal::STOP)?;
    terminal.resume()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clipping_and_escape_preserve_terminal_cells() {
        use std::os::unix::ffi::OsStrExt;
        assert_eq!(fit("日本語", 4), "日…");
        assert_eq!(fit("a\u{301}bc", 2), "a\u{301}…");
        let escaped = escape_name(std::ffi::OsStr::from_bytes(b"\x1b[31m\xff\n"));
        assert!(!escaped.contains('\x1b') && !escaped.contains('\n'));
        assert!(escaped.contains("\\xFF"));
    }
}
