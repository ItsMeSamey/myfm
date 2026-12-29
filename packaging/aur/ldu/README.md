# Standalone LDU Arch package

On Arch Linux x86_64, install the normal package-building prerequisites
(`base-devel`, `git`, `rust`, `python` and `gzip`). The Rust compiler must be
1.99 or newer. No Qt, MyFM installation or checkout of the former LDU
repository is required.

```sh
git clone https://github.com/ItsMeSamey/myfm.git
cd myfm
# Populate the locked Rust dependency cache; the package builds offline.
cargo fetch --locked --manifest-path ldu-tui/Cargo.toml
# Build, run package checks, and install the resulting pacman package.
(cd packaging/aur/ldu && makepkg --install)
ldu --help
```

Use `makepkg` without `--install` to build the package without installing it.

The recipe produces `itsmesamey.ldu-0.1.0-1-x86_64.pkg.tar.zst`, with
`/usr/bin/ldu` and the applicable licenses. It installs independently of
`itsmesamey.myfm`; it neither builds Qt nor depends on a MyFM installation.
Build targets are private by default. A controlled checkout build may explicitly supply `CARGO_TARGET_DIR` to reuse its own compatible Rust artifacts without any dependency on the other installed package. The conflict declarations prevent
the old `ldu` or `ldu-bin` package from owning the same executable path; no
automatic replacement or repository deletion is implied.

To build only the terminal executable from source, from the checkout root
(no Qt toolchain):

```sh
cargo build --locked --release -p ldu-tui --bin ldu
./target/release/ldu
```

For a local user-only installation instead of a pacman package:
`install -Dm755 target/release/ldu "$HOME/.local/bin/ldu"` (ensure that
directory is in your PATH).

The MyFM recipe at the repository root remains independent: it selects only
its own Rust core and Qt UI model and does not install `ldu`.

This is a checkout-local Arch recipe. A standalone AUR submission still needs
a pinned merged-repository archive or release tag and source checksums before
publication. The former Homebrew tap, Nix flake install command, and
download-and-run legacy installer are retired for this implementation. Do
not use the old repositories or release binaries to install this version.
Historical Homebrew and Nix recipes in
`packaging/ldu-notices/upstream-distribution/` are references only. The new
implementation's package supports Linux x86_64; other platforms have not
been qualified.

## Private local packages

For personal use only, keep the private package output separate from
distributable builds. Set an explicit durable notice store outside package
and temporary build directories:

```sh
MY_LOCAL_PACKAGE=1 MY_LOCAL_NOTICE_DIR=/absolute/durable/notice-store \
  PKGDEST=/absolute/private-package-output makepkg --force
```

The private profile omits the owner's original MIT license copy from the
installed package. With an explicit notice store, exact dependency notice
bytes are kept as content-addressed gzip objects and indexed JSON records
under that store, instead of being copied into each private package. With
no store configured, required dependency notices remain in the package.
Python is required for the external-record option. Do not redistribute
private-profile packages. Ordinary builds retain all license files and
notices; source licenses and original attribution are unchanged.
