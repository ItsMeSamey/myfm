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

## Tests

Run the Python integration suites under `tests/` after building. Qt tests default to offscreen and also support a private Wayland compositor with `MYFM_TEST_PLATFORM=wayland`. Tests use isolated temporary directories; do not run destructive operations against your actual Trash or mounted storage.

Generated files in `build/`, `target/`, and `.tmp/` are ignored by Git.

## Archives and devices

Double-click a supported archive to browse it in the normal grid. Nested ZIP/tar archives are streamed through libarchive without extracting complete archives to disk. Archive viewing is read-only; extraction explicitly uses fresh private staging and does not replace an existing destination. Selected members can be opened from a temporary private copy. Compression supports ZIP, tar, gzip/xz/bzip2/zstd tar and single-file xz/gzip/bzip2. RAR/7z reading is available when libarchive supports the archive's format; encrypted archives or nested formats requiring random access may fail with a clear error. MTP access uses libmtp; downloaded previews and archives are private temporary files, never an implicit network index.

An Arch package recipe is included (`makepkg --syncdeps` only if you choose to install dependencies).

## License

Original MyFM code and artwork are licensed under the [MIT License](LICENSE).
External libraries and system-provided theme icons remain under their
respective licenses. Statically linked Rust crate notices are collected in
[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES); packages also include the exact
build toolchain’s complete compressed Rust standard library copyright notices.
