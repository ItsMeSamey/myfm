//! Legacy line protocol, backed by the same incremental scanner as the GUI
//! and ldu. No second recursive walker or separate allocation accounting.
use myfm_usage::{Event, Request, Row, Session, Status};
use std::{
    collections::BTreeMap,
    io::{self, Write},
    path::Path,
    time::Duration,
};

fn emit(out: &mut impl Write, row: &Row, done: bool) -> io::Result<()> {
    write!(out, "{{\"id\":{},\"name\":", row.node)?;
    serde_json::to_writer(&mut *out, &row.name.to_string_lossy())?;
    writeln!(
        out,
        ",\"dir\":{},\"allocated\":{},\"apparent\":{},\"items\":{},\"errors\":{},\"done\":{}}}",
        row.directory, row.allocated, row.apparent, row.items, row.errors, done
    )
}
pub fn scan(root: &Path) -> io::Result<()> {
    let root = root.canonicalize()?;
    let session = Session::new()?;
    session
        .try_send(Request::Subscribe {
            view: 1,
            request: 1,
            path: root,
            cross_mounts: false,
            force: false,
        })
        .map_err(|_| io::Error::other("usage scheduler unavailable"))?;
    let mut out = io::BufWriter::new(io::stdout().lock());
    let mut rows = BTreeMap::new();
    loop {
        match session.recv_timeout(Duration::from_secs(1)) {
            Ok(Event::Begin { .. }) => rows.clear(),
            Ok(Event::Rows { rows: batch, .. }) => {
                for row in batch {
                    emit(&mut out, &row, false)?;
                    rows.insert(row.node, row);
                }
                out.flush()?;
            }
            Ok(Event::Remove { node, .. }) => {
                rows.remove(&node);
            }
            Ok(Event::State {
                status: Status::Complete,
                ..
            }) => {
                // Hardlink ownership can be reassigned while another branch
                // completes. Publish the final deduplicated totals once.
                for row in rows.values() {
                    emit(&mut out, row, true)?;
                }
                return out.flush();
            }
            Ok(Event::State {
                status: Status::Partial | Status::Error,
                message,
                ..
            }) => {
                // Keep legacy terminal records for known partial rows, but
                // preserve failure status for an incomplete scan.
                for row in rows.values() {
                    emit(&mut out, row, true)?;
                }
                out.flush()?;
                return Err(io::Error::other(
                    message.unwrap_or_else(|| "disk usage incomplete".into()),
                ));
            }
            Ok(Event::State { .. } | Event::ExportChunk { .. } | Event::ExportDone { .. }) => {}
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => {
                return Err(io::Error::other("usage scheduler disconnected"));
            }
        }
    }
}
