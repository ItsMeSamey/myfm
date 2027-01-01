# MyFM for Android

Android 9 or later, ARM64. The Android and desktop apps share the Rust scanner in [usage-core](../usage-core). The Android UI uses native Views with motion, grain, pane counters and icons from [SmallThingz UI](https://github.com/SmallThingz/ui/tree/3f3cd702de58c3264836c49875b83516ebc039df). The `:native-ui` submodule supplies Reverb’s palette, toolbar controls, row indication, transitions and launcher plate; the consumer selects the `reverb` adapter only. Android selects the light or AMOLED host theme.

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

Choose **⋮ → Settings** from Home or a folder to control hidden files, thumbnails, Android permissions and connected apps. Enable Shizuku or root there for the current session. Root appears in Locations when connected. Go to path uses Shizuku outside internal storage when Shizuku is enabled and root is off. Turning access off locks its panes without changing the saved path or revoking system grants.

Each pane saves its location, sort order, filter and first visible row. Elevated panes require reconnection after restart. The system grants file access, usage access and package installation separately. Shizuku and root support browsing and reading. Elevated previews use up to 256 MiB of private cache.

**Scan sizes** keeps recent local folder totals in memory across panes and Back. **Refresh** measures again. The results disappear when the process exits.

## Build on Linux x86-64

Install JDK 21, Android SDK 37.0, Build Tools 37.0.0, NDK 27.2.12479018 and stable Rust. Set `ANDROID_HOME` to the SDK directory.

```sh
git submodule update --init native-ui
./sync-control.sh
rustup target add aarch64-linux-android
cargo test --locked --manifest-path native/Cargo.toml
./gradlew :app:testDebugUnitTest :app:lintRelease :app:assembleRelease
```

Use `./gradlew assembleDebug` for a local installable debug build.

## Coverage

- The scanner reports apparent bytes, including directories. App totals include code and data. Android already includes cache in data.
- Create ZIP, 7z, TAR, TAR.GZ, TAR.XZ and TAR.ZST. Tap a local archive to browse its folders in the current pane. Search, sort, open nested archives, preview files or copy a selection out. Hold the archive for extraction or installation. Browsing is read-only, with up to 50,000 indexed entries, 4 million path characters, eight archive levels and 512 MiB per temporary selection. Extraction uses libarchive. Password and codec support depend on libarchive. Extraction rejects links and traversal, reserves 64 MiB of free space and caps entries at 250,000.
- Android's package installer handles APKs and compatible split sets in APKS, APKM and XAPK. Variant selection covers universal APKs and common ABI names. OBB deployment, full bundletool targeting and arbitrary multipart archive sets remain unsupported.
- Native previews cover images, audio, video, PDFs and text up to 256 KiB. Other types open through installed viewers.

Before distribution, test storage grants, root and Shizuku, archive codecs, package confirmation, media playback and gesture performance on phones. Review store eligibility for broad file and package visibility permissions.

## Device tests

Run `./gradlew :app:connectedDebugAndroidTest` on an unlocked ARM64 test phone. Leave MyFM in the foreground. The gesture test uses Android input injection, saves and restores the browser preferences and reports frame times. App size verification requires Usage access. Other storage tests use disposable fixtures inside the app cache.

## Android/data and Android/obb

Open either folder through Internal storage. MyFM prefers a connected Root session, then Shizuku, then a saved Android folder grant, then the files visible to the app. The elevated readers and folder grants are read-only in MyFM. An empty or inaccessible folder shows an access icon. **⋮ → Folder access** is also available when Android shows only a partial listing.

**Open in Files** opens the system file manager. **Grant folder access** works only if Android allows that selection. On recent Android releases, All files access does not grant access to other apps’ folders. For non-root in-app access, start Shizuku and approve MyFM.

## Linked devices

1. Link both devices in Centeral. Use **Home → Linked devices → Connect Centeral** to approve MyFM. Centeral needs Android All files access to offer mounted storage to your account. All linked devices have read and write access by default within Android storage permissions. The Devices page lists the peers in that account. Each device has its own root.
2. Open a device and a writable folder. Hold an item, choose **Copy** or **Move**, switch panes and select **Paste**. Local folders and linked devices use the same clipboard. A move requires delete permission at the source.
3. Android streams in 256 KiB blocks, checks the destination against the source digest, then rechecks each source before deleting it. Keep the app running until the operation finishes. After an interruption, check both sides before retrying.

MyFM talks directly to Centeral. Use Centeral for Android 14+ with per-app folder permissions. **Settings → Device access** manages which local folders other devices can see. Centeral checks the calling app, account and folder permissions. While MyFM has an active Root session, the same-signer Centeral host can also offer **Android (Root)** for the current user’s Android storage folder. Switching off Root or ending the process disables it. This grant does not include a remote shell, app-private storage or system writes.

### Trash and partitions

Hold a file or folder and choose **Move to Trash**. The original device keeps it. Open **Locations → Trash** or **Linked devices → device → Trash**, then tap an item to restore it or delete it permanently. Restore needs the original folder and never replaces another file. Folders are restored as a unit. **Delete permanently** bypasses Trash and asks for confirmation.

Android checks shared storage daily for items older than 30 days. Android can defer this job. Root-only and document-provider paths have no Trash. Linux uses its desktop Trash policy.

A Linux device lists its partitions by label. Tap an unmounted data partition and select **Mount**. Linux may ask for authorization. To require the Android screen lock as well, enable **Settings → Connections → Unlock to mount or unmount**. The phone never receives the Linux password. For a protected PC item, review the deletion on the PC. Hold a partition mounted this way to unmount it. Ordinary dotfiles are visible by default. Recent listings stay in memory while browsing. **Refresh** bypasses the cache.

## Control MCP on Android

The build script checks out the Control Android provider SDK at 82ea42f. Access to SmallThingz/control is required for a fresh checkout. Enable MyFM in Control and select only the displayed permissions you want to grant. Copy never grants move/delete access. Existing grants need fresh approval after this scope change. Review and revoke clients in **Settings → Connected apps**.

| Tool | Arguments |
| --- | --- |
| `list_mounts` | None. Returns Download and linked devices |
| `list_files` | `mount`, relative `path`, `offset` starting at 0. Empty path lists the root |
| `copy_files` | Unique `request_id`, `source_mount`, `source_path`, `destination_mount`, `destination_path` (existing folder). Keeps the source. |
| `move_files` | Same arguments as `copy_files`. Deletes the source after verification. |
| `status` | Same `request_id` as the transfer |

Use different locations for the two ends. Transfer admission returns a receipt. Poll status for completion and reuse the same ID only for the same request. A process restart marks unfinished work interrupted. Revocation stops further admitted operations. Already copied data can remain.

## Icons and previews

The app includes selected Pictogrammers Material Design Icons from @mdi/svg 7.4.47 under Apache 2.0. The SVG paths are converted to Android vectors. The app applies theme colors at runtime. See app/src/main/resources/META-INF for notices.

Android APIs decode local images, video frames, embedded audio covers, app and APK icons, PDF first pages and text snippets. Tracks without embedded art can use cover.jpg or folder.jpg in the album folder. The audio player uses the same artwork. Office, OpenDocument, Krita, OpenRaster, EPUB, CBZ, 3MF and app bundles can display embedded previews when available.

Remote thumbnails require provider support. Two background workers share requests and a 6 MiB bitmap cache. Missing previews are cached for 30 seconds. Refresh clears the cache.

Release builds use `~/.gradle/release.env` and `RELEASE_STORE_FILE` (default `~/.gradle/release.key`). Without the environment file, release APKs are unsigned.
