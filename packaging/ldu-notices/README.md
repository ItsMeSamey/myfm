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
