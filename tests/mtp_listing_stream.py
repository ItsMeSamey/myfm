"""Native worker delivers early rows during one serial libmtp listing.
Fixtures never enumerate a real USB device; partial rows cannot admit writes.
"""
import os,pathlib,subprocess,tempfile
from mtp_rw import ROOT,ENDPOINT,STORAGE,OWNED,Worker,decode_rows,object_uri
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-stream-') as directory:
    work=pathlib.Path(directory);library=work/'mock.so'
    subprocess.run(['cc','-shared','-fPIC',str(ROOT/'tests/fixtures/mtp_rw_mock.c'),'-o',str(library)],check=True)
    for mode in ('delayed-listing','failed-listing'):
        release=work/(mode+'-release')
        with Worker(work,library,mode,extra_env={'MYFM_MTP_RW_LIST_RELEASE':str(release)}) as w:
            w.call('scan',ENDPOINT);w.call('scan',STORAGE)
            request=w.send('scan',OWNED,listing=True)
            actual,status,data=w.read()
            assert actual==request and status==4 and list(decode_rows(data))==['Empty'],(actual,status,data)
            # The fixture blocks on the second metadata row until this point;
            # exact first frame therefore predates terminal completion.
            release.touch()
            while True:
                actual,status,data=w.read();assert actual==request
                if status==4:
                    assert decode_rows(data)
                    continue
                break
            if mode=='delayed-listing':
                assert status==0 and set(decode_rows(data))=={'Empty','Nested','Existing.bin','other.txt'}
                ticket=w.pin(43);w.call('unpin',object_uri(43),ticket=ticket)
            else:
                assert status==1 and data
                w.reject_without_mutating('delete',object_uri(13))
                assert not any(line.startswith('delete-attempt') for line in w.audit())
    print('MTP_NATIVE_STREAM first row before terminal, failed partial not admitted PASS')
