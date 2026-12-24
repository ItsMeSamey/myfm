use crate::{
    model::{Cursor, Entry, View},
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
    pub fn dialog_at(&self, column: u16, row: u16) -> Option<DialogChoice> {
        self.dialog_hits
            .iter()
            .find(|(x, y, _)| x.contains(&column) && y.contains(&row))
            .map(|(_, _, hit)| *hit)
    }
}

fn human(bytes: u64) -> String {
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
    format!("{size:.1} {}", UNITS[unit])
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
    apparent: bool,
    max: u64,
    width: u16,
    marked: bool,
    phase: usize,
) -> String {
    let mark = if marked { '✓' } else { ' ' };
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
    let size = entry.size(apparent);
    let prefix = if width >= 32 {
        format!(
            "{mark}{indicator} {:>9} {} ",
            human(size),
            bar(size, max, if width >= 52 { 10 } else { 5 })
        )
    } else if width >= 18 {
        format!("{mark}{indicator} {:>9} ", human(size))
    } else {
        format!("{mark}{indicator} ")
    };
    let left = width as usize - UnicodeWidthStr::width(prefix.as_str()).min(width as usize);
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
    footer: String,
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
    let (header, hits) = breadcrumbs(root, &view.path, width);
    f.breadcrumbs = hits;
    f.lines.push(Line::plain(header, Tone::Header));
    let content = height.saturating_sub(2) as usize;
    f.rows = view.visible(content);
    let max = view.max_size();
    let right_rows = preview.map(|v| v.visible(content));
    let right_max = preview.map_or(0, View::max_size);
    for i in 0..content {
        let cursor = f.rows.get(i).copied();
        let entry = cursor.and_then(|c| match c {
            Cursor::Node(id) => view.entry(id),
            _ => None,
        });
        let marked = entry.is_some_and(|e| view.visual && view.marks.contains(e.id));
        let tone = if cursor == Some(view.cursor) {
            Tone::Selected
        } else if marked {
            Tone::Marked
        } else if entry.is_some_and(|e| e.errors != 0) {
            Tone::Error
        } else if entry.is_some_and(|e| !e.done || e.excluded) {
            Tone::Muted
        } else {
            Tone::Normal
        };
        let left = match cursor {
            Some(Cursor::Parent) => "  ../".into(),
            Some(Cursor::Node(_)) => entry.map_or_else(String::new, |e| {
                entry_line(e, view.apparent, max, f.left_width, marked, phase)
            }),
            None => String::new(),
        };
        let right = if f.left_width < width {
            let value = if let Some(preview) = preview {
                right_rows
                    .as_ref()
                    .and_then(|r| r.get(i))
                    .and_then(|c| match c {
                        Cursor::Node(id) => preview.entry(*id),
                        _ => None,
                    })
                    .map_or_else(String::new, |e| {
                        entry_line(
                            e,
                            preview.apparent,
                            right_max,
                            width - f.left_width,
                            false,
                            phase,
                        )
                    })
            } else {
                preview_text
                    .get(i)
                    .map_or_else(String::new, |s| escape_name(std::ffi::OsStr::new(s)))
            };
            format!("│ {value}")
        } else {
            String::new()
        };
        f.lines.push(Line {
            left,
            right,
            tone,
            split: if f.left_width < width {
                f.left_width
            } else {
                0
            },
        });
    }
    if height >= 2 {
        f.lines
            .push(Line::plain(fit(&footer, width as usize), Tone::Header));
    }
    if let Some(d) = dialog {
        draw_dialog(&mut f, d, width, height);
    }
    f
}

fn draw_dialog(frame: &mut Frame, dialog: Dialog<'_>, width: u16, height: u16) {
    // A destructive choice must actually be visible before it can be
    // confirmed. Narrow terminals can always dismiss but not approve.
    if width < 24 || height < 6 {
        let text = fit("Terminal too small — Esc cancels", width as usize);
        if let Some(line) = frame.lines.last_mut() {
            *line = Line::plain(text, Tone::Error);
        }
        return;
    }
    let w = width.saturating_sub(2).min(76);
    let available = height.saturating_sub(4) as usize;
    let rows = dialog.rows.len().min(available);
    let h = (rows + 3) as u16;
    let x = (width - w) / 2;
    let y = (height - h) / 2;
    let make = |s: String| Line::plain(format!("{}{s}", " ".repeat(x as usize)), Tone::Dialog);
    let title = fit(dialog.title, w.saturating_sub(6) as usize);
    let tail = (w as usize).saturating_sub(5 + UnicodeWidthStr::width(title.as_str()));
    frame.lines[y as usize] = make(format!("┌ {title}{} ×┐", "─".repeat(tail)));
    frame
        .dialog_hits
        .push((x + w - 3..x + w, y..y + 1, DialogChoice::Cancel));
    for i in 0..rows {
        let prefix = if dialog.selected == Some(i) {
            "› "
        } else {
            "  "
        };
        let text = fit(
            &format!(
                "{prefix}{}",
                escape_name(std::ffi::OsStr::new(&dialog.rows[i]))
            ),
            w.saturating_sub(2) as usize,
        );
        let pad = (w as usize).saturating_sub(2 + UnicodeWidthStr::width(text.as_str()));
        frame.lines[y as usize + 1 + i] = make(format!("│{text}{}│", " ".repeat(pad)));
    }
    let buttons = if dialog.confirm {
        "[Enter] Yes   [Esc] Cancel"
    } else {
        dialog.footer
    };
    let text = fit(buttons, w.saturating_sub(2) as usize);
    let pad = (w as usize).saturating_sub(2 + UnicodeWidthStr::width(text.as_str()));
    let by = y + 1 + rows as u16;
    frame.lines[by as usize] = make(format!("│{text}{}│", " ".repeat(pad)));
    frame.lines[(by + 1) as usize] =
        make(format!("└{}┘", "─".repeat(w.saturating_sub(2) as usize)));
    if dialog.confirm
        && UnicodeWidthStr::width(buttons) <= w.saturating_sub(2) as usize
        && rows == dialog.rows.len()
    {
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
        );
        assert!(!f.reviewable);
        assert!(f.dialog_hits.is_empty());
    }
}
