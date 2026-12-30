//! Exact bounded decoders on the pre-opened authorized file descriptor.
use super::{Result, command, hash, hex, require};
use sha2::{Digest, Sha256};
use std::{
    fs::{File, Metadata},
    io::{self, Read},
    os::{fd::AsRawFd, unix::fs::MetadataExt},
    path::Path,
    process::Command,
};
const MAX: usize = 96 * 1024;
fn extension(name: &str) -> String {
    Path::new(name)
        .extension()
        .and_then(|e| e.to_str())
        .unwrap_or("")
        .to_ascii_lowercase()
}
fn video(ext: &str) -> Option<&'static str> {
    match ext {
        "mp4" | "mov" => Some("mov"),
        "mkv" | "webm" => Some("matroska"),
        "avi" => Some("avi"),
        _ => None,
    }
}
fn executable(path: &str) -> bool {
    std::ffi::CString::new(path).is_ok_and(|p| unsafe { libc::access(p.as_ptr(), libc::X_OK) } == 0)
}
// Decoder presence is only a listing hint. One fresh, lazy snapshot
// per list avoids an access() syscall for every video/PDF row, while an
// actual thumbnail request independently checks today's decoder.
#[derive(Default)]
pub(super) struct Availability {
    video: Option<bool>,
    pdf: Option<bool>,
    #[cfg(test)]
    pub(super) probe: Option<std::sync::Arc<dyn Fn(&str) -> bool + Send + Sync>>,
}
impl Availability {
    fn executable(&self, path: &str) -> bool {
        #[cfg(test)]
        if let Some(probe) = &self.probe {
            return probe(path);
        }
        executable(path)
    }
    pub(super) fn supported(&mut self, name: &str) -> bool {
        let ext = extension(name);
        if matches!(
            ext.as_str(),
            "png" | "jpg" | "jpeg" | "webp" | "gif" | "bmp" | "avif" | "tiff" | "tif"
        ) {
            return true;
        }
        if video(&ext).is_some() {
            if let Some(present) = self.video {
                return present;
            }
            let present = self.executable("/usr/bin/ffmpeg");
            self.video = Some(present);
            return present;
        }
        if ext == "pdf" {
            if let Some(present) = self.pdf {
                return present;
            }
            let present = self.executable("/usr/bin/pdftoppm");
            self.pdf = Some(present);
            return present;
        }
        false
    }
}
pub(super) fn supported(name: &str) -> bool {
    Availability::default().supported(name)
}
pub(super) fn version(m: &Metadata) -> String {
    let ns = |s: i64, n: i64| s as i128 * 1_000_000_000 + n as i128;
    hash(format!(
        "[{},{},{},{},{}]",
        m.dev(),
        m.ino(),
        m.size(),
        ns(m.mtime(), m.mtime_nsec()),
        ns(m.ctime(), m.ctime_nsec())
    ))
}
pub(super) fn thumbnail(
    file: &File,
    info: &Metadata,
    name: &str,
    expected: &str,
) -> Result<Vec<u8>> {
    require(supported(name) && version(info) == expected)?;
    let ext = extension(name);
    let data = if let Some(format) = video(&ext) {
        let mut cmd = Command::new("/usr/bin/ffmpeg");
        cmd.args([
            "-v",
            "error",
            "-nostdin",
            "-threads",
            "1",
            "-filter_threads",
            "1",
            "-max_alloc",
            "67108864",
            "-protocol_whitelist",
            "fd",
            "-fd",
        ])
        .arg(file.as_raw_fd().to_string())
        .args(["-f", format]);
        if format == "mov" {
            cmd.args(["-enable_drefs", "0", "-use_absolute_path", "0"]);
        }
        cmd.args([
            "-max_pixels",
            "16000000",
            "-i",
            "fd:",
            "-map",
            "0:v:0",
            "-frames:v",
            "1",
            "-vf",
            "scale=128:128:force_original_aspect_ratio=decrease",
            "-map_metadata",
            "-1",
            "-f",
            "image2pipe",
            "-vcodec",
            "png",
            "pipe:1",
        ]);
        command::capture_file(cmd, file, false, 4, MAX)?
    } else if ext == "pdf" {
        let mut cmd = Command::new("/usr/bin/pdftoppm");
        cmd.args([
            "-f",
            "1",
            "-l",
            "1",
            "-scale-to",
            "128",
            "-singlefile",
            "-png",
            "-",
        ]);
        command::capture_file(cmd, file, true, 4, MAX)?
    } else {
        let mut cmd = Command::new("/proc/self/exe");
        cmd.arg("--host-thumbnail")
            .arg(file.as_raw_fd().to_string());
        command::capture_file(cmd, file, false, 4, MAX)?
    };
    require(
        data.len() >= 33
            && data.len() <= MAX
            && data.starts_with(b"\x89PNG\r\n\x1a\n")
            && data.get(8..16) == Some(b"\x00\x00\x00\rIHDR")
            && [16, 20].into_iter().all(|i| {
                (1..=128).contains(&u32::from_be_bytes(data[i..i + 4].try_into().unwrap()))
            }),
    )?;
    require(version(&file.metadata()?) == expected)?;
    Ok(data)
}
pub(super) fn digest(file: &File, size: u64) -> Result<String> {
    let mut cmd = Command::new("/proc/self/exe");
    cmd.arg("--devices-digest-worker").arg(size.to_string());
    let raw = command::capture_file(cmd, file, true, 8, 65)?;
    let text = std::str::from_utf8(&raw)?
        .strip_suffix('\n')
        .ok_or_else(super::denied)?;
    require(super::hex64(text))?;
    Ok(text.to_owned())
}
pub(super) fn digest_worker(size: u64) -> Result<()> {
    require(size <= super::DIGEST_MAX)?;
    let mut bytes = [0; 131072];
    let mut left = size;
    let mut digest = Sha256::new();
    let mut input = io::stdin().lock();
    while left > 0 {
        let wanted = left.min(bytes.len() as u64) as usize;
        input.read_exact(&mut bytes[..wanted])?;
        digest.update(&bytes[..wanted]);
        left -= wanted as u64;
    }
    require(input.read(&mut bytes[..1])? == 0)?;
    println!("{}", hex(&digest.finalize()));
    Ok(())
}
