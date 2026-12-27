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
| Tap ⋮ | Create, scan, sort, paste or replay **How to use** |
| Hold a file | File actions |

Home shows the saved panes in one horizontal strip. Tap a preview to open it. The storage ring shows device usage. Select Folders or Apps for the five largest entries. Folder sizes reflect the files MyFM can read.

First launch offers file and usage access separately before showing gesture hints over the live interface. Replay the hints from ⋮ → How to use.

Each pane saves its location, sort order, filter and first visible row. Elevated panes require reconnection after restart. The system grants file access, usage access and package installation separately. Shizuku and root support browsing and reading. Elevated previews use up to 256 MiB of private cache.

## Build on Linux x86-64

Install JDK 21, Android SDK 37.0, Build Tools 37.0.0, NDK 27.2.12479018 and stable Rust. Set `ANDROID_HOME` to the SDK directory.

```sh
git submodule update --init native-ui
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
