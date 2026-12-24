# myfm

A Linux file manager with a Rust filesystem/search/transfer backend and a compact Qt 6 Widgets interface.

Features include asynchronous directory loading, MIME-aware Breeze icons, thumbnails, tabs, Places and devices, inline renaming, Trash, identity-checked undo, recursive disk usage, and on-demand cancellable Skim fuzzy/glob search (no resident or on-disk index). File transfers retain coreutils' metadata, sparse-file and no-overwrite support.

## Build

Requires a Rust toolchain, Qt 6 Widgets/Concurrent, `qmake6`, a C/C++ compiler, `libmtp` and `libarchive`. Standard integrations use `udisksctl`, `gio`, coreutils and `bsdtar`; FFmpeg and pdftoppm are optional for media thumbnails. The Rust dependency cache must be populated because `build.sh` builds offline.

```sh
./build.sh
./build/myfm
```

`target/release/myfm-core` is the Rust worker used by the Qt executable.

## Standalone disk usage (`ldu`)

The same incremental, RAM-only Rust scanner powers MyFM's disk-usage tabs and the standalone terminal tool. Build it without Qt using `cargo build --locked --release -p ldu-tui --bin ldu`, or use the independent [Arch package recipe](packaging/aur/ldu/README.md). The current TUI package targets Linux.


## Tests

Run the Python integration suites under `tests/` after building. Qt tests default to offscreen and also support a private Wayland compositor with `MYFM_TEST_PLATFORM=wayland`. Tests use isolated temporary directories; do not run destructive operations against your actual Trash or mounted storage.

Generated files in `build/`, `target/`, and `.tmp/` are ignored by Git.

The optional archive stream test requires an existing usable FUSE installation and a private mount namespace. It is not part of ordinary package checks. To run it with existing permissions:

```sh
MYFM_TEST_STREAM_MOUNT=1 MYFM_TEST_PARENT_MNT_NS="$(readlink /proc/self/ns/mnt)" \
  MYFM_TEST_PARENT_PID_NS="$(readlink /proc/self/ns/pid)" \
  unshare --user --map-root-user --mount --propagation private --pid --fork --kill-child -- python tests/archive_stream_mount.py
```

If the isolated namespace or FUSE device is unavailable, leave this test disabled; no additional privileges or live desktop mounts are required for ordinary tests.
For the actual Qt drag-and-drop handoff, use the same private namespace command with `tests/native_external_drag.py`, setting `MYFM_TEST_STREAM_GUI=1` and `MYFM_TEST_XVFB` to an existing isolated Xvfb executable. The receiving process opens the selected archive paths after accepting the drag; the fixture explicitly retires only its own synthetic mount afterward.

## Archives and devices

Double-click a supported archive to browse it in the normal grid. Nested ZIP/tar archives are streamed through libarchive without extracting complete archives to disk. Archive viewing is read-only; extraction explicitly uses fresh private staging and does not replace an existing destination. Selected members can be opened from a temporary private copy. Compression supports ZIP, tar, gzip/xz/bzip2/zstd tar and single-file xz/gzip/bzip2. RAR/7z reading is available when libarchive supports the archive's format; encrypted archives or nested formats requiring random access may fail with a clear error. MTP access uses a persistent libmtp device session; downloaded previews and archives are private temporary files, never an implicit network index. Files and complete directory trees can be copied from a device with Ctrl+C and pasted into a local folder, or uploaded from a local copy clipboard/drag to a writable device folder. Recursive transfers preflight each bounded tree, refuse collisions, symlinks or special local files, and publish complete downloaded folders without overwriting existing paths. Ctrl+X from a device remains limited to known-size files with explicit confirmation; the source is removed only after a checked no-clobber download and destination-identity receipt. Device directories can be created or renamed, and recursive deletion requires an exact checked folder plan and explicit confirmation of its displayed file/folder/size totals. If a multi-item operation stops, completed roots remain and the backend reports partial progress; there is no transactional rollback of MTP writes. The MTP protocol has no atomic delete-if-empty or conditional deletion primitive, so concurrent device-side changes cannot be made transactional; folder plans and identities are revalidated before checked mutations and uncertain failures stop the operation. Folder moves, device-to-device copying, and deleting local originals after uploads are not supported. Read-only storage capabilities are respected; virtual MTP clipboard and drag receipts expire with the device session and are never fictitious local file URLs.

Copy and paste between MyFM archive and local views transfers directly to the destination. For external drag-and-drop, an optional read-only, private FUSE helper can expose selected entries as ordinary local paths and decode only the requested member bytes. This is enabled only when FUSE 3 headers were present at build time and the runtime library, helper, and device are available. FUSE is not a required dependency.

The current streaming admission is deliberately conservative: top-level, unfiltered ZIP or TAR, at most 128 MiB per regular member, 512 MiB declared archive content and 64 selected regular files. Backward or distant seeks may require bounded re-decoding; there is no claim of constant-time random access or full-file CRC verification from partial reads. Nested, solid, filtered, larger or unsupported selections use the existing bounded temporary export instead; exports beyond its limits require explicit extraction. Accepted streaming leases expire after 30 minutes of inactivity and do not revoke an already-open file. There is no resident archive index or persistent archive cache.

An Arch package recipe is included (`makepkg --syncdeps` only if you choose to install dependencies).

## License

Original MyFM code and artwork are licensed under the [MIT License](LICENSE).
External libraries and system-provided theme icons remain under their
respective licenses. Statically linked Rust crate notices are collected in
[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES); packages also include the exact
build toolchain’s complete compressed Rust standard library copyright notices.
