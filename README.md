# myfm

[MyFM for Android](android/) uses Kotlin, Android Views and the same Rust disk usage engine.

A Linux file manager with a Rust filesystem/search/transfer backend and a compact Qt 6 Widgets interface.

Features include asynchronous directory loading, MIME-aware Breeze icons, thumbnails, tabs, Places and devices, inline renaming, Trash, identity-checked undo, recursive disk usage, and on-demand cancellable Skim fuzzy/glob search (no resident or on-disk index). File transfers retain coreutils' metadata, sparse-file and no-overwrite support.

## Build

Requires a Rust toolchain, Qt 6 Widgets/Concurrent, `qmake6`, a C/C++ compiler, `libmtp` and `libarchive`. Standard integrations use `udisksctl`, `gio`, coreutils and `bsdtar`; FFmpeg and pdftoppm are optional for media thumbnails. The Rust dependency cache must be populated because `build.sh` builds offline.

```sh
# Use Python 3.9+ and the immutable source archive specified by ui.lock.
pin=$(python3 scripts/stage_ui.py --print-lock)
commit=${pin%% *}
digest=${pin#* }
archive="smallthingz-ui-$commit.tar.gz"
if [[ ! -f "$archive" ]]; then
  curl --disable --proto '=https' --proto-redir '=https' --fail --location \
    --connect-timeout 10 --max-time 120 --max-filesize 33554432 \
    "https://codeload.github.com/SmallThingz/ui/tar.gz/$commit" -o "$archive"
fi
printf '%s  %s\n' "$digest" "$archive" | sha256sum --check -
./build.sh
./build/myfm
```

For an offline build, use the exact archive path via `SMALLTHINGZ_UI_ARCHIVE`.
Only the canonical MyFM module is staged after full archive validation.
The cache and qmake object directory are keyed by module content, so
unrelated shared-repository changes do not rewrite or rebuild identical
MyFM frontend source. No checked-in duplicate or fallback UI is kept.

`target/release/myfm` is the only application executable. The file-system worker is `myfm --core …`; linked-device hosting is `myfm devices …`. The desktop UI is the lazily loaded `libmyfm_gui.so`. Neither native worker mode maps Qt. For explicitly isolated native QA, `./build-qa.sh` produces separate, uninstalled `build/qa/myfm` and `target/qa/myfm` artifacts; the production executable does not contain those test entrypoints.

## Devices and the Linux CLI

Open **Linked devices** in the sidebar and choose a connected device or its reviewed folder. Entering `devices:/` focuses and refreshes the existing sidebar rather than opening a separate catalog page. A connected device without reviewed shares can still show Device files; review sharing in MySync on that device for reviewed folders.

Open a remote regular file to fetch a verified private preview and launch its usual local file application. The Tasks control reports the transfer and supports cancellation. Preview changes are not uploaded to the remote file; use Copy/Paste to keep a local copy. Executable previews are not run directly.

Install MySync on Linux. MyFM uses its native typed folder connection without a separate helper executable or mounting a drive.

Select one or more regular files in a reviewed linked folder and choose **Copy** (Ctrl+C). Navigate to an existing local directory and choose **Paste** (Ctrl+V). Closing the source tab does not discard the original clipboard selection while MyFM remains open. The operation retains its original reviewed connection until completion or clipboard replacement; existing destination files are not overwritten.

```sh
myfm open devices:/
myfm list devices:/
# Use the exact returned peer and folder components, including their identity suffixes.
myfm list "devices:/<peer route>"
myfm list "devices:/<peer route>/<folder route>"
myfm stat "devices:/<peer route>/<folder route>/example.jpg"
myfm copy "devices:/<peer route>/<folder route>/example.jpg" ~/Pictures
myfm open ~/Downloads
```

The linked CLI lists current reviewed folders, reads item metadata, and copies regular files to an existing local directory. Its readable peer/folder route components carry the stable original identity; a reused display name cannot select a different device. Use the components returned by `list` (a JSON array). `stat` returns a JSON object with the name, directory flag and size when known.

Linked upload, move, Trash, restore, deletion and recursive folder copy are not available through this read route. They require a separate supported reviewed capability, not a legacy fallback. Ordinary local copy and move are unchanged. If a disconnection leaves an uncertain transfer, inspect the destination and retained recovery evidence before retrying.

Local commands go to the running MyFM window under the same Linux user and runtime directory. Linked CLI operations own their retained connection directly, so an older running window cannot handle them through a retired protocol. When no window is open, file operations run without a display and `open` launches MyFM. The Linux CLI does not start an MCP server.

### Legacy device service configuration

The following describes the separate legacy device service, not the reviewed typed linked route above. Its volume settings do not authorize a current typed share or provide a fallback for unavailable actions.

Opening MyFM with Centeral linked starts the user service and enables it at login. All devices on the account get read and write access by default to Root, Home and detected user volumes within the Linux user's permissions. Right-click a peer and choose **Device access** to override that default. Existing read-only or disabled volumes stay that way. A manual volume selection uses the filesystem UUID and root inode across restarts.

```sh
myfm devices volumes
myfm devices access read "$HOME"
myfm devices access write "$HOME/Downloads"   # when Downloads is a separate volume
myfm devices access off "$HOME"
```

Volume roots use disk labels. A separate Downloads volume still appears under Home as Downloads. Each nested volume honors its own access setting. Readable `/boot` is read-only. Linked devices can mount eligible data partitions and unmount only those mounted through this service. Linux handles disk authorization.

For unattended mounting, configure the specific data partition for user mounting on Linux. MyFM uses UDisks and keeps system volumes protected. A graphical PolicyKit agent must be running for interactive desktop authorization.

When the parent directory prevents normal deletion, MyFM offers administrator review for a single protected entry. The PC shows the exact path and requires separate confirmation for permanent removal. A folder must be empty. Linked devices can request review on the PC. The device service never runs the administrator helper.

The PC’s **Trash** lets linked devices restore or permanently delete items. The original folder must still exist and allow writes. Folders with protected contents stay hidden. Restore never replaces an existing file.

Volume browsing includes ordinary dotfiles. Links, private configuration directories and common credential files are excluded. Other files can contain personal information. Android exposes mounted shared storage once Centeral has All files access and MyFM has connected. Both devices require Centeral.

## Desktop Trash

Right-click **Trash → Trash Details** for the total size, usage per mounted volume and each item's original path. **Refresh** measures again. On an item, **Open Original Folder** and **Copy Original Location** work without restoring it. MyFM imposes no desktop size or age limit. Available space still limits each partition.

Each item stays on its source mount. MyFM uses the home Trash on that filesystem and a private freedesktop Trash on other volumes. All mounted Trash locations appear together. If a safe local Trash is unavailable, the operation stops and the original stays in place.

Disk usage tabs keep recent results in memory while MyFM runs. Returning to a folder shows its last totals while they are checked. Refresh forces a new scan.

## Standalone disk usage (`ldu`)

The same incremental, RAM-only Rust scanner powers MyFM's disk-usage tabs and the standalone terminal tool. Build it without Qt using `cargo build --locked --release -p ldu-tui --bin ldu`, or use the independent [Arch package recipe](packaging/aur/ldu/README.md). The current TUI package targets Linux.

| Input | Action |
| --- | --- |
| `g` | Cycle bars, percentages and names |
| `n` / `s` / `C` | Sort by name, size or count. Repeat to reverse |
| `v` / right-click | Select files. Extend with Shift and arrow keys |
| `/` | Filter names |
| `?` | Scroll through shortcuts |

Truecolor terminals use the KDE palette from `KDE_COLOR_SCHEME_PATH` or `kdeglobals`. If no selection color is available, LDU asks the desktop portal for the accent. Other terminals use their own palette. Set `NO_COLOR=1` for monochrome.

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

## Everyday operations

- Ctrl+C, Ctrl+X and Ctrl+V use MyFM's file clipboard, including supported archive, Trash and device selections. These actions do not launch an application chooser. Unsupported destinations or stale device selections are rejected rather than treated as local paths.
- Pasting a local copy back into its own directory creates names such as `report (copy).txt` and `report (copy 2).txt`, preserving recognized compound extensions. Existing files are never silently overwritten.
- The toolbar's **Tasks** button shows ongoing and recent file operations, progress and any errors. Where offered, Pause and Cancel take effect at a safe operation boundary; an in-progress file or device operation may need to finish first. Completed work is not automatically rolled back. Completion, failure and cancellation also send a desktop notification if the session supports it.
- Trash undo checks the exact recorded payload, metadata and original destination, and will not overwrite anything or recreate a missing original parent. Permanent Trash deletion checks the selected payload and its Trash metadata against the confirmed selection. Empty Trash deletes only its confirmed snapshot, not items arriving later. Permanent deletion and restoration keep the reviewed item and metadata in normal Trash until the payload mutation succeeds. A failed or interrupted deletion leaves surviving data in normal Trash; a failed metadata cleanup may leave ordinary .trashinfo. If the name or metadata changed, the operation reports that and leaves it untouched. Inspect before retrying. Existing private recovery directories from older builds may contain user data; do not delete them blindly.
- Local folder **Properties** progressively show apparent size, allocated space and item count using the shared disk-usage scanner. Incomplete totals are identified; mounted folders are included, symbolic links are not followed and hardlinked data is counted once. Local file Properties also allow changing the default application. Permissions and ownership are applied explicitly where permitted. Advanced Permissions exposes the exact octal mode and special bits. Changes are not recursive, affect all hardlinks sharing an inode, and the Group / ACL mask can limit access for named users/groups. Ownership changes may clear special bits. There is no automatic elevation; virtual-item properties and symlink metadata are read-only.

## Archives and devices

Double-click a supported archive to browse it in the normal grid. Nested ZIP/tar archives are streamed through libarchive without extracting complete archives to disk. Archive viewing is read-only; extraction explicitly uses fresh private staging and does not replace an existing destination. Selected members can be opened from a temporary private copy. Compression supports ZIP, tar, gzip/xz/bzip2/zstd tar and single-file xz/gzip/bzip2. RAR/7z reading is available when libarchive supports the archive's format; encrypted archives or nested formats requiring random access may fail with a clear error. MTP access uses a persistent libmtp device session. Opening a folder updates its tab immediately, shows a loading state and adds entries as they arrive; you can switch tabs while the device is busy. Known device, storage and folder names appear in the location bar instead of internal object IDs. Downloaded previews and archives are private temporary files, never an implicit network index. Files and complete directory trees can be copied from a device with Ctrl+C and pasted into a local folder, or uploaded from a local copy clipboard/drag to a writable device folder. Recursive transfers preflight each bounded tree, refuse collisions, symlinks or special local files, and publish complete downloaded folders without overwriting existing paths. Ctrl+X from a device remains limited to known-size files with explicit confirmation; the source is removed only after a checked no-clobber download and destination-identity receipt. Device directories can be created or renamed, and recursive deletion requires an exact checked folder plan and explicit confirmation of its displayed file/folder/size totals. If a multi-item operation stops, completed roots remain and the backend reports partial progress; there is no transactional rollback of MTP writes. The MTP protocol has no atomic delete-if-empty or conditional deletion primitive, so concurrent device-side changes cannot be made transactional; folder plans and identities are revalidated before checked mutations and uncertain failures stop the operation. Folder moves, device-to-device copying, and deleting local originals after uploads are not supported. Read-only storage capabilities are respected; virtual MTP clipboard and drag receipts expire with the device session and are never fictitious local file URLs.

Copy and paste between MyFM archive and local views transfers directly to the destination. For external drag-and-drop, an optional read-only, private FUSE helper can expose selected entries as ordinary local paths and decode only the requested member bytes. This is enabled only when FUSE 3 headers were present at build time and the runtime library, helper, and device are available. FUSE is not a required dependency.

The current streaming admission is deliberately conservative: top-level, unfiltered ZIP or TAR, at most 128 MiB per regular member, 512 MiB declared archive content and 64 selected regular files. Backward or distant seeks may require bounded re-decoding; there is no claim of constant-time random access or full-file CRC verification from partial reads. Nested, solid, filtered, larger or unsupported selections use the existing bounded temporary export instead; exports beyond its limits require explicit extraction. Accepted streaming leases expire after 30 minutes of inactivity and do not revoke an already-open file. There is no resident archive index or persistent archive cache.

An Arch package recipe is included (`makepkg --syncdeps` only if you choose to install dependencies).

## License

Original MyFM code and artwork are licensed under the [MIT License](LICENSE).
External libraries and system-provided theme icons remain under their
respective licenses. Statically linked Rust crate notices are collected in
[THIRD_PARTY_LICENSES](THIRD_PARTY_LICENSES); packages also include the exact
build toolchain’s complete compressed Rust standard library copyright notices.

#### Closed-pane regression

`Ctrl+Shift+T` restores the most recently closed tab in the current window. Closed tabs retain bounded in-memory navigation metadata, not listings or disk-usage results. The usual reviewed device identity checks apply on reopen; expired opaque linked-directory sessions remain explicitly unavailable rather than silently opening a different folder.

The offscreen fixture requires an explicitly uninstalled GUI module (`CONFIG+=myfm_native_qa`); run `python3 -B tests/closed_pane_qa.py --exe target/release/myfm --module build/qa/libmyfm_gui.so --root /absolute/empty/private/directory`. `tests/native_reopen_pane.py --help` describes the matching ordinary-release test using real evdev events on a private nested MyWM. It captures the fresh disk usage result after an owned file is added while the old pane is closed.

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
