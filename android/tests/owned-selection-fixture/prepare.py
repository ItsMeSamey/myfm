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
a=root/'android/app';assert (a/'src/androidTest/java/dev/myfm/SelectionRangeDeviceTest.kt').is_file()
b=a/'build.gradle';s=b.read_text();assert s.count("applicationId 'dev.myfm'")==1;s=s.replace("applicationId 'dev.myfm'","applicationId 'dev.myfm.ownedselection'")
s=s.replace("androidx.test.ext:junit:1.2.1","androidx.test.ext:junit:1.3.0").replace("androidx.test:runner:1.6.2","androidx.test:runner:1.7.0")
assert s.count('    buildTypes {')==1
s=s.replace('    buildTypes {','''    signingConfigs {
        debug {
            storeFile file(System.getenv('MYFM_OWNED_FIXTURE_KEY'))
            storePassword 'android'
            keyAlias 'androiddebugkey'
            keyPassword 'android'
        }
    }
    buildTypes {''');b.write_text(s)
m=a/'src/main/AndroidManifest.xml';shutil.copyfile(here/'AndroidManifest.xml',m)
u=a/'src/main/java/dev/myfm/MainActivity.kt';s=u.read_text();needle='val result = withContext(Dispatchers.IO) { runCatching { catalog.all() } }';assert s.count(needle)==1;s=s.replace(needle,'val result = Result.success(emptyList<DevicePath>()) // owned test fixture: no real linked peers');u.write_text(s)
t=a/'src/main/java/app/smallthingz/trash/SharedTrash.kt';s=t.read_text();start=s.index('    private fun roots(context: Context): List<File> {');end=s.index('\n\n    private fun location',start)
s=s[:start]+'''    private fun roots(context: Context): List<File> {
        check(context.packageName == "dev.myfm.ownedselection")
        val root = context.getSharedPreferences("owned-fixture",0).getString("root",null)?.let(::File) ?: return emptyList()
        val parents = listOfNotNull(context.getExternalFilesDir(null)?.canonicalFile,context.cacheDir.canonicalFile)
        check(root.parentFile in parents && root.canonicalFile == root && root.name.startsWith("Selection-"))
        return listOf(root)
    }'''+s[end:];t.write_text(s)
print(json.dumps({str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in (b,m,u,t)},indent=2))
