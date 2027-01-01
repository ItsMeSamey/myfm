#!/usr/bin/env python3
"""Project the physical test-only app into a disposable, separately owned source copy."""
from pathlib import Path
import argparse, hashlib, json, shutil

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('source',type=Path,help='disposable source copy (not a Git checkout)')
args=parser.parse_args();root=args.source.resolve();here=Path(__file__).resolve().parent
marker=root/'.myfm-owned-selection-fixture'
if (root/'.git').exists() or not marker.is_file() or marker.read_text().strip()!='OWNED TEST FIXTURE ONLY':
    parser.error('Require an explicitly marked disposable source copy without .git, not a real checkout')
a=root/'android/app'
if not (a/'src/androidTest/java/dev/myfm/SelectionRangeDeviceTest.kt').is_file():
    parser.error('Owned selection instrumentation is missing')
# Preserve the production roster request, cancellation and publication paths.
# Replace only its provider read, before making any changes to the export.
u=a/'src/main/java/dev/myfm/MainActivity.kt'
activity=u.read_text()
needle='peerRequests.refresh(force,{ signal -> catalog.all(signal=signal) })'
if activity.count(needle)!=1 or activity.count('catalog.all(')!=1:
    parser.error('Review automatic linked peer discovery before preparing the owned fixture')
activity=activity.replace(needle,'peerRequests.refresh(force,{ _ -> emptyList<DevicePath>() })')
b=a/'build.gradle'
s=b.read_text()
if s.count("applicationId 'app.itsmesamey.myfm'")!=1 or s.count('    buildTypes {')!=1:
    parser.error('Review application ID and build types before preparing the owned fixture')
s=s.replace("applicationId 'app.itsmesamey.myfm'","applicationId 'app.itsmesamey.myfm.ownedselection'")
s=s.replace("androidx.test.ext:junit:1.2.1","androidx.test.ext:junit:1.3.0").replace("androidx.test:runner:1.6.2","androidx.test:runner:1.7.0")
s=s.replace('    buildTypes {','''    signingConfigs {
        debug {
            storeFile file(System.getenv('MYFM_OWNED_FIXTURE_KEY'))
            storePassword 'android'
            keyAlias 'androiddebugkey'
            keyPassword 'android'
        }
    }
    buildTypes {''')
build=s.replace("apply from: rootProject.file('release-signing.gradle')", "")
m=a/'src/main/AndroidManifest.xml'
t=a/'src/main/java/app/smallthingz/trash/SharedTrash.kt';s=t.read_text();start=s.index('    private fun roots(context: Context): List<File> {');end=s.index('\n\n    private fun location',start)
s=s[:start]+'''    private fun roots(context: Context): List<File> {
        check(context.packageName == "app.itsmesamey.myfm.ownedselection")
        val root = context.getSharedPreferences("owned-fixture",0).getString("root",null)?.let(::File) ?: return emptyList()
        val parents = listOfNotNull(context.getExternalFilesDir(null)?.canonicalFile,context.cacheDir.canonicalFile)
        check(root.parentFile in parents && root.canonicalFile == root && root.name.startsWith("Selection-"))
        return listOf(root)
    }'''+s[end:]
shutil.copyfile(here/'AndroidManifest.xml',m)
b.write_text(build)
u.write_text(activity)
t.write_text(s)
print(json.dumps({str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in (b,m,u,t)},indent=2))
