# LDU attribution and distribution provenance

The standalone terminal disk-usage program retains the earlier LDU project's
MIT attribution. Source reference: `SmallThingz/ldu`, commit
`d8684d871d74732c719886518918d1cce617fb0e`. See LICENSE-LDU for the original
copyright notice, in addition to this repository's LICENSE.

The files in upstream-distribution preserve the earlier release asset URLs,
versions and hashes from that commit. They are historical references, not
active Homebrew/Nix install recipes. The previous releases used different
source, toolchain and packaging. None of their binaries, checksums, signatures
or Rust 1.99.0 runtime notice bundle represent this new implementation.
A new source formula or flake must use the merged repository and separately
validate its target platform, dependency graph, license notices and executable.

The restored terminal input patches are carried in `vendor/crossterm` and
`vendor/filedescriptor` from the same LDU source reference. Both upstream MIT
license texts are retained beside their source and included in the selected
standalone package's compressed third-party notice catalog. These paths are
part of this checkout; the build does not obtain them from the prior LDU
repository or a migration backup.
