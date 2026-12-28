"""Real Rust worker/native put callback, using only synthetic libmtp objects."""
import os,pathlib,subprocess,tempfile
from mtp_rw import ROOT,Worker,object_uri


def verify(work,library,mode,expected,advertised):
    with Worker(work,library,mode) as w:
        original=w.visit();assert original['Existing.bin'][0]==advertised
        dest=w.home/'preview';stage=w.stage('preview')
        fields=dict(path=str(dest),stage=str(stage),progress=True)
        w.call('preview-get',object_uri(43),status=1,**fields)
        assert not dest.exists() and not stage.exists() and not any(s.startswith('preview-attempt') for s in w.audit())
        ticket=w.pin(43);fields['ticket']=ticket
        identity=w.call('preview-get',object_uri(43),**fields).decode()
        assert dest.read_bytes()==expected and not stage.exists()
        st=dest.lstat();sec,ns=divmod(st.st_ctime_ns,10**9)
        assert identity==f'{st.st_dev}:{st.st_ino}:{sec}:{ns}:{st.st_size}:{st.st_mode}',identity
        assert w.audit().count('preview-attempt 43')==1 and not w.mutation_count()
        assert w.owned()==original
        # Distinct ordinary get still preserves its legacy unknown-size copy
        # behavior and does not issue a cut receipt for unknown metadata.
        copied=w.home/'copy';copy_stage=w.stage('copy')
        copy_identity=w.call('get',object_uri(43),path=str(copied),stage=str(copy_stage),ticket=ticket)
        assert copied.read_bytes()==expected
        if not advertised:assert not copy_identity
        assert w.audit().count('get-attempt 43')==1 and not w.mutation_count()


def main():
    (ROOT/'.tmp').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-preview-worker-') as directory:
        work=pathlib.Path(directory);library=work/'device.so'
        subprocess.run(['cc','-shared','-fPIC',str(ROOT/'tests/fixtures/mtp_rw_mock.c'),'-o',str(library)],check=True)
        verify(work,library,'normal',b'existing',8)
        verify(work,library,'preview-unknown',b'existing',0)
        verify(work,library,'preview-empty',b'',0)
        for mode in ('preview-short','normal'):
            with Worker(work,library,mode) as w:
                w.visit();ticket=w.pin(43);dest=w.home/'preview';stage=w.stage('preview')
                if mode=='normal':w.control.write_text('replace43')
                w.call('preview-get',object_uri(43),status=1,path=str(dest),stage=str(stage),ticket=ticket)
                assert not dest.exists() and not stage.exists() and not w.mutation_count()
                assert w.audit().count('preview-attempt 43')==(mode=='preview-short')
        print('MTP_PREVIEW_NATIVE_PASS known, unknown, empty, missing/stale ticket, partial failure, ordinary get unchanged')
if __name__=='__main__':main()
