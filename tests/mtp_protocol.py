"""The native libmtp worker must never mix diagnostics into its wire format."""
import json, os, pathlib, struct, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
core = root/'target/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp', prefix='mtp-protocol-') as d:
    p = pathlib.Path(d)
    source = p/'noise.c'
    source.write_text(r'''
#include <libmtp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
void LIBMTP_Init(void) { printf("libmtp buffered initialization diagnostic\n"); }
static int detects,opens;
LIBMTP_error_number_t LIBMTP_Detect_Raw_Devices(LIBMTP_raw_device_t **raw, int *count) {
    const char msg[]="native diagnostic through fd1\n";
    write(1,msg,sizeof(msg)-1);
    *raw=NULL;*count=0;
    if(getenv("MYFM_MTP_NO_DEVICE")||(getenv("MYFM_MTP_TRANSIENT")&&detects++<2))return LIBMTP_ERROR_NO_DEVICE_ATTACHED;
    *raw=calloc(1,sizeof(**raw));*count=1;
    (*raw)->bus_location=99;(*raw)->devnum=3;
    (*raw)->device_entry.vendor="Fixture";(*raw)->device_entry.product="MTP";
    return LIBMTP_ERROR_NONE;
}
static int pending_error,list_calls;
static LIBMTP_error_t dummy_error;
LIBMTP_mtpdevice_t *LIBMTP_Open_Raw_Device_Uncached(LIBMTP_raw_device_t *raw) {
    (void)raw;pending_error=1;printf("native open diagnostic\n");if(getenv("MYFM_MTP_TRANSIENT")&&opens++==0)return NULL;return calloc(1,sizeof(LIBMTP_mtpdevice_t));
}
int LIBMTP_Get_Storage(LIBMTP_mtpdevice_t *d,int const sort) {
    (void)sort;puts("native listing diagnostic");d->storage=calloc(1,sizeof(*d->storage));
    d->storage->id=7;d->storage->MaxCapacity=12345;d->storage->StorageDescription="Owned fixture";return 0;
}
int LIBMTP_Get_Children(LIBMTP_mtpdevice_t *d,uint32_t storage,uint32_t parent,uint32_t **handles){
    (void)d;(void)storage;(void)parent;*handles=NULL;
    if(getenv("MYFM_MTP_LIST_ERROR")){pending_error=1;dummy_error.errornumber=LIBMTP_ERROR_GENERAL;return -1;}
    if(getenv("MYFM_MTP_PTP_ALWAYS")||(getenv("MYFM_MTP_PTP_ONCE")&&list_calls++==0)){pending_error=1;dummy_error.errornumber=LIBMTP_ERROR_PTP_LAYER;dummy_error.error_text="Error 02fe: PTP Data Expected";return -1;}
    if(getenv("MYFM_MTP_POPULATED")||getenv("MYFM_MTP_STALE")){*handles=malloc(2*sizeof(uint32_t));(*handles)[0]=43;(*handles)[1]=44;return 2;}
    return 0;
}
LIBMTP_file_t *LIBMTP_Get_Filemetadata(LIBMTP_mtpdevice_t *d,uint32_t id){
    (void)d;if(id==44&&getenv("MYFM_MTP_STALE"))return NULL;
    LIBMTP_file_t *f=calloc(1,sizeof(*f));f->item_id=id;f->filename=strdup(id==43?"日本語.txt":"owned-folder");f->filesize=id==43?123:0;f->filetype=id==43?LIBMTP_FILETYPE_TEXT:LIBMTP_FILETYPE_FOLDER;return f;
}
void LIBMTP_destroy_file_t(LIBMTP_file_t *f){free(f->filename);free(f);}
void LIBMTP_Clear_Errorstack(LIBMTP_mtpdevice_t *d){(void)d;pending_error=0;}
LIBMTP_error_t *LIBMTP_Get_Errorstack(LIBMTP_mtpdevice_t *d){(void)d;return pending_error?&dummy_error:NULL;}
void LIBMTP_Dump_Errorstack(LIBMTP_mtpdevice_t *d){(void)d;puts("new native listing error");}
void LIBMTP_Release_Device(LIBMTP_mtpdevice_t *d){free(d->storage);free(d);puts("native close diagnostic");}
''')
    so = p/'noise.so'
    subprocess.run(['cc','-shared','-fPIC',str(source),'-o',str(so)],check=True)
    env = dict(os.environ,LD_PRELOAD=str(so))
    def run(*args,missing=False):
        e = dict(env)
        if missing:e['MYFM_MTP_NO_DEVICE']='1'
        r=subprocess.run([core,"--core",*args],env=e,capture_output=True,timeout=5)
        assert r.returncode==0,r.stderr
        assert b'buffered initialization diagnostic' in r.stderr and b'diagnostic through fd1' in r.stderr,r.stderr
        return r
    assert json.loads(run('mtp-detect',missing=True).stdout)==[]
    assert json.loads(run('mtp-detect').stdout)[0]['mount']=='mtp:/99/3'
    r=run('scan','mtp:/99/3')
    assert b'native listing diagnostic' in r.stderr and b'native close diagnostic' in r.stderr,r.stderr
    assert struct.unpack_from('<I',r.stdout)==(1,)
    assert struct.unpack_from('<QqIIII',r.stdout,4)==(12345,0,0,13,1,7)
    assert r.stdout[36:]==b'Owned fixture',r.stdout
    transient=subprocess.run([core,"--core",'scan','mtp:/99/3'],env=dict(env,MYFM_MTP_TRANSIENT='1'),capture_output=True,timeout=5)
    assert transient.returncode==0 and transient.stdout==r.stdout and transient.stderr.count(b'native listing diagnostic')==1,transient
    assert b'raw detection attempt 1 failed' in transient.stderr and b'device open failed' in transient.stderr,transient.stderr
    assert run('scan','mtp:/99/3/7/42').stdout==b'\0'*4 # no stale open warning becomes false failure
    recovered=subprocess.run([core,"--core",'scan','mtp:/99/3/7/42'],env=dict(env,MYFM_MTP_PTP_ONCE='1'),capture_output=True,timeout=5)
    assert recovered.returncode==0 and recovered.stdout==b'\0'*4 and recovered.stderr.count(b'folder listing retry')==1,recovered
    exhausted=subprocess.run([core,"--core",'scan','mtp:/99/3/7/42'],env=dict(env,MYFM_MTP_PTP_ALWAYS='1'),capture_output=True,timeout=5)
    assert exhausted.returncode!=0 and exhausted.stdout==b'' and exhausted.stderr.count(b'folder listing retry')==2,exhausted
    filled=subprocess.run([core,"--core",'scan','mtp:/99/3/7/42'],env=dict(env,MYFM_MTP_POPULATED='1'),capture_output=True,timeout=5)
    assert filled.returncode==0 and struct.unpack_from('<I',filled.stdout)==(2,),filled
    assert filled.stdout[68:]=='日本語.txtowned-folder'.encode(),filled.stdout
    assert struct.unpack_from('<QqIIII',filled.stdout,4)==(123,0,0,len('日本語.txt'.encode()),0,43)
    stale=subprocess.run([core,"--core",'scan','mtp:/99/3/7/42'],env=dict(env,MYFM_MTP_STALE='1'),capture_output=True,timeout=5)
    assert stale.returncode!=0 and stale.stdout==b'' and b'metadata missing/stale' in stale.stderr,stale
    failed=subprocess.run([core,"--core",'scan','mtp:/99/3/7/42'],env=dict(env,MYFM_MTP_LIST_ERROR='1'),capture_output=True,timeout=5)
    assert failed.returncode!=0 and failed.stdout==b'' and b'new native listing error' in failed.stderr,failed
print('Native MTP diagnostics isolated from exact JSON and binary listing protocol')
