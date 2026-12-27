use crate::{
    model::{Cursor, Entry, Graph, View},
    terminal::{Line, Tone, escape_name, fit},
};
use std::{
    ops::Range,
    path::{Path, PathBuf},
};
use unicode_width::UnicodeWidthStr;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DialogChoice {
    Accept,
    Cancel,
    Up,
    Down,
    Outside,
    QueueRow(usize),
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Action {
    Help,
    Queue,
    Delete,
    Clear,
    Filter,
    Sort,
    Size,
    Graph,
}
pub struct Dialog<'a> {
    pub title: &'a str,
    pub rows: &'a [String],
    pub footer: &'a str,
    pub confirm: bool,
    pub selected: Option<usize>,
}
#[derive(Default)]
pub struct Frame {
    pub lines: Vec<Line>,
    pub rows: Vec<Cursor>,
    pub breadcrumbs: Vec<(Range<u16>, PathBuf)>,
    pub left_width: u16,
    pub actions: Vec<(Range<u16>, u16, Action)>,
    pub max_scroll: usize,
    pub dialog_hits: Vec<(Range<u16>, Range<u16>, DialogChoice)>,
    pub dialog_rect: Option<(Range<u16>, Range<u16>)>,
    pub reviewable: bool,
}
impl Frame {
    pub fn row_at(&self, column: u16, row: u16) -> Option<Cursor> {
        if column >= self.left_width || row == 0 {
            return None;
        }
        self.rows.get(row as usize - 1).copied()
    }
    pub fn breadcrumb_at(&self, column: u16, row: u16) -> Option<PathBuf> {
        if row != 0 {
            return None;
        }
        self.breadcrumbs
            .iter()
            .find(|(range, _)| range.contains(&column))
            .map(|(_, path)| path.clone())
    }
    pub fn action_at(&self, x: u16, y: u16) -> Option<Action> {
        self.actions
            .iter()
            .find(|(r, row, _)| *row == y && r.contains(&x))
            .map(|(_, _, a)| *a)
    }
    pub fn dialog_at(&self, column: u16, row: u16) -> Option<DialogChoice> {
        if self
            .dialog_rect
            .as_ref()
            .is_some_and(|(x, y)| !x.contains(&column) || !y.contains(&row))
        {
            return Some(DialogChoice::Outside);
        }
        self.dialog_hits
            .iter()
            .find(|(x, y, _)| x.contains(&column) && y.contains(&row))
            .map(|(_, _, hit)| *hit)
    }
}

pub fn human(bytes: u64) -> String {
    const UNITS: [&str; 7] = ["B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"];
    if bytes < 1024 {
        return format!("{bytes} B");
    }
    let mut unit = 0;
    let mut size = bytes as f64;
    while size >= 1024. && unit + 1 < UNITS.len() {
        size /= 1024.;
        unit += 1;
    }
    if size >= 100. {
        format!("{size:.0} {}", UNITS[unit])
    } else {
        format!("{size:.1} {}", UNITS[unit])
    }
}
fn bar(size: u64, max: u64, width: usize) -> String {
    if width == 0 || max == 0 {
        return " ".repeat(width);
    }
    const PARTS: [char; 8] = [' ', '▏', '▎', '▍', '▌', '▋', '▊', '▉'];
    let eighths =
        ((u128::from(size) * width as u128 * 8) / u128::from(max)).min(width as u128 * 8) as usize;
    let mut out = "█".repeat(eighths / 8);
    if eighths / 8 < width {
        out.push(PARTS[eighths % 8]);
        out.extend(std::iter::repeat_n(' ', width - eighths / 8 - 1));
    }
    out
}
fn entry_line(
    entry: &Entry,
    view: &View,
    width: u16,
    cursor: bool,
    marked: bool,
    phase: usize,
) -> String {
    let mark = if cursor {
        '›'
    } else if marked {
        '✓'
    } else {
        ' '
    };
    let indicator = if entry.excluded {
        '↗'
    } else if entry.errors != 0 {
        '!'
    } else if !entry.done {
        ['⠋', '⠙', '⠹', '⠸', '⠼', '⠴', '⠦', '⠧', '⠇', '⠏'][phase % 10]
    } else {
        ' '
    };
    let mut name = escape_name(&entry.name);
    if entry.directory {
        name.push('/');
    }
    let size = entry.size(view.apparent);
    let mut prefix = format!("{mark}{indicator}");
    if width >= 18 {
        prefix.push_str(&format!("{:>9} ", human(size)));
    }
    if view.counts && width >= 34 {
        prefix.push_str(&format!("{:>6} ", entry.items));
    }
    if width >= 32 {
        match view.graph {
            Graph::Bar => {
                prefix.push_str(&bar(size, view.bytes(), (width as usize / 6).clamp(4, 16)));
                prefix.push(' ');
            }
            Graph::Percent => prefix.push_str(&format!(
                "{:>5.1}% ",
                size as f64 * 100. / view.bytes().max(1) as f64
            )),
            Graph::Off => {}
        }
    }
    let left = (width as usize).saturating_sub(UnicodeWidthStr::width(prefix.as_str()));
    format!("{prefix}{}", fit(&name, left))
}

fn breadcrumbs(root: &Path, path: &Path, width: u16) -> (String, Vec<(Range<u16>, PathBuf)>) {
    let mut pieces = Vec::new();
    let mut cursor = PathBuf::new();
    for component in path.components() {
        cursor.push(component.as_os_str());
        let label = if cursor == Path::new("/") {
            "/".into()
        } else {
            escape_name(component.as_os_str())
        };
        pieces.push((label, cursor.clone()));
    }
    if pieces.is_empty() {
        return (String::new(), Vec::new());
    }
    let total = |from: usize| {
        pieces[from..]
            .iter()
            .map(|(label, _)| UnicodeWidthStr::width(label.as_str()))
            .sum::<usize>()
            + pieces.len().saturating_sub(from + 1)
    };
    let mut start = 0;
    while start + 1 < pieces.len() && total(start) + usize::from(start > 0) * 2 > width as usize {
        start += 1;
    }
    let mut text = if start > 0 {
        "…/".to_owned()
    } else {
        String::new()
    };
    let mut hits = Vec::new();
    for (i, (label, p)) in pieces.iter().enumerate().skip(start) {
        if i > start && !text.ends_with('/') {
            text.push('/');
        }
        let x = UnicodeWidthStr::width(text.as_str());
        if x >= width as usize {
            break;
        }
        let label = fit(label, width as usize - x);
        text.push_str(&label);
        let end = UnicodeWidthStr::width(text.as_str());
        if p.starts_with(root) && end > x {
            hits.push((x as u16..end as u16, p.clone()));
        }
    }
    (fit(&text, width as usize), hits)
}

pub fn build(
    root: &Path,
    view: &View,
    preview: Option<&View>,
    preview_text: &[String],
    size: (u16, u16),
    phase: usize,
    status: &str,
    activity: &str,
    footer: String,
    scroll: usize,
    preview_offset: usize,
    dialog: Option<Dialog<'_>>,
) -> Frame {
    let (width, height) = size;
    let mut f = Frame {
        left_width: if width >= 96 {
            (u32::from(width) * 4 / 7) as u16
        } else {
            width
        },
        ..Default::default()
    };
    if width == 0 || height == 0 {
        return f;
    }
    let mut controls = Vec::new();
    if view.visual {
        controls.push((
            format!("{} selected", view.marks.count(view.total_entries())),
            Action::Clear,
        ));
        if width >= 28 {
            controls.push((
                if width < 37 { "delete" } else { "[d] delete" }.to_owned(),
                Action::Delete,
            ));
        }
    } else if !activity.is_empty() {
        controls.push((activity.to_owned(), Action::Queue));
    }
    if !view.visual || width >= 37 {
        controls.push(("? help".to_owned(), Action::Help));
    }
    let mut right = width as usize;
    let mut tail = String::new();
    for (label, action) in controls.into_iter().rev() {
        let len = label.as_str().width();
        if len + 6 <= right {
            f.actions
                .push(((right - len) as u16..right as u16, 0, action));
            right -= len + 2;
            tail.insert_str(0, &format!("  {label}"));
        }
    }
    let state = if right > status.width() + 10 {
        format!("  {status}")
    } else {
        String::new()
    };
    let (mut header, hits) = breadcrumbs(root, &view.path, (right - state.width()) as u16);
    header.push_str(&state);
    header.push_str(&" ".repeat(right.saturating_sub(header.width())));
    header.push_str(&tail);
    f.breadcrumbs = hits;
    f.lines.push(Line::plain(header, Tone::Header));
    let content = height.saturating_sub(2) as usize;
    f.rows = view.visible(content);
    let right_rows = preview.map(|v| v.visible(content));
    for i in 0..content {
        let cursor = f.rows.get(i).copied();
        let entry = cursor.and_then(|c| match c {
            Cursor::Node(id) => view.entry(id),
            _ => None,
        });
        let marked = entry.is_some_and(|e| view.visual && view.marks.contains(e.id));
        let tone = if marked {
            Tone::Marked
        } else if cursor == Some(view.cursor) {
            Tone::Selected
        } else if entry.is_some_and(|e| e.errors != 0) {
            Tone::Error
        } else if entry.is_some_and(|e| !e.done || e.excluded) {
            Tone::Muted
        } else if entry.is_some_and(|e| e.directory) {
            Tone::Directory
        } else {
            Tone::Normal
        };
        let left = match cursor {
            Some(Cursor::Parent) => if view.cursor == Cursor::Parent {
                "› ../"
            } else {
                "  ../"
            }
            .into(),
            Some(Cursor::Node(_)) => entry.map_or_else(String::new, |e| {
                entry_line(
                    e,
                    view,
                    f.left_width,
                    cursor == Some(view.cursor),
                    marked,
                    phase,
                )
            }),
            None if i == 1 && view.count() == 0 => if !view.query.is_empty() {
                "  No matches"
            } else if matches!(view.status, myfm_usage::Status::Scanning) {
                "  …"
            } else if view.total_entries() > 0 {
                "  Hidden entries only"
            } else {
                "  Empty folder"
            }
            .into(),
            None => String::new(),
        };
        let right = if f.left_width < width {
            let value = if i == 0 {
                view.selected().map_or("Preview".to_owned(), |e| {
                    format!("{}  {}", escape_name(&e.name), human(e.size(view.apparent)))
                })
            } else if let Some(preview) = preview {
                right_rows
                    .as_ref()
                    .and_then(|r| r.get(i - usize::from(r.first() != Some(&Cursor::Parent))))
                    .and_then(|c| match c {
                        Cursor::Node(id) => preview.entry(*id),
                        _ => None,
                    })
                    .map_or_else(String::new, |e| {
                        entry_line(e, preview, width - f.left_width - 2, false, false, phase)
                    })
            } else {
                preview_text
                    .get(i - 1 + preview_offset)
                    .map_or_else(String::new, |s| escape_name(std::ffi::OsStr::new(s)))
            };
            format!("│ {value}")
        } else {
            String::new()
        };
        f.lines.push(Line {
            left,
            right,
            overlay: None,
            tone,
            split: if f.left_width < width {
                f.left_width
            } else {
                0
            },
        });
    }
    if height >= 2 {
        let mut text = escape_name(std::ffi::OsStr::new(&footer));
        if text.is_empty() {
            let sort = match view.sort {
                crate::model::Sort::Size => "Size",
                crate::model::Sort::Name => "Name",
                crate::model::Sort::Items => "Items",
            };
            let direction = if view.reversed ^ (view.sort == crate::model::Sort::Name) {
                "↑"
            } else {
                "↓"
            };
            let count = if view.count() == view.total_entries() {
                if view.count() == 1 {
                    "1 entry".into()
                } else {
                    format!("{} entries", view.count())
                }
            } else {
                format!("{}/{} entries", view.count(), view.total_entries())
            };
            text = format!("{}  {count}", human(view.bytes()));
            let mode = if view.apparent {
                "Apparent"
            } else {
                "Allocated"
            };
            for (label, action) in [
                (format!("{sort} {direction}"), Action::Sort),
                (mode.into(), Action::Size),
                ("/ filter".into(), Action::Filter),
                ("g graph".into(), Action::Graph),
            ] {
                let x = text.width() + 3;
                let end = x + label.width();
                if end > width as usize {
                    break;
                }
                text.push_str("   ");
                text.push_str(&label);
                f.actions.push((x as u16..end as u16, height - 1, action));
            }
            if view.dirs_first {
                text.push_str("   Folders first");
            }
        }
        f.lines
            .push(Line::plain(fit(&text, width as usize), Tone::Footer));
    }
    if let Some(d) = dialog {
        draw_dialog(&mut f, d, width, height, scroll);
    }
    f
}

fn draw_dialog(frame: &mut Frame, dialog: Dialog<'_>, width: u16, height: u16, scroll: usize) {
    // A destructive choice must actually be visible before it can be
    // confirmed. Narrow terminals can always dismiss but not approve.
    if width < 24 || height < 6 {
        let text = fit("Resize or Esc to cancel", width as usize);
        if let Some(line) = frame.lines.last_mut() {
            *line = Line::plain(text, Tone::Error);
        }
        return;
    }
    let w = width.saturating_sub(2).min(match dialog.title {
        "Help" => 51,
        "Quit" => 34,
        "Information" => 58,
        _ => 76,
    });
    let available = height.saturating_sub(5) as usize;
    let rows = dialog.rows.len().min(available);
    let h = (rows + 3) as u16;
    let x = (width - w) / 2;
    let y = (height - h) / 2;
    let inner = w as usize - 2;
    frame.max_scroll = dialog.rows.len() - rows;
    let start = scroll.min(frame.max_scroll);
    let mut paint = |row: u16, s: String, tone| {
        frame.lines[row as usize].overlay = Some((x, s, tone));
    };
    let title = fit(dialog.title, inner - 5);
    paint(
        y,
        format!("┌ {title} {} ×┐", "─".repeat(inner - 4 - title.width())),
        Tone::DialogTitle,
    );
    frame
        .dialog_hits
        .push((x + w - 3..x + w, y..y + 1, DialogChoice::Cancel));
    for i in 0..rows {
        let row = y + 1 + i as u16;
        let idx = start + i;
        let selected = dialog.selected == Some(idx);
        let prefix = if selected { "› " } else { "  " };
        let label = &dialog.rows[idx];
        let text = fit(&escape_name(std::ffi::OsStr::new(label)), inner - 3);
        let edge = if frame.max_scroll > 0 && i == start * (rows - 1) / frame.max_scroll {
            "█"
        } else {
            "│"
        };
        let tone = if selected {
            Tone::DialogSelected
        } else if label.ends_with(" mode") || label == "Common keys" {
            Tone::DialogTitle
        } else {
            Tone::Dialog
        };
        paint(
            row,
            format!(
                "│{prefix}{text}{}{edge}",
                " ".repeat(inner - 2 - text.width())
            ),
            tone,
        );
        if dialog.selected.is_some() {
            frame
                .dialog_hits
                .push((x + 1..x + w - 1, row..row + 1, DialogChoice::QueueRow(idx)));
        }
    }
    let buttons = if dialog.confirm && (inner < 26 || rows != dialog.rows.len()) {
        "Resize or Esc to cancel"
    } else if dialog.confirm {
        "[Enter] Yes   [Esc] Cancel"
    } else {
        dialog.footer
    };
    let text = fit(buttons, w.saturating_sub(2) as usize);
    let pad = (w as usize).saturating_sub(2 + UnicodeWidthStr::width(text.as_str()));
    let by = y + 1 + rows as u16;
    paint(
        by,
        format!("│{text}{}│", " ".repeat(pad)),
        Tone::DialogTitle,
    );
    let bottom = if frame.max_scroll > 0 {
        frame
            .dialog_hits
            .push((x + w - 8..x + w - 5, by + 1..by + 2, DialogChoice::Up));
        frame
            .dialog_hits
            .push((x + w - 5..x + w - 2, by + 1..by + 2, DialogChoice::Down));
        let hint = if inner >= 34 {
            " Wheel / PgUp PgDn "
        } else {
            ""
        };
        format!("{}{} ↑  ↓ ─", "─".repeat(inner - 7 - hint.len()), hint)
    } else {
        "─".repeat(inner)
    };
    paint(by + 1, format!("└{bottom}┘"), Tone::Dialog);
    if buttons.starts_with("[Esc]") {
        frame
            .dialog_hits
            .push((x + 1..x + 13, by..by + 1, DialogChoice::Cancel));
    }
    if dialog.confirm && buttons.starts_with("[Enter]") && rows == dialog.rows.len() {
        frame.reviewable = true;
        frame
            .dialog_hits
            .push((x + 1..x + 12, by..by + 1, DialogChoice::Accept));
        frame
            .dialog_hits
            .push((x + 15..x + w - 1, by..by + 1, DialogChoice::Cancel));
    }
    frame.dialog_rect = Some((x..x + w, y..y + h));
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn proportional_bar_and_header_hit_are_cell_bounded() {
        assert_eq!(bar(1, 8, 1), "▏");
        assert_eq!(bar(4, 8, 2), "█ ");
        let (path, hits) = breadcrumbs(Path::new("/home/me"), Path::new("/home/me/文書"), 18);
        assert!(UnicodeWidthStr::width(path.as_str()) <= 18);
        assert!(
            hits.iter()
                .all(|(r, p)| r.end <= 18 && p.starts_with("/home/me"))
        );
    }
    #[test]
    fn no_approval_when_terminal_too_small() {
        let mut f = Frame {
            lines: vec![Line::default(); 3],
            ..Default::default()
        };
        draw_dialog(
            &mut f,
            Dialog {
                title: "delete",
                rows: &["target".into()],
                footer: "",
                confirm: true,
                selected: None,
            },
            10,
            3,
            0,
        );
        assert!(!f.reviewable);
        assert!(f.dialog_hits.is_empty());
    }

    #[test]
    fn confirmation_needs_a_visible_target_and_both_buttons() {
        for width in 1..90 {
            for height in 1..10 {
                let mut frame = Frame {
                    lines: vec![Line::default(); height as usize],
                    ..Default::default()
                };
                draw_dialog(
                    &mut frame,
                    Dialog {
                        title: "Confirm deletion",
                        rows: &["Delete?".into(), "target".into()],
                        footer: "",
                        confirm: true,
                        selected: None,
                    },
                    width,
                    height,
                    0,
                );
                assert_eq!(frame.reviewable, width >= 30 && height >= 7);
                for line in frame.lines {
                    if let Some((x, text, _)) = line.overlay {
                        assert!(x as usize + text.width() <= width as usize);
                    }
                }
            }
        }
    }

    #[test]
    fn header_hitboxes_and_footer_fit_narrow_terminals() {
        let mut view = View::new("/tmp/文書".into(), 1, false);
        view.toggle_visual();
        for width in 1..150 {
            let frame = build(
                Path::new("/tmp"),
                &view,
                None,
                &[],
                (width, 12),
                0,
                "Scan complete",
                "",
                "".into(),
                0,
                0,
                None,
            );
            assert_eq!(frame.lines[0].left.width(), width as usize);
            assert!(frame.lines[11].left.width() <= width as usize);
            for (range, row, action) in &frame.actions {
                assert!(range.end <= width);
                assert_eq!(frame.action_at(range.start, *row), Some(*action));
            }
        }
    }
}
