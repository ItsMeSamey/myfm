# myfm-usage

The incremental RAM-only usage scanner extracted from MyFM. The Qt frontend's line-oriented JSON interface and `ldu`'s typed in-process `Session` share the same scheduling, compact arena, deduplication, directory identity, cancellation and accounting code. Multiple views in one session share scans and cached subtrees. No persistent index is maintained.

The scanner currently uses Linux descriptor-relative `openat2` and `/proc/self/fd`; the in-process notifier uses `eventfd`. Other platforms must provide equally safe descriptor-relative implementations before support can be claimed. The original SmallThingz/ldu project (d8684d871d74732c719886518918d1cce617fb0e) informed the consolidation; its original portable implementations and history are preserved separately.
