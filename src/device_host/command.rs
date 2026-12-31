//! Bounded, timeout-fenced subprocess adapter. These are existing local
//! platform helpers or this same executable's worker mode, not peer commands.
use super::{Result, require};
use serde_json::Value;
use std::{
    fs::File,
    io::{self, Read, Write},
    os::{fd::AsRawFd, unix::process::CommandExt},
    process::{Child, Command, ExitStatus, Stdio},
    time::{Duration, Instant},
};
const MAX_OUTPUT: usize = 8 * 1024 * 1024;
pub(super) fn core(args: &[&str]) -> Result<Command> {
    let mut cmd = Command::new("/proc/self/exe");
    cmd.arg("--core").args(args);
    Ok(cmd)
}
fn expired() -> io::Error {
    io::Error::new(io::ErrorKind::TimedOut, "local helper timed out")
}
fn finish(
    mut child: Child,
    limit: usize,
    timeout: Duration,
    input: Option<&[u8]>,
) -> Result<(ExitStatus, Vec<u8>)> {
    let deadline = Instant::now() + timeout;
    let result = (|| {
        let mut input_pipe = child.stdin.take();
        if let Some(input) = input {
            let pipe = input_pipe
                .as_mut()
                .ok_or_else(|| io::Error::other("missing input pipe"))?;
            pipe.write_all(input)?;
            pipe.flush()?;
        }
        let mut pipe = child
            .stdout
            .take()
            .ok_or_else(|| io::Error::other("missing output pipe"))?;
        let fd = pipe.as_raw_fd();
        let old = unsafe { libc::fcntl(fd, libc::F_GETFL) };
        if old < 0 || unsafe { libc::fcntl(fd, libc::F_SETFL, old | libc::O_NONBLOCK) } < 0 {
            return Err(io::Error::last_os_error().into());
        }
        let mut out = Vec::new();
        let mut buffer = [0u8; 8192];
        loop {
            let now = Instant::now();
            if now >= deadline {
                return Err(expired().into());
            }
            let remaining = (deadline - now).as_millis().min(i32::MAX as u128) as i32;
            let mut poll = libc::pollfd {
                fd,
                events: libc::POLLIN,
                revents: 0,
            };
            let n = unsafe { libc::poll(&mut poll, 1, remaining.max(1)) };
            if n < 0 {
                let error = io::Error::last_os_error();
                if error.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(error.into());
            }
            if n == 0 {
                return Err(expired().into());
            }
            match pipe.read(&mut buffer) {
                Ok(0) => break,
                Ok(n) => {
                    require(out.len() + n <= limit)?;
                    out.extend_from_slice(&buffer[..n]);
                }
                Err(e)
                    if matches!(
                        e.kind(),
                        io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted
                    ) =>
                {
                    continue;
                }
                Err(e) => return Err(e.into()),
            }
        }
        drop(pipe);
        // EOF can precede process exit. Skip pidfd_open for an already
        // reaped helper and keep the original deadline and fallback cadence.
        let mut waiter = None;
        loop {
            if let Some(status) = child.try_wait()? {
                return Ok((status, out));
            }
            if Instant::now() >= deadline {
                return Err(expired().into());
            }
            waiter.get_or_insert_with(|| crate::ChildExitWait::new(&child))
                .until_with_fallback(deadline, Duration::from_millis(5));
        }
    })();
    if result.is_err() {
        // This child owns a separate process group; drain only this exact
        // operation (including an inherited helper) on cancellation/timeout.
        let _ = unsafe { libc::kill(-(child.id() as libc::pid_t), libc::SIGKILL) };
        let _ = child.wait();
    }
    result
}
pub(super) fn capture(
    mut cmd: Command,
    seconds: u64,
    limit: usize,
    input: Option<&[u8]>,
) -> Result<Vec<u8>> {
    cmd.stdin(if input.is_some() {
        Stdio::piped()
    } else {
        Stdio::null()
    })
    .stdout(Stdio::piped())
    .stderr(Stdio::null());
    let program = cmd.get_program().to_string_lossy().into_owned();
    cmd.process_group(0);
    let (status, out) = finish(
        cmd.spawn()
            .map_err(|e| io::Error::other(format!("Start {program}: {e}")))?,
        limit,
        Duration::from_secs(seconds),
        input,
    )
    .map_err(|e| io::Error::other(format!("{program}: {e}")))?;
    if !status.success() {
        return Err(io::Error::other(format!("{program}: {status}")).into());
    }
    Ok(out)
}
pub(super) fn json(cmd: Command, seconds: u64) -> Result<Value> {
    Ok(serde_json::from_slice(&capture(
        cmd, seconds, MAX_OUTPUT, None,
    )?)?)
}
pub(super) fn capture_file(
    mut cmd: Command,
    file: &File,
    stdin: bool,
    seconds: u64,
    limit: usize,
) -> Result<Vec<u8>> {
    if stdin {
        cmd.stdin(Stdio::from(file.try_clone()?));
    } else {
        cmd.stdin(Stdio::null());
        let fd = file.as_raw_fd();
        unsafe {
            cmd.pre_exec(move || {
                let flags = libc::fcntl(fd, libc::F_GETFD);
                if flags < 0 || libc::fcntl(fd, libc::F_SETFD, flags & !libc::FD_CLOEXEC) < 0 {
                    Err(io::Error::last_os_error())
                } else {
                    Ok(())
                }
            });
        }
    }
    cmd.stdout(Stdio::piped()).stderr(Stdio::null());
    let program = cmd.get_program().to_string_lossy().into_owned();
    cmd.process_group(0);
    let (status, out) = finish(
        cmd.spawn()
            .map_err(|e| io::Error::other(format!("Start {program}: {e}")))?,
        limit,
        Duration::from_secs(seconds),
        None,
    )
    .map_err(|e| io::Error::other(format!("{program}: {e}")))?;
    if !status.success() {
        return Err(io::Error::other(format!("{program}: {status}")).into());
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn early_output_close_keeps_exit_status_and_timeout() {
        let spawn = |script: &str| {
            Command::new("/bin/sh")
                .args(["-c", script])
                .process_group(0)
                .stdout(Stdio::piped())
                .spawn()
                .unwrap()
        };
        let child = spawn("printf result; exec 1>&-; sleep 0.01; exit 7");
        let (status, bytes) = finish(child, 6, Duration::from_secs(3), None).unwrap();
        assert_eq!(bytes, b"result");
        assert_eq!(status.code(), Some(7));

        let child = spawn("exec 1>&-; exec sleep 10");
        let error = finish(child, 6, Duration::from_millis(100), None).unwrap_err();
        assert_eq!(error.downcast_ref::<io::Error>().unwrap().kind(), io::ErrorKind::TimedOut);
    }
}
