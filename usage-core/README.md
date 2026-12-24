# myfm-usage

The incremental RAM-only usage scanner extracted from MyFM. The Qt frontend's line-oriented JSON interface and `ldu`'s typed in-process `Session` share the same scheduling, compact arena, deduplication, directory identity, cancellation and accounting code. Multiple views in one session share scans and cached subtrees. No persistent index is maintained.

Linux uses descriptor-relative `openat2` and `/proc/self/fd` with an `eventfd` notifier. A non-Linux Unix source backend uses anchored `openat`, descriptor-owned directory iteration, no-follow `statat`, and a nonblocking socketpair wake. This portable backend is not yet tested on macOS/FreeBSD, and the TUI/file-operations package currently targets Linux. The original SmallThingz/ldu project (d8684d871d74732c719886518918d1cce617fb0e) informed the consolidation; its original portable implementations and history are preserved separately.
