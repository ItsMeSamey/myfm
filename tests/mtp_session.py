"""Actual Rust worker + libmtp ABI mock: session-scoped handles, no retries or partial files."""
import json, os, pathlib, struct, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
core = root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp', prefix='mtp-session-') as tmp:
    p=pathlib.Path(tmp);source=p/'device.c';so=p/'device.so'
    source.write_text(r'''
#include <libmtp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int opens,uploaded,closed,folder_calls;static char bytes[4096];static size_t length;static LIBMTP_error_t error;static int failed;
void LIBMTP_Init(void){puts("native init noise");}
LIBMTP_error_number_t LIBMTP_Detect_Raw_Devices(LIBMTP_raw_device_t **raw,int *count){*raw=calloc(1,sizeof(**raw));*count=1;(*raw)->bus_location=99;(*raw)->devnum=2;return LIBMTP_ERROR_NONE;}
LIBMTP_mtpdevice_t *LIBMTP_Open_Raw_Device_Uncached(LIBMTP_raw_device_t *r){(void)r;if(++opens!=1)return NULL;puts("one native session opened");return calloc(1,sizeof(LIBMTP_mtpdevice_t));}
void LIBMTP_Release_Device(LIBMTP_mtpdevice_t*d){if(++closed!=1)abort();free(d->storage);free(d);puts("one native session closed");}
void LIBMTP_Clear_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;failed=0;}
LIBMTP_error_t *LIBMTP_Get_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;return failed?&error:NULL;}
void LIBMTP_Dump_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;puts("actual native request error");}
int LIBMTP_Get_Storage(LIBMTP_mtpdevice_t*d,int sort){(void)sort;if(!d->storage)d->storage=calloc(1,sizeof(*d->storage));d->storage->id=7;d->storage->StorageDescription="Fixture storage";d->storage->MaxCapacity=123456;return 0;}
int LIBMTP_Get_Children(LIBMTP_mtpdevice_t*d,uint32_t storage,uint32_t parent,uint32_t **handles){(void)d;*handles=NULL;if(storage!=7)return -1;
 if(parent==LIBMTP_FILES_AND_FOLDERS_ROOT){*handles=malloc(4);(*handles)[0]=11;return 1;}
 if(parent==11&&(getenv("MYFM_MTP_DUPLICATE")||(getenv("MYFM_MTP_DUPLICATE_AFTER")&&++folder_calls==2))){*handles=malloc(3*4);(*handles)[0]=12;(*handles)[1]=43;(*handles)[2]=43;return 3;}
 if(parent==11){*handles=malloc((uploaded?3:2)*4);(*handles)[0]=12;(*handles)[1]=43;if(uploaded)(*handles)[2]=55;return uploaded?3:2;}
 if(parent==12)return 0;return -1;}
LIBMTP_file_t *LIBMTP_new_file_t(void){return calloc(1,sizeof(LIBMTP_file_t));}
void LIBMTP_destroy_file_t(LIBMTP_file_t*f){free(f->filename);free(f);}
LIBMTP_file_t *LIBMTP_Get_Filemetadata(LIBMTP_mtpdevice_t*d,uint32_t id){(void)d;LIBMTP_file_t*f=LIBMTP_new_file_t();f->item_id=id;f->storage_id=7;f->parent_id=id==11?0:11;
 if(id==11||id==12){f->filename=strdup(id==11?"Owned":"Empty");f->filetype=LIBMTP_FILETYPE_FOLDER;}
 else if(id==43){f->filename=strdup("日本語.txt");f->filetype=LIBMTP_FILETYPE_TEXT;f->filesize=4;
 if(getenv("MYFM_MTP_ZERO")||getenv("MYFM_MTP_UNKNOWN_ZERO"))f->filesize=0;
 if(getenv("MYFM_MTP_UNKNOWN_32"))f->filesize=UINT32_MAX;
 if(getenv("MYFM_MTP_UNKNOWN_64"))f->filesize=UINT64_MAX;
 }
 else if(id==55&&uploaded){f->filename=strdup("upload.bin");f->filesize=length;f->filetype=LIBMTP_FILETYPE_UNKNOWN;}
 else{free(f);return NULL;}return f;}
int LIBMTP_Send_File_From_File_Descriptor(LIBMTP_mtpdevice_t*d,int fd,LIBMTP_file_t*f,LIBMTP_progressfunc_t cb,void const*ctx){(void)d;(void)cb;(void)ctx;if(uploaded||f->parent_id!=11||f->storage_id!=7||strcmp(f->filename,"upload.bin"))return -1;ssize_t n=read(fd,bytes,sizeof(bytes));if(n<0)return -1;length=n;uploaded=1;f->item_id=55;puts("single upload committed");return 0;}
int LIBMTP_Get_File_To_File_Descriptor(LIBMTP_mtpdevice_t*d,uint32_t id,int fd,LIBMTP_progressfunc_t cb,void const*ctx){(void)d;
 if(getenv("MYFM_MTP_FAIL_GET")){write(fd,"partial",7);failed=1;error.errornumber=LIBMTP_ERROR_USB_LAYER;return -1;}
 if(getenv("MYFM_MTP_SLOW_GET")){write(fd,"partial",7);for(int i=0;i<100;i++){usleep(10000);if(cb&&cb(i,100,ctx))return -1;}return -1;}
 const char *wait=getenv("MYFM_MTP_WAIT_GET_FILE");
 if(wait){if(write(fd,"test",4)!=4)return -1;for(int i=0;i<200;i++){if(access(wait,F_OK)==0)return 0;usleep(10000);}return -1;}
 if(getenv("MYFM_MTP_SHORT_GET")){write(fd,"te",2);return 0;}
 if(getenv("MYFM_MTP_LONG_GET")){write(fd,"testing",7);return 0;}
 if(getenv("MYFM_MTP_ZERO"))return 0;
 if(id==43)return write(fd,"test",4)==4?0:-1;
 if(id==55&&uploaded)return write(fd,bytes,length)==(ssize_t)length?0:-1;return -1;}
''')
    subprocess.run(['cc','-shared','-fPIC',source,'-o',so],check=True)
    def start(**extra):
        proc=subprocess.Popen([core,'mtp-session','mtp:/99/2'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=dict(os.environ,LD_PRELOAD=str(so),**extra))
        assert read(proc)==(0,0,b'')
        return proc
    def read(proc):
        head=proc.stdout.read(16);assert len(head)==16,(head,proc.poll())
        ident,status,n=struct.unpack('<QII',head);data=proc.stdout.read(n);assert len(data)==n
        return ident,status,data
    serial=0
    def send(proc,op,uri,**extra):
        global serial
        serial+=1;proc.stdin.write((json.dumps(dict(id=serial,op=op,uri=uri,**extra))+'\n').encode());proc.stdin.flush();return serial
    def call(proc,op,uri,status=0,**extra):
        ident=send(proc,op,uri,**extra);actual,code,data=read(proc);assert (actual,code)==(ident,status),(ident,actual,code,data);return data
    def rows(data):
        n,=struct.unpack_from('<I',data);arena=data[4+32*n:];out={}
        for i in range(n):
            size,mtime,off,length,flags,obj=struct.unpack_from('<QqIIII',data,4+32*i)
            out[arena[off:off+length].decode()]=(size,flags,obj)
        return out
    def visit(proc,expected=4):
        assert rows(call(proc,'scan','mtp:/99/2'))['Fixture storage'][2]==7
        assert rows(call(proc,'scan','mtp:/99/2/7'))['Owned'][2]==11
        assert rows(call(proc,'scan','mtp:/99/2/7/11'))['日本語.txt']==(expected,0,43)
    def stage(name):
        d=p/f'.myfm-mtp-{name}';d.mkdir(mode=0o700);return d/'payload.part'
    proc=start()
    try:
        call(proc,'scan','mtp:/99/2/7/11',status=1) # stale deep handle before admission
        call(proc,'scan','mtp:/99/3',status=1) # different endpoint
        visit(proc)
        assert rows(call(proc,'scan','mtp:/99/2/7/11/12'))=={}
        call(proc,'get','mtp:/99/2/7/43',status=1,path=str(p/'stale'),stage=str(stage('stale')))
        call(proc,'scan','mtp:/99/2/7/11') # visited parent remains admitted
        local=p/'upload.bin';local.write_bytes(b'owned fixture\0\xff')
        call(proc,'put','mtp:/99/2/7/11/12',status=1,path=str(local)) # not current folder
        # Reject special and symlink local inputs before any transfer.
        fifo=p/'blocked-upload';os.mkfifo(fifo,0o600)
        link=p/'linked-upload';link.symlink_to(local)
        for forbidden in (fifo,link,p):
            rejected=call(proc,'put','mtp:/99/2/7/11',status=1,path=str(forbidden))
            assert b'Only regular files' in rejected,rejected
        call(proc,'put','mtp:/99/2/7/11',path=str(local))
        assert rows(call(proc,'scan','mtp:/99/2/7/11'))['upload.bin'][2]==55
        dest=p/'download.bin';st=stage('ok');call(proc,'get','mtp:/99/2/7/55',path=str(dest),stage=str(st));assert dest.read_bytes()==local.read_bytes() and not st.exists()
        call(proc,'get','mtp:/99/2/7/55',status=1,path=str(dest),stage=str(stage('existing')));assert dest.read_bytes()==local.read_bytes()
        proc.stdin.close();assert proc.wait(timeout=5)==0;log=proc.stderr.read();assert log.count(b'one native session opened')==1 and log.count(b'one native session closed')==1 and log.count(b'single upload committed')==1,log
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    # libmtp may report success even when a defective device returned fewer
    # or more bytes than a known-size listing. No destination may be published.
    for flag in ('MYFM_MTP_SHORT_GET','MYFM_MTP_LONG_GET'):
        proc=start(**{flag:'1'})
        try:
            visit(proc);dest=p/(flag+'.bin');st=stage(flag)
            msg=call(proc,'get','mtp:/99/2/7/43',status=1,path=str(dest),stage=str(st))
            assert b'expected 4' in msg and not dest.exists() and not st.exists(),msg
            # No transfer retry or session reopen; caller can still refresh.
            call(proc,'scan','mtp:/99/2/7/11')
            proc.stdin.close();assert proc.wait(timeout=5)==0
        finally:
            if proc.poll() is None:proc.kill();proc.wait()
    # Zero-length files and partial/placeholder metadata are not falsely
    # rejected. In the unknown-size case native success is all that is known.
    for flag,expected,data in (
        ('MYFM_MTP_ZERO',0,b''),('MYFM_MTP_UNKNOWN_ZERO',0,b'test'),
        ('MYFM_MTP_UNKNOWN_32',2**32-1,b'test'),('MYFM_MTP_UNKNOWN_64',2**64-1,b'test')):
        proc=start(**{flag:'1'})
        try:
            visit(proc,expected);dest=p/(flag+'.bin');st=stage(flag)
            call(proc,'get','mtp:/99/2/7/43',path=str(dest),stage=str(st))
            assert dest.read_bytes()==data and not st.exists()
            proc.stdin.close();assert proc.wait(timeout=5)==0
        finally:
            if proc.poll() is None:proc.kill();proc.wait()
    proc=start(MYFM_MTP_DUPLICATE='1')
    try:
        call(proc,'scan','mtp:/99/2');call(proc,'scan','mtp:/99/2/7')
        msg=call(proc,'scan','mtp:/99/2/7/11',status=1)
        assert b'duplicate object handles' in msg,msg
        dest=p/'ambiguous.bin';st=stage('ambiguous')
        call(proc,'get','mtp:/99/2/7/43',status=1,path=str(dest),stage=str(st))
        assert not dest.exists() and not st.exists()
        proc.stdin.close();assert proc.wait(timeout=5)==0
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    proc=start(MYFM_MTP_DUPLICATE_AFTER='1')
    try:
        visit(proc)
        call(proc,'scan','mtp:/99/2/7/11',status=1)
        dest=p/'stale-after-refresh.bin';st=stage('stale-after-refresh')
        call(proc,'get','mtp:/99/2/7/43',status=1,path=str(dest),stage=str(st))
        assert not dest.exists() and not st.exists()
        # A fresh valid scan restores admission, without reopening the device.
        call(proc,'scan','mtp:/99/2/7/11')
        call(proc,'get','mtp:/99/2/7/43',path=str(dest),stage=str(st))
        assert dest.read_bytes()==b'test'
        proc.stdin.close();assert proc.wait(timeout=5)==0
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    # Collision after the transfer is already in flight must not replace
    # the independent local file. Synchronize with the native mock, not sleep.
    release=p/'release-get';proc=start(MYFM_MTP_WAIT_GET_FILE=str(release))
    try:
        import time
        visit(proc);dest=p/'late-collision.bin';st=stage('late-collision')
        ident=send(proc,'get','mtp:/99/2/7/43',path=str(dest),stage=str(st))
        until=time.monotonic()+1.5
        while not (st.exists() and st.stat().st_size==4) and time.monotonic()<until:time.sleep(.01)
        assert st.exists() and st.stat().st_size==4
        dest.write_bytes(b'independent existing file')
        release.touch()
        actual,code,msg=read(proc)
        assert (actual,code)==(ident,1),(actual,code,msg)
        assert dest.read_bytes()==b'independent existing file' and not st.exists()
        proc.stdin.close();assert proc.wait(timeout=5)==0
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    # The native mock holds the exact file descriptor after writing four
    # bytes. Replace the staged pathname or its enclosing directory before
    # the terminal native success; neither substituted object may be
    # published or removed. This exercises the real Rust worker, not Qt's
    # fake response path.
    for change in ("payload", "root"):
        release=p/("release-stage-"+change);proc=start(MYFM_MTP_WAIT_GET_FILE=str(release))
        try:
            visit(proc);dest=p/("substituted-"+change+".bin");st=stage("substitute-"+change)
            root_stat=st.parent.stat();identity=f"{root_stat.st_dev}:{root_stat.st_ino}"
            ident=send(proc,'get','mtp:/99/2/7/43',path=str(dest),stage=str(st),stageIdentity=identity)
            until=time.monotonic()+1.5
            while not (st.exists() and st.stat().st_size==4) and time.monotonic()<until:time.sleep(.01)
            assert st.read_bytes()==b'test'
            if change=="payload":
                original=st.with_name('original-held');st.rename(original)
            else:
                moved=st.parent.with_name(st.parent.name+'-original');st.parent.rename(moved)
                original=moved/'payload.part';st.parent.mkdir(mode=0o700)
            st.write_bytes(b'fake')
            release.touch();actual,code,msg=read(proc)
            assert (actual,code)==(ident,1),(actual,code,msg)
            assert b'changed' in msg and not dest.exists() and original.read_bytes()==b'test' and st.read_bytes()==b'fake',msg
            call(proc,'scan','mtp:/99/2/7/11')
            proc.stdin.close();assert proc.wait(timeout=5)==0
        finally:
            if proc.poll() is None:proc.kill();proc.wait()
    # Qt's stage receipt also fences replacement before the worker opens it.
    proc=start()
    try:
        visit(proc);dest=p/'pre-admission-stage.bin';st=stage('pre-admission')
        old=st.parent.stat();identity=f"{old.st_dev}:{old.st_ino}"
        st.parent.rename(st.parent.with_name(st.parent.name+'-original'));st.parent.mkdir(mode=0o700)
        msg=call(proc,'get','mtp:/99/2/7/43',status=1,path=str(dest),stage=str(st),stageIdentity=identity)
        assert b'changed' in msg and not st.exists() and not dest.exists(),msg
        proc.stdin.close();assert proc.wait(timeout=5)==0
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    print('MTP_REGULAR_STAGE_SUBSTITUTION_PASS')
    proc=start(MYFM_MTP_FAIL_GET='1')
    try:
        visit(proc);dest=p/'failed.bin';st=stage('failed');call(proc,'get','mtp:/99/2/7/43',status=2,path=str(dest),stage=str(st));assert not dest.exists() and not st.exists();assert proc.wait(timeout=5)==0
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
    proc=start(MYFM_MTP_SLOW_GET='1')
    try:
        visit(proc);dest=p/'cancelled.bin';st=stage('cancelled');send(proc,'get','mtp:/99/2/7/43',path=str(dest),stage=str(st))
        import time
        until=time.monotonic()+2
        while not st.exists() and time.monotonic()<until:time.sleep(.01)
        assert st.exists();proc.terminate();assert proc.wait(timeout=5)==0;assert not dest.exists() and not st.exists()
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
print('Persistent MTP worker: one session, admitted handles, exact upload/readback, empty folder, stale rejection and cancelled/failed staging cleanup passed')
