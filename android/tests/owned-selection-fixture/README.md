# Owned Android selection regression fixture

These are physical instrumentation tests for a **disposable** app on an explicitly authorized test handset. The normal MyFM package and its data, linked peers, actual Trash and other apps must not be touched. The tests also skip if they are invoked against the normal app ID.

Use a fresh disposable source copy with the ordinary pinned Android dependencies already materialized, but without its `.git` directory. Create `.myfm-owned-selection-fixture` in that copy with exactly `OWNED TEST FIXTURE ONLY`, then run `prepare.py /path/to/disposable/copy`.

The projection changes only the application ID, test signing/build configuration, manifest, automatic linked peer discovery and Trash root resolver. Production operation code and native library are unchanged. The test application exposes no exported components. Its only storage capability is the app-scoped all-files app-op granted to this exact test package on the dedicated handset. The default test package is `app.itsmesamey.myfm.ownedselection.test`, targeting `app.itsmesamey.myfm.ownedselection`.

Create a **separate disposable test keystore** using the stock JDK `keytool` (`androiddebugkey`, password `android`, and any test-only distinguished name). Never reuse a real release or account signing key. Set `MYFM_OWNED_FIXTURE_KEY` to its absolute path. Build with normal Gradle `:app:assembleDebug :app:assembleDebugAndroidTest`, and verify the test-only IDs, certificate, manifest and native member against the intended source before installing.

On an authorized dedicated ADB device, verify the exact serial/model/user and that both test packages are absent. Install only those two verified test APKs, set `MANAGE_EXTERNAL_STORAGE` to `allow` only for `app.itsmesamey.myfm.ownedselection`, and run `am instrument -w -r -e class dev.myfm.SelectionRangeDeviceTest app.itsmesamey.myfm.ownedselection.test/androidx.test.runner.AndroidJUnitRunner` on that selected device.

The acceptance tests exercise actual touchscreen coordinates and popup/confirmation windows, pane sliding, search, range and group actions, all six archive formats, selected copy/move/restore and whole-Trash confirmation. UI fixtures use only the test app's private cache; storage backend tests use its own app-specific external directory and an exact random synthetic directory in Download. Generic-root identity is logged under `MyFMOwnedSelection` and cleanup verifies the known empty root. On uncertainty retain the exact known synthetic root; never recursively clean an unverified path, enumerate unrelated storage, or use another user's app as a substitute.

Verify the actual instrumentation result and the exact generic root is absent. Restore the test app's app-op to `default`, uninstall both exact test packages, verify absence and then release the test handset. Never use this fixture on the normal production phone/package.
