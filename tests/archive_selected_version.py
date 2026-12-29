"""Exact selected-version extraction and native pre/post destination chooser fence."""
import io
import os
from pathlib import Path
import subprocess
import tempfile
import urllib.parse
import zipfile

ROOT=Path(__file__).resolve().parents[1]
CORE=Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'))
GUI=Path(os.environ.get('MYFM_GUI',ROOT/'build/qa/myfm'))
assert os.environ.get('MYFM_ARCHIVE_SELECTED_VERSION_FIXTURE')=='1'

def stamp(path):
    st=path.stat()
    return ':'.join(map(str,(st.st_dev,st.st_ino,st.st_ctime_ns//10**9,st.st_ctime_ns%10**9,
                            st.st_size,st.st_mtime_ns//10**9,st.st_mtime_ns%10**9)))

def enc(s):return urllib.parse.quote(str(s),safe='')
def root(path):return 'archive:/'+enc(path)+'!/'
def makezip(path,entries):
    with zipfile.ZipFile(path,'w') as z:
        for name,value in entries:z.writestr(name,value)
def inner(entries):
    b=io.BytesIO();makezip(b,entries);return b.getvalue()

def run(args,ok):
    result=subprocess.run([CORE,"--core",*map(str,args)],capture_output=True,timeout=15)
    assert (result.returncode==0)==ok,(args,result.returncode,result.stderr)
    return result

with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='archive-selected-') as temporary:
    p=Path(temporary);source=p/'outer.zip';replacement=p/'replacement.zip'
    def entries(value):return [('one.zip',inner([('solo.txt',value)])),
        ('many.zip',inner([('deep/member.txt',value),('second.txt',value+b'2')]))]
    makezip(source,entries(b'original'));stale=stamp(source)
    makezip(replacement,entries(b'current'));source.rename(p/'held.zip');replacement.replace(source)
    current=stamp(source);assert current!=stale
    many=root(source)+enc('many.zip')+'!/'
    one=root(source)+enc('one.zip')+'!/'
    dst=p/'file.txt';r=run(['archive-member',many+enc('deep/member.txt'),dst,stale],False)
    assert b'changed' in r.stderr and not dst.exists()
    run(['archive-member',many+enc('deep/member.txt'),dst,current],True);assert dst.read_bytes()==b'current'
    run(['archive-member',many+enc('deep/member.txt'),dst,current],False);assert dst.read_bytes()==b'current'
    legacy=p/'legacy.txt';run(['archive-member',many+enc('deep/member.txt'),legacy],True);assert legacy.read_bytes()==b'current'
    for label,uri,output in [('folder',many+enc('deep'),'deep/member.txt'),('single',one,'solo.txt'),('many',many,'many/deep/member.txt')]:
        dest=p/label;dest.mkdir()
        r=run(['archive-extract-here',uri,dest,'keep',stale],False)
        assert b'changed' in r.stderr and not list(dest.iterdir())
        run(['archive-extract-here',uri,dest,'keep',current],True)
        assert (dest/output).read_bytes()==b'current'
        assert not list(dest.glob('.myfm-extract-*'))
    assert source.is_file() and (p/'held.zip').is_file()
    assert not list(p.glob('.myfm-extract-*'))
    print('ARCHIVE_SELECTED_VERSION_CORE PASS stale nested file/folder/single/multiple rejected, current bytes and legacy/no-overwrite preserved',flush=True)
    fixture=p/'fixture';fixture.mkdir();(fixture/'destination').mkdir()
    makezip(fixture/'selected.zip',[('member.txt',b'old'),('another.txt',b'old2')])
    makezip(fixture/'replacement.zip',[('member.txt',b'new'),('another.txt',b'new2')])
    home=p/'home';home.mkdir();runtime=p/'runtime';runtime.mkdir(mode=0o700)
    env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),
             XDG_CACHE_HOME=str(p/'cache'),XDG_DATA_HOME=str(p/'data'),XDG_RUNTIME_DIR=str(runtime),
             DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'),DBUS_SYSTEM_BUS_ADDRESS='unix:path='+str(runtime/'no-system'),
             QT_QPA_PLATFORM='offscreen',MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_ARCHIVE_SELECTED_FIXTURE=str(fixture))
    result=subprocess.run([GUI,fixture,'--archive-selected-version-ui-test'],env=env,capture_output=True,text=True,timeout=25)
    marker='ARCHIVE_SELECTED_VERSION_UI PASS changed while destination chooser open, stale preview refused, refreshed exact extraction'
    assert result.returncode==0 and result.stderr.splitlines().count(marker)==1,(result.returncode,result.stderr)
    assert not list((fixture/'destination').iterdir()) and (fixture/'held.zip').is_file() and (fixture/'selected.zip').is_file()
    assert (fixture/'selected/member.txt').read_bytes()==b'new' and (fixture/'selected/another.txt').read_bytes()==b'new2'
    print(marker,flush=True)
