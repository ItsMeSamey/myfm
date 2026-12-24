# LDU terminal frontend

The standalone `ldu` executable uses the same in-process bounded RAM usage scheduler as MyFM. It does not launch or require MyFM, Qt, or a separate indexing daemon. See the [standalone build and install instructions](../packaging/aur/ldu/README.md) for a fresh checkout of this repository. Source/behavior reference: SmallThingz/ldu commit `d8684d871d74732c719886518918d1cce617fb0e` (MIT; see `LICENSE-ldu`).

```
ldu [PATH]
ldu --threads 8 --apparent-size --no-mouse ~/Downloads
ldu /tmp -o -
ldu /tmp -o new-results.json
```

Arrow keys or hjkl navigate; Enter enters a folder, Backspace goes up (never beyond the scan root), / filters the current directory, v marks selections, d checks identities and asks before queueing permanent removal, D opens the queue, p pauses/resumes scanning, and q exits. Ctrl-C exits or cancels already-confirmed work on a subsequent interrupt. Ctrl-Z restores the terminal before suspending. A wide terminal has a directory or bounded file preview. A non-terminal stdout or stdin requires `-o`; interactive mode never writes stray terminal escapes to redirected output.

The original config path and the mouse, apparent-size, worker-count and hover confirmation timing settings are recognized. Legacy backend/batch/buffer tuning is superseded by the shared scheduler; custom color and warning-tint preferences are not yet ported. CLI overrides supported config settings.

Current migration boundaries (not claims of full upstream parity):

- Linux uses checked descriptor-relative deletion with a FIFO queue, pause/reorder/cancel, root/target identity verification and mount guards. Non-Linux file actions are metadata-only and deletion fails closed; actual non-Linux runtime remains unqualified.
- File previews are bounded text/binary/symlink/metadata; the old external archive-listing helper is not imported, and preview/advanced scroll/dialog gestures are not all identical to upstream.
- Non-directory scan roots support ncdu export and a read-only interactive size summary, not a destructive browser.
- File export publishes a new file without overwriting an existing path. Stdout export streams from the shared cached hierarchy. Settled partial scans report failure while returning the available valid export.
- Interactive frontend tests and actual packaged entry-point qualification must pass before treating this as a replacement for the original upstream application.
