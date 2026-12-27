# MyFM for Android

Android 9 or later, ARM64. The Android and desktop apps share the Rust scanner in [usage-core](../usage-core). The Android UI uses native Views and the rounded icon renderer from [SmallThingz UI](https://github.com/SmallThingz/ui/tree/08eb12404aed55163e2a701fbfcaa4fa16d588fa). The three unmodified files in `app/src/main/java/smallthingz` are covered by [Apache 2.0](UI-LICENSE.txt).

| Gesture | Action |
| --- | --- |
| Pinch in or tap the pane counter | Open panes and tools |
| Spread two fingers or tap a pane | Return to files |
| Swipe sideways | Switch panes and wrap at either end |
| Drag up during a swipe | Skip another pane every 56 dp |
| Tap the path | Change location or access mode |
| Hold a file | File actions |

Each pane saves its location, sort order, filter and first visible row. Elevated panes require reconnection after restart. The system grants file access, usage access and package installation separately. Shizuku and root support browsing and reading. Elevated previews use up to 256 MiB of private cache.

## Build on Linux x86-64

Install JDK 21, Android SDK 35, Build Tools 35.0.0, NDK 27.2.12479018 and stable Rust. Set `ANDROID_HOME` to the SDK directory.

```sh
rustup target add aarch64-linux-android
cargo test --locked --manifest-path native/Cargo.toml
./gradlew testDebugUnitTest lintRelease assembleRelease
```

Release APKs are unsigned. Keep distribution keys outside the repository. Use `./gradlew assembleDebug` for a local installable debug build.

## Coverage

- The scanner reports apparent bytes, including directories. App totals include code and data. Android counts cache in data, so the data label excludes cache.
- Create ZIP, 7z, TAR, TAR.GZ, TAR.XZ and TAR.ZST. Browse up to 5,000 archive names. Extraction uses libarchive. Password and codec support depend on libarchive. Extraction rejects links and traversal, reserves 64 MiB of free space and caps entries at 250,000.
- Android's package installer handles APKs and compatible split sets in APKS, APKM and XAPK. Variant selection covers universal APKs and common ABI names. OBB deployment, full bundletool targeting and arbitrary multipart archive sets remain unsupported.
- Native previews cover images, audio, video, PDFs and text up to 256 KiB. Other types open through installed viewers.

Before distribution, test storage grants, root and Shizuku, archive codecs, package confirmation, media playback and gesture performance on phones. Review store eligibility for broad file and package visibility permissions.
