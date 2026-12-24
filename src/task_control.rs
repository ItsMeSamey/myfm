//! Commands from the owning GUI, consumed only at safe item boundaries.
//! Cancellation never terminates a partly completed coreutils move/delete.
use std::{
    io::{self, BufRead, Write},
    sync::{Arc, Condvar, Mutex},
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Command {
    Run,
    Pause,
    Cancel,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct State {
    command: Command,
    epoch: u64,
}

impl State {
    fn advance(&mut self, command: Command, epoch: u64) -> bool {
        // Cancellation is irreversible; an old or repeated command cannot
        // supersede a newer intent, even if that intent has not been observed
        // by the worker at an item boundary yet.
        if self.command == Command::Cancel || epoch <= self.epoch {
            return false;
        }
        *self = Self { command, epoch };
        true
    }
}

type Shared = Arc<(Mutex<State>, Condvar)>;

pub struct Control(Shared);

fn parse(line: &str) -> Option<(Command, u64)> {
    let (command, raw_epoch) = line.split_once(' ')?;
    let command = match command {
        "pause" => Command::Pause,
        "resume" => Command::Run,
        "cancel" => Command::Cancel,
        _ => return None,
    };
    if raw_epoch.starts_with('0') || !raw_epoch.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let epoch = raw_epoch.parse().ok()?;
    Some((command, epoch))
}

fn apply(shared: &Shared, command: Command, epoch: u64) -> bool {
    let (lock, changed) = &**shared;
    let accepted = lock.lock().unwrap().advance(command, epoch);
    if accepted {
        changed.notify_one();
    }
    accepted
}

fn owner_lost(shared: &Shared) {
    let (lock, changed) = &**shared;
    // EOF is not a new GUI command. Retain the last admitted epoch, including
    // zero before any commands, so the boundary reports the actual stop.
    lock.lock().unwrap().command = Command::Cancel;
    changed.notify_one();
}

impl Control {
    pub fn start() -> Self {
        let shared = Arc::new((
            Mutex::new(State { command: Command::Run, epoch: 0 }),
            Condvar::new(),
        ));
        let worker = shared.clone();
        std::thread::spawn(move || {
            for line in io::stdin().lock().lines() {
                let Ok(line) = line else { break };
                let Some((command, epoch)) = parse(&line) else { continue };
                if !apply(&worker, command, epoch) {
                    continue;
                }
                println!("task-command {line}");
                let _ = io::stdout().flush();
                if command == Command::Cancel {
                    return;
                }
            }
            // Owner lost: stop before starting another item.
            owner_lost(&worker);
        });
        Self(shared)
    }

    pub fn boundary(&self) -> bool {
        self.boundary_with(|state, epoch| {
            println!("task-state {state} {epoch}");
            let _ = io::stdout().flush();
        })
    }

    fn boundary_with(&self, mut report: impl FnMut(&str, u64)) -> bool {
        let (lock, changed) = &*self.0;
        let mut state = lock.lock().unwrap();
        let mut reported_pause = None;
        while state.command == Command::Pause {
            // Resume followed by a newer Pause can coalesce while the
            // worker is asleep. Acknowledge the newer pause exactly once,
            // without starting an item or falsely reporting a resume.
            if reported_pause != Some(state.epoch) {
                report("paused", state.epoch);
                reported_pause = Some(state.epoch);
            }
            state = changed.wait(state).unwrap();
        }
        if state.command == Command::Cancel {
            report("cancelled", state.epoch);
            false
        } else {
            if reported_pause.is_some() {
                report("running", state.epoch);
            }
            true
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::mpsc;
    use std::time::Duration;

    fn paused() -> Shared {
        Arc::new((Mutex::new(State { command: Command::Pause, epoch: 1 }), Condvar::new()))
    }

    #[test]
    fn waits_until_resume_or_irreversible_cancel() {
        let shared = paused();
        let control = Control(shared.clone());
        let (tx, rx) = mpsc::channel();
        let worker = std::thread::spawn(move || {
            control.boundary_with(|state, epoch| tx.send((state.to_owned(), epoch)).unwrap())
        });
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)).unwrap(), ("paused".to_owned(), 1));
        assert!(rx.try_recv().is_err());
        assert!(apply(&shared, Command::Run, 2));
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)).unwrap(), ("running".to_owned(), 2));
        assert!(worker.join().unwrap());
        assert!(apply(&shared, Command::Cancel, 3));
        assert!(!apply(&shared, Command::Run, 4));
        assert!(!Control(shared).boundary_with(|state, epoch| assert_eq!((state, epoch), ("cancelled", 3))));
    }

    #[test]
    fn coalesced_resume_and_pause_acknowledge_latest_epoch_without_running() {
        let shared = paused();
        let control = Control(shared.clone());
        let (tx, rx) = mpsc::channel();
        let worker = std::thread::spawn(move || {
            control.boundary_with(|state, epoch| tx.send((state.to_owned(), epoch)).unwrap())
        });
        let next = || rx.recv_timeout(Duration::from_secs(2)).unwrap();
        assert_eq!(next(), ("paused".to_owned(), 1));
        {
            // Hold the same lock used by the command reader and waiter.
            // The waiter cannot observe Resume2 before Pause3; no sleep or
            // scheduler timing assumption is involved.
            let mut state = shared.0.lock().unwrap();
            assert!(state.advance(Command::Run, 2));
            assert!(state.advance(Command::Pause, 3));
            assert!(!state.advance(Command::Run, 2));
        }
        shared.1.notify_one();
        assert_eq!(next(), ("paused".to_owned(), 3));
        assert!(!apply(&shared, Command::Run, 3));
        assert!(apply(&shared, Command::Run, 4));
        assert_eq!(next(), ("running".to_owned(), 4));
        assert!(worker.join().unwrap());
    }

    #[test]
    fn strict_epoch_and_owner_disconnect() {
        assert_eq!(parse("pause 1"), Some((Command::Pause, 1)));
        for bad in ["pause", "pause 0", "pause 01", "pause +1", "pause 1 ", "pause  1", "pause 18446744073709551616", "other 1"] {
            assert_eq!(parse(bad), None, "{bad}");
        }
        let shared = paused();
        owner_lost(&shared);
        assert!(!apply(&shared, Command::Run, 2));
        assert!(!Control(shared).boundary_with(|state, epoch| assert_eq!((state, epoch), ("cancelled", 1))));
    }
}
