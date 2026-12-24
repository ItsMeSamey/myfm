# Standalone LDU Arch package

From the root of the merged MyFM checkout:

```sh
# Once on a connected build machine, if the locked Rust crates are not cached:
cargo fetch --locked --manifest-path ldu-tui/Cargo.toml
cd packaging/aur/ldu
makepkg
```

The recipe produces `itsmesamey.ldu-0.1.0-1-x86_64.pkg.tar.zst`, with
`/usr/bin/ldu` and the applicable licenses. It installs independently of
`itsmesamey.myfm`; it neither builds Qt nor depends on a MyFM installation.
Build targets are private by default. A controlled checkout build may explicitly supply `CARGO_TARGET_DIR` to reuse its own compatible Rust artifacts without any dependency on the other installed package. The conflict declarations prevent
the old `ldu` or `ldu-bin` package from owning the same executable path; no
automatic replacement or repository deletion is implied.

To build only the terminal executable from source (no Qt toolchain):

```sh
cargo build --locked --release -p ldu-tui --bin ldu
./target/release/ldu
```

The MyFM recipe at the repository root remains independent: it selects only
its own Rust core and Qt UI model and does not install `ldu`.

This is a checkout-local Arch recipe. A standalone AUR submission still needs
a pinned merged-repository archive or release tag and source checksums before
publication. Historical Homebrew and Nix recipes can be found in
`packaging/ldu-notices/upstream-distribution/`; their old release artifacts
do not verify the new implementation.
