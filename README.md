# myfm

A Linux file manager with a Rust filesystem/search/transfer backend and a compact Qt 6 Widgets interface.

Features include asynchronous directory loading, MIME-aware Breeze icons, thumbnails, tabs, Places and devices, inline renaming, Trash, identity-checked undo, recursive disk usage, and indexed Skim fuzzy/glob search. File transfers retain coreutils' metadata, sparse-file and no-overwrite support.

## Build

Requires a Rust toolchain, Qt 6 Widgets/Concurrent, `qmake6`, a C/C++ compiler, and `libmtp`. Optional integrations use `udisksctl`, `gio`, `ffmpeg`, `pdftoppm`, and `bsdtar`. The Rust dependency cache must be populated because `build.sh` builds offline.

```sh
./build.sh
./build/myfm
```

`target/release/myfm-core` is the Rust worker used by the Qt executable.

## Tests

Run the Python integration suites under `tests/` after building. Native Qt tests require an available Wayland display. Tests use isolated temporary directories; do not run destructive operations against your actual Trash or mounted storage.

Generated files in `build/`, `target/`, and `.tmp/` are ignored by Git.
