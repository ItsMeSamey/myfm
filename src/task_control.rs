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
type Shared = Arc<(Mutex<Command>, Condvar)>;

pub struct Control(Shared);

fn apply(shared: &Shared, command: Command) {
    let (lock, changed) = &**shared;
    let mut state = lock.lock().unwrap();
    // Cancellation is irreversible; a late resume cannot revive it.
    if *state != Command::Cancel {
        *state = command;
        changed.notify_one();
    }
}

impl Control {
    pub fn start() -> Self {
        let shared = Arc::new((Mutex::new(Command::Run), Condvar::new()));
        let worker = shared.clone();
        std::thread::spawn(move || {
            for line in io::stdin().lock().lines() {
                let Ok(line) = line else { break };
                match line.as_str() {
                    "pause" => apply(&worker, Command::Pause),
                    "resume" => apply(&worker, Command::Run),
                    "cancel" => {
                        apply(&worker, Command::Cancel);
                        println!("task-command cancel");
                        let _ = io::stdout().flush();
                        return;
                    }
                    _ => continue,
                }
                println!("task-command {line}");
                let _ = io::stdout().flush();
            }
            // Owner lost: stop before starting another item.
            apply(&worker, Command::Cancel);
        });
        Self(shared)
    }

    pub fn boundary(&self) -> bool {
        self.boundary_with(|state| {
            println!("task-state {state}");
            let _ = io::stdout().flush();
        })
    }

    fn boundary_with(&self, mut report: impl FnMut(&str)) -> bool {
        let (lock, changed) = &*self.0;
        let mut state = lock.lock().unwrap();
        let paused = *state == Command::Pause;
        if paused {
            report("paused");
            while *state == Command::Pause {
                state = changed.wait(state).unwrap();
            }
        }
        if *state == Command::Cancel {
            report("cancelled");
            false
        } else {
            if paused {
                report("running");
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

    #[test]
    fn waits_until_resume_or_irreversible_cancel() {
        let shared = Arc::new((Mutex::new(Command::Pause), Condvar::new()));
        let control = Control(shared.clone());
        let (tx, rx) = mpsc::channel();
        let worker = std::thread::spawn(move || {
            control.boundary_with(|state| tx.send(state.to_owned()).unwrap())
        });
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)).unwrap(), "paused");
        assert!(rx.try_recv().is_err());
        apply(&shared, Command::Run);
        assert_eq!(rx.recv_timeout(Duration::from_secs(2)).unwrap(), "running");
        assert!(worker.join().unwrap());
        apply(&shared, Command::Cancel);
        apply(&shared, Command::Run);
        assert!(!Control(shared).boundary_with(|state| assert_eq!(state, "cancelled")));
    }
}
