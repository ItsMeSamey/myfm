# MyFM for Android

Android 9 or later, ARM64. The Android and desktop apps share the Rust scanner in [usage-core](../usage-core). The Android UI uses native Views with motion, grain, pane counters and icons from [SmallThingz UI](https://github.com/SmallThingz/ui/tree/08eb12404aed55163e2a701fbfcaa4fa16d588fa). The `:native-ui` submodule supplies Reverb’s palette, toolbar controls, row indication, transitions and launcher plate. Android selects the light or AMOLED host theme.

| Gesture | Action |
| --- | --- |
| Pinch in, spread or tap the pane counter | Return to Home |
| Spread in overview or tap a preview | Return to files |
| Swipe sideways | Switch panes and wrap at either end |
| Drag up during a swipe | Skip another pane every 56 dp |
| Tap the path | Change location or access mode |
| Tap search | Replace the header with a filter. Close to clear it. |
| Tap ⋮ | Open Settings, create, scan, sort, paste or replay **How to use** |
| Hold a file | File actions |

Home shows the saved panes in one horizontal strip. Tap a preview to open it. Tap the storage gauge for the full size view. Tap Apps to see installed packages ranked by size. Swipe up on a pane to close it. Folder sizes reflect the files MyFM can read.

First launch offers file and usage access separately before showing gesture hints over the live interface. Replay the hints from ⋮ → How to use.

Choose **⋮ → Settings** from Home or a folder to control hidden files, thumbnails, Android permissions and connected apps. Enable Shizuku or root there for the current session. Tap the folder path and choose the connected file system under Locations. Turning access off locks its panes without changing the saved path or revoking system grants.

Each pane saves its location, sort order, filter and first visible row. Elevated panes require reconnection after restart. The system grants file access, usage access and package installation separately. Shizuku and root support browsing and reading. Elevated previews use up to 256 MiB of private cache.

## Build on Linux x86-64

Install JDK 21, Android SDK 37.0, Build Tools 37.0.0, NDK 27.2.12479018 and stable Rust. Set `ANDROID_HOME` to the SDK directory.

```sh
git submodule update --init native-ui
./sync-control.sh
rustup target add aarch64-linux-android
cargo test --locked --manifest-path native/Cargo.toml
./gradlew :app:testDebugUnitTest :app:lintRelease :app:assembleRelease
```

Release APKs are unsigned. Keep distribution keys outside the repository. Use `./gradlew assembleDebug` for a local installable debug build.

## Coverage

- The scanner reports apparent bytes, including directories. App totals include code and data. Android already includes cache in data.
- Create ZIP, 7z, TAR, TAR.GZ, TAR.XZ and TAR.ZST. Browse up to 5,000 archive names. Extraction uses libarchive. Password and codec support depend on libarchive. Extraction rejects links and traversal, reserves 64 MiB of free space and caps entries at 250,000.
- Android's package installer handles APKs and compatible split sets in APKS, APKM and XAPK. Variant selection covers universal APKs and common ABI names. OBB deployment, full bundletool targeting and arbitrary multipart archive sets remain unsupported.
- Native previews cover images, audio, video, PDFs and text up to 256 KiB. Other types open through installed viewers.

Before distribution, test storage grants, root and Shizuku, archive codecs, package confirmation, media playback and gesture performance on phones. Review store eligibility for broad file and package visibility permissions.

## Device tests

Run `./gradlew :app:connectedDebugAndroidTest` on an unlocked ARM64 test phone. Leave MyFM in the foreground. The gesture test uses Android input injection, saves and restores the browser preferences and reports frame times. App size verification requires Usage access. Other storage tests use disposable fixtures inside the app cache.

## Linked devices

1. Link both devices in Centeral. Use **Home → Locations → Share folders** to open MySync and approve a folder. Moves require permission to delete at the source and write at the destination.
2. Choose **Mount device** and select a device in Android’s MySync picker. Mounted devices appear on Home under Locations and in the path menu. **Unmount** releases the Android grant. It does not revoke a share on the host.
3. Long-press an item, choose **Copy** or **Move**, switch panes, and select **Paste**. Android streams in 256 KiB blocks, checks the destination against the source digest, then rechecks each source before deleting it. Keep the app running until the operation finishes. After an interruption, check both sides before retrying.

MySync needs Android 14+, a matching Centeral signature and variant, and device tree grant support. MySync 7b85f6f needs the companion device grants patch. Older providers can use **Copy from device** and **Send to device** for individual files. Centeral retains account identity and enforces the host’s share permissions. MyFM never uses root or Shizuku to access a provider.

## Control MCP on Android

The build script checks out the Control Android provider SDK at dfe3dec. Access to SmallThingz/control is required for a fresh checkout. Enable MyFM in Control and approve the displayed scope. Review and revoke clients in **Settings → Connected apps**.

| Tool | Arguments |
| --- | --- |
| `list_mounts` | None. Returns Download and persisted mounts |
| `list_files` | `mount`, relative `path`, `offset` starting at 0. Empty path lists the root |
| `transfer` | Unique `request_id`, `source_mount`, `source_path`, `destination_mount`, `destination_path` (existing folder), `move` (boolean) |
| `status` | Same `request_id` as the transfer |

Use different mounts for the two ends. Transfer admission returns a receipt. Poll status for completion and reuse the same ID only for the same request. A process restart marks unfinished work interrupted. Revocation stops further admitted operations. Already copied data can remain.

## Icons and previews

The app includes selected Pictogrammers Material Design Icons from @mdi/svg 7.4.47 under Apache 2.0. The SVG paths are converted to Android vectors. The app applies theme colors at runtime. See app/src/main/resources/META-INF for notices.

Android APIs decode local images, video frames, app and APK icons, PDF first pages, text snippets and embedded Office and ODF previews. Remote thumbnails require provider support. Two background workers share requests and a 6 MiB bitmap cache.
