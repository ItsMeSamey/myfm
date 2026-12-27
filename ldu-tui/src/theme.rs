//! Read desktop colors at terminal entry. Never consume input for color probes.
use crate::terminal::Tone;
use crossterm::style::{Attribute, Color, ContentStyle};
use std::{env, fs::File, io::Read, path::PathBuf, process::Command};

#[derive(Default)]
pub struct Theme {
    base: ContentStyle,
    selection: ContentStyle,
    link: Option<Color>,
    error: Option<Color>,
}

fn rgb(text: &str, parse: impl Fn(&str) -> Option<u8>) -> Option<Color> {
    let mut parts = text.split(',').map(|n| parse(n.trim()));
    let color = Color::Rgb {
        r: parts.next()??,
        g: parts.next()??,
        b: parts.next()??,
    };
    parts.next().is_none().then_some(color)
}

fn kde(path: PathBuf) -> Option<String> {
    let mut text = String::new();
    if !path.is_file() {
        return None;
    }
    File::open(path)
        .ok()?
        .take(256 * 1024)
        .read_to_string(&mut text)
        .ok()?;
    Some(text)
}

fn portal_accent() -> Option<Color> {
    env::var_os("DBUS_SESSION_BUS_ADDRESS")?;
    let output = Command::new("/usr/bin/gdbus")
        .args([
            "call",
            "--session",
            "--timeout",
            "1",
            "--dest",
            "org.freedesktop.portal.Desktop",
            "--object-path",
            "/org/freedesktop/portal/desktop",
            "--method",
            "org.freedesktop.portal.Settings.Read",
            "org.freedesktop.appearance",
            "accent-color",
        ])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    portal_rgb(std::str::from_utf8(&output.stdout).ok()?)
}

fn portal_rgb(text: &str) -> Option<Color> {
    let (_, tuple) = text.rsplit_once('(')?;
    rgb(tuple.split_once(')')?.0, |n| {
        let n = n.parse::<f32>().ok()?;
        (0.0..=1.0).contains(&n).then(|| (255.0 * n).round() as u8)
    })
}

// Relative luminance threshold for choosing the higher contrast of black and white.
fn light(r: u8, g: u8, b: u8) -> bool {
    let linear = |n: u8| {
        let c = f32::from(n) / 255.0;
        if c <= 0.04045 {
            c / 12.92
        } else {
            ((c + 0.055) / 1.055).powf(2.4)
        }
    };
    0.2126 * linear(r) + 0.7152 * linear(g) + 0.0722 * linear(b) > 0.179
}

impl Theme {
    pub fn detect() -> Self {
        let term = env::var("TERM").unwrap_or_default();
        if env::var_os("NO_COLOR").is_some_and(|s| !s.is_empty()) || term == "dumb" {
            return Self::default();
        }
        let mut theme = Self::default();
        if matches!(env::var("COLORTERM").as_deref(), Ok("truecolor" | "24bit"))
            || term.ends_with("-direct")
        {
            let config = env::var_os("XDG_CONFIG_HOME")
                .map(PathBuf::from)
                .or_else(|| env::var_os("HOME").map(|p| PathBuf::from(p).join(".config")));
            let palette = env::var_os("KDE_COLOR_SCHEME_PATH")
                .map(PathBuf::from)
                .and_then(kde)
                .or_else(|| config.and_then(|p| kde(p.join("kdeglobals"))));
            if let Some(text) = palette {
                theme.read_palette(&text)
            }
            theme.selection.background_color =
                theme.selection.background_color.or_else(portal_accent);
        }
        theme.finish(&env::var("COLORFGBG").unwrap_or_default());
        theme
    }

    fn read_palette(&mut self, text: &str) {
        let mut section = "";
        for line in text.lines().map(str::trim) {
            if line.starts_with('[') {
                section = line;
                continue;
            }
            let Some((key, value)) = line.split_once('=') else {
                continue;
            };
            let Some(color) = rgb(value, |v| v.parse().ok()) else {
                continue;
            };
            match (section, key.trim()) {
                ("[Colors:View]", "BackgroundNormal") => self.base.background_color = Some(color),
                ("[Colors:View]", "ForegroundNormal") => self.base.foreground_color = Some(color),
                ("[Colors:View]", "ForegroundNegative") => self.error = Some(color),
                ("[Colors:View]", "ForegroundLink") => self.link = Some(color),
                ("[Colors:Selection]", "BackgroundNormal") => {
                    self.selection.background_color = Some(color)
                }
                ("[Colors:Selection]", "ForegroundNormal") => {
                    self.selection.foreground_color = Some(color)
                }
                ("[General]", "AccentColor") => {
                    self.selection.background_color.get_or_insert(color);
                }
                _ => {}
            }
        }
    }

    fn finish(&mut self, colorfgbg: &str) {
        let bright = match (self.base.background_color, self.base.foreground_color) {
            (Some(Color::Rgb { r, g, b }), Some(_)) => light(r, g, b),
            _ => {
                self.base = ContentStyle::default();
                matches!(colorfgbg.rsplit(';').next(), Some("7" | "15"))
            }
        };
        self.error
            .get_or_insert(if bright { Color::DarkRed } else { Color::Red });
        self.link
            .get_or_insert(if bright { Color::DarkCyan } else { Color::Cyan });
        if let Some(Color::Rgb { r, g, b }) = self.selection.background_color {
            let ink = if light(r, g, b) { 0 } else { 255 };
            self.selection.foreground_color.get_or_insert(Color::Rgb {
                r: ink,
                g: ink,
                b: ink,
            });
        }
    }

    pub fn style(&self, tone: Tone) -> ContentStyle {
        let mut style = self.base;
        match tone {
            Tone::Normal | Tone::Dialog => {}
            Tone::Muted => style.attributes.set(Attribute::Dim),
            Tone::Header => match (style.background_color, style.foreground_color) {
                (
                    Some(Color::Rgb { r, g, b }),
                    Some(Color::Rgb {
                        r: fr,
                        g: fg,
                        b: fb,
                    }),
                ) => {
                    let mix =
                        |base: u8, ink: u8| ((u16::from(base) * 4 + u16::from(ink)) / 5) as u8;
                    style.background_color = Some(Color::Rgb {
                        r: mix(r, fr),
                        g: mix(g, fg),
                        b: mix(b, fb),
                    });
                }
                _ if self.link.is_some() => {
                    style.background_color = Some(Color::DarkGrey);
                    style.foreground_color = Some(Color::White);
                }
                _ => style.attributes.set(Attribute::Reverse),
            },
            Tone::Footer | Tone::DialogTitle => style.attributes.set(Attribute::Bold),
            Tone::Selected | Tone::DialogSelected => {
                if self.selection.background_color.is_some() {
                    return self.selection;
                }
                style.attributes.set(Attribute::Reverse);
            }
            Tone::Marked if self.selection.background_color.is_some() => {
                style = self.selection;
                style.attributes.set(Attribute::Bold);
            }
            Tone::Directory | Tone::Marked => {
                style.foreground_color = self.link.or(style.foreground_color);
                style.attributes.set(Attribute::Bold);
                if tone == Tone::Marked {
                    style.attributes.set(Attribute::Underlined)
                }
            }
            Tone::Error => {
                style.foreground_color = self.error.or(style.foreground_color);
                style.attributes.set(Attribute::Underlined);
            }
        }
        style
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn color(s: &str) -> Option<Color> {
        rgb(s, |v| v.parse().ok())
    }

    #[test]
    fn desktop_colors_and_portal() {
        let mut theme = Theme::default();
        theme.read_palette("[Colors:View]\nBackgroundNormal=18,20,22\nForegroundNormal=243,241,239\n[Colors:Selection]\nBackgroundNormal=42,110,168\nForegroundNormal=251,252,253");
        theme.finish("0;15");
        assert_eq!(
            theme.style(Tone::Normal).background_color,
            color("18,20,22")
        );
        assert_eq!(
            theme.style(Tone::Selected).background_color,
            color("42,110,168")
        );
        assert_eq!(
            theme.style(Tone::Selected).foreground_color,
            color("251,252,253")
        );
        assert_eq!(
            theme.style(Tone::Marked).background_color,
            color("42,110,168")
        );
        assert_eq!(
            theme.style(Tone::Header).background_color,
            color("63,64,65")
        );
        assert_eq!(portal_rgb("(<<(0.0, 0.5, 1.0)>>,)"), color("0,128,255"));
        assert_eq!(portal_rgb("(<<(-1.0, -1.0, -1.0)>>,)"), None);
    }

    #[test]
    fn monochrome_and_terminal_fallback() {
        let mut theme = Theme::default();
        assert!(
            theme
                .style(Tone::Selected)
                .attributes
                .has(Attribute::Reverse)
        );
        assert_eq!(theme.style(Tone::Error).foreground_color, None);
        theme.read_palette("[Colors:View]\nBackgroundNormal=0,0,0\nForegroundNormal=301,2,3\n[General]\nAccentColor=230,220,210");
        theme.finish("0;15");
        assert_eq!(theme.style(Tone::Normal).background_color, None);
        assert_eq!(
            theme.style(Tone::Error).foreground_color,
            Some(Color::DarkRed)
        );
        assert_eq!(
            theme.style(Tone::DialogSelected).foreground_color,
            color("0,0,0")
        );
    }
}
