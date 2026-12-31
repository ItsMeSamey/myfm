/* Synthetic in-memory libmtp device. All device discovery/open calls are
 * intercepted; the only external writes are to the test-owned audit and
 * optional mutation-control paths. The mock intentionally permits duplicate
 * names, so no-overwrite must be enforced by the real worker, not this mock. */
#include <libmtp.h>
#include <errno.h>
#include <signal.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ROOT UINT32_MAX
#define MAX_OBJECTS 48
#define DATA_CAP 16384
struct object {
    uint32_t id, storage, parent;
    int folder, alive;
    time_t mtime;
    char name[256];
    size_t size;
    unsigned char data[DATA_CAP];
};
static struct object items[MAX_OBJECTS];
static size_t count;
static uint32_t next_id=100;
static int opened,closed;
static LIBMTP_error_t last_error;
static int failed;
static int drop_storage_change,drop_readonly,drop_free_change;
static void drop_external_change(void);

static void audit(const char *fmt,...) {
    const char *path=getenv("MYFM_MTP_RW_LOG");
    if(!path)abort();
    FILE *out=fopen(path,"a");if(!out)abort();
    va_list args;va_start(args,fmt);vfprintf(out,fmt,args);va_end(args);
    fputc('\n',out);fclose(out);
}
static int mode(const char *name) {const char *v=getenv("MYFM_MTP_RW_MODE");return v&&!strcmp(v,name);}
static uint32_t parent_id(uint32_t parent){return parent==0?ROOT:parent;}
static struct object *find(uint32_t id){for(size_t i=0;i<count;i++)if(items[i].alive&&items[i].id==id)return &items[i];return NULL;}
static struct object *add(uint32_t id,uint32_t storage,uint32_t parent,const char *name,int folder,const void *bytes,size_t size){
    if(count==MAX_OBJECTS||strlen(name)>=sizeof(items[0].name)||size>DATA_CAP)abort();
    struct object *x=&items[count++];x->id=id;x->storage=storage;x->parent=parent_id(parent);x->folder=folder;x->alive=1;x->mtime=1700000000;
    strcpy(x->name,name);x->size=size;if(size)memcpy(x->data,bytes,size);return x;
}
static int fail(LIBMTP_error_number_t e){failed=1;last_error.errornumber=e;last_error.error_text="synthetic MTP failure";last_error.next=NULL;return -1;}
/* Simulate an external device change after UI admission, before the next
 * native observation. The file is owned by the test, never by the user. */
static void external_change(void){
    drop_external_change();
    const char *path=getenv("MYFM_MTP_RW_CONTROL");if(!path)return;
    FILE *in=fopen(path,"r");if(!in)return;
    char command[64]={0};if(!fgets(command,sizeof(command),in))command[0]=0;fclose(in);unlink(path);
    if(!strncmp(command,"replace43",9)){
        struct object*x=find(43);if(!x)abort();strcpy(x->name,"replacement.bin");x->mtime++;x->size=11;memcpy(x->data,"replacement",11);audit("external replace43");
    }else if(!strncmp(command,"move43",6)){
        struct object*x=find(43);if(!x)abort();x->parent=12;x->mtime++;audit("external move43");
    }else abort();
}
/* Separate exact checked-drop controls: old fixture behavior unchanged. */
static void drop_external_change(void){
 const char*path=getenv("MYFM_MTP_DROP_CONTROL");if(!path)return;
 FILE*in=fopen(path,"r");if(!in)return;char command[256]={0};
 if(!fgets(command,sizeof(command),in))command[0]=0;fclose(in);unlink(path);
 command[strcspn(command,"\n")]=0;
 if(!strcmp(command,"storage-change"))drop_storage_change=1;
 else if(!strcmp(command,"storage-readonly"))drop_readonly=1;
 else if(!strcmp(command,"free-change"))drop_free_change=1;
 else if(!strcmp(command,"delay-storage")){
  const char*release=getenv("MYFM_MTP_DROP_RELEASE");if(!release)abort();
  audit("drop storage blocked");
  for(int i=0;i<1000&&access(release,F_OK)!=0;i++)usleep(10000);
  if(access(release,F_OK)!=0)abort();
 }
 else if(!strcmp(command,"replace11")){struct object*x=find(11);if(!x)abort();strcpy(x->name,"replacement-owned");x->mtime++;}
 else if(!strcmp(command,"replace14")){struct object*x=find(14);if(!x)abort();strcpy(x->name,"replacement-nested");x->mtime++;}
 else if(!strncmp(command,"collision:",10))add(next_id++,7,11,command+10,0,"independent",11);
 else abort();
 audit("drop external %s",command);
}
void LIBMTP_Init(void){puts("synthetic MTP init diagnostic");}
LIBMTP_error_number_t LIBMTP_Detect_Raw_Devices(LIBMTP_raw_device_t **raw,int *n){
    *raw=calloc(1,sizeof(**raw));if(!*raw)abort();*n=1;(*raw)->bus_location=99;(*raw)->devnum=2;return LIBMTP_ERROR_NONE;
}
LIBMTP_mtpdevice_t *LIBMTP_Open_Raw_Device_Uncached(LIBMTP_raw_device_t *raw){
    if(!raw||raw->bus_location!=99||raw->devnum!=2||++opened!=1)return NULL;
    audit("open");
    add(11,7,ROOT,"Owned",1,NULL,0);add(12,7,ROOT,"Other",1,NULL,0);
    add(13,7,11,"Empty",1,NULL,0);add(14,7,11,"Nested",1,NULL,0);
    add(43,7,11,"Existing.bin",0,"existing",8);add(44,7,11,"other.txt",0,"other",5);
    if(mode("preview-empty"))find(43)->size=0;
    add(51,7,14,"nested-keep.bin",0,"keep",4);add(52,7,12,"outside-keep.bin",0,"outside",7);
    add(60,8,ROOT,"Other storage keep",0,"foreign",7);
    return calloc(1,sizeof(LIBMTP_mtpdevice_t));
}
void LIBMTP_Release_Device(LIBMTP_mtpdevice_t*d){
    if(++closed!=1)abort();audit("close");
    LIBMTP_devicestorage_t*s=d->storage;while(s){LIBMTP_devicestorage_t*n=s->next;free(s);s=n;}free(d);
}
void LIBMTP_Clear_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;failed=0;}
LIBMTP_error_t *LIBMTP_Get_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;return failed?&last_error:NULL;}
void LIBMTP_Dump_Errorstack(LIBMTP_mtpdevice_t*d){(void)d;puts("synthetic native failure");}
int LIBMTP_Get_Storage(LIBMTP_mtpdevice_t*d,int sort){
    (void)sort;drop_external_change();if(!d->storage){
        d->storage=calloc(1,sizeof(*d->storage));d->storage->next=calloc(1,sizeof(*d->storage));
        LIBMTP_devicestorage_t*a=d->storage,*b=a->next;
        a->id=7;a->StorageDescription="Fixture writable";a->MaxCapacity=1000000;a->FreeSpaceInBytes=900000;a->AccessCapability=0;
        b->id=8;b->StorageDescription="Fixture read-only";b->MaxCapacity=1000000;b->FreeSpaceInBytes=900000;b->AccessCapability=1;b->prev=a;
    }
    if(mode("cancel-in-storage")){audit("storage-cancel");raise(SIGTERM);}
    if(drop_storage_change)d->storage->VolumeIdentifier="replacement-volume";
    if(drop_readonly)d->storage->AccessCapability=1;
    if(drop_free_change)d->storage->FreeSpaceInBytes=800000;
    return 0;
}
int LIBMTP_Get_Children(LIBMTP_mtpdevice_t*d,uint32_t storage,uint32_t parent,uint32_t**handles){
    (void)d;external_change();*handles=NULL;parent=parent_id(parent);
    if(storage!=7&&storage!=8)return fail(LIBMTP_ERROR_GENERAL);
    if(parent!=ROOT){struct object*x=find(parent);if(!x||!x->folder||x->storage!=storage)return fail(LIBMTP_ERROR_GENERAL);}
    size_t n=0;for(size_t i=0;i<count;i++)if(items[i].alive&&items[i].storage==storage&&items[i].parent==parent)n++;
    if(!n)return 0;*handles=malloc(n*sizeof(uint32_t));if(!*handles)abort();
    size_t out=0;for(size_t i=0;i<count;i++)if(items[i].alive&&items[i].storage==storage&&items[i].parent==parent)(*handles)[out++]=items[i].id;
    return (int)n;
}
LIBMTP_file_t *LIBMTP_new_file_t(void){return calloc(1,sizeof(LIBMTP_file_t));}
void LIBMTP_destroy_file_t(LIBMTP_file_t*f){free(f->filename);free(f);}
LIBMTP_file_t *LIBMTP_Get_Filemetadata(LIBMTP_mtpdevice_t*d,uint32_t id){
    (void)d;external_change();struct object*x=find(id);if(!x)return NULL;
    if(id==13&&mode("cancel-in-metadata")){audit("metadata-cancel");raise(SIGTERM);}
    if(id==14&&(mode("delayed-listing")||mode("failed-listing"))){
        const char*release=getenv("MYFM_MTP_RW_LIST_RELEASE");if(!release)abort();
        audit("listing-second-row-blocked");
        for(int i=0;i<1000&&access(release,F_OK)!=0;i++)usleep(10000);
        if(access(release,F_OK)!=0||mode("failed-listing")){fail(LIBMTP_ERROR_GENERAL);return NULL;}
    }
    LIBMTP_file_t*f=LIBMTP_new_file_t();if(!f)abort();f->item_id=id;f->storage_id=x->storage;
    f->parent_id=x->parent==ROOT?0:x->parent;f->filename=strdup(x->name);f->filetype=x->folder?LIBMTP_FILETYPE_FOLDER:LIBMTP_FILETYPE_UNKNOWN;f->filesize=id==43&&mode("preview-unknown")?0:x->size;f->modificationdate=x->mtime;return f;
}
static int valid_parent(uint32_t storage,uint32_t parent){
    if(parent_id(parent)==ROOT)return storage==7;
    struct object*x=find(parent);return x&&x->folder&&x->storage==storage&&storage==7;
}
int LIBMTP_Send_File_From_File_Descriptor(LIBMTP_mtpdevice_t*d,int fd,LIBMTP_file_t*f,LIBMTP_progressfunc_t cb,void const*ctx){
    (void)d;external_change();audit("put-attempt %u %u %s",f->storage_id,f->parent_id,f->filename);
    /* The descriptor-upload API uses zero for root; reject the folder API
     * sentinel here rather than normalizing away an ABI mismatch. */
    if(f->parent_id==ROOT||!valid_parent(f->storage_id,f->parent_id)||f->filesize>DATA_CAP)return fail(LIBMTP_ERROR_GENERAL);
    if(mode("disconnect-put")){audit("put-disconnect");return fail(LIBMTP_ERROR_USB_LAYER);}
    if(mode("cancel-put")){
        for(int i=0;i<250;i++){if(cb&&cb((uint64_t)i,250,ctx)){audit("put-cancelled");return fail(LIBMTP_ERROR_CANCELLED);}usleep(10000);}
        return fail(LIBMTP_ERROR_GENERAL);
    }
    unsigned char buffer[DATA_CAP];size_t n=0;
    while(n<(size_t)f->filesize){size_t want=(size_t)f->filesize-n;if(want>1024)want=1024;ssize_t got=read(fd,buffer+n,want);if(got<0&&errno==EINTR)continue;if(got<=0)return fail(LIBMTP_ERROR_GENERAL);n+=(size_t)got;
        if(mode("progress-put"))usleep(30000);
        if(cb&&cb(n,f->filesize,ctx)){audit("put-cancelled");return fail(LIBMTP_ERROR_CANCELLED);}
    }
    if(mode("short-put")){if(n)n--;}
    if(mode("late-collision-put"))add(next_id++,f->storage_id,f->parent_id,f->filename,0,"independent",11);
    struct object*x=add(next_id++,f->storage_id,f->parent_id,f->filename,0,buffer,n);f->item_id=x->id;
    audit("put-committed %u",x->id);
    if(mode("drop-parent-touch")&&parent_id(f->parent_id)!=ROOT){struct object*p=find(f->parent_id);if(p)p->mtime++;}
    if(mode("metadata-after-put")){audit("put-metadata-failed");return fail(LIBMTP_ERROR_GENERAL);}
    return 0;
}
int LIBMTP_Get_File_To_File_Descriptor(LIBMTP_mtpdevice_t*d,uint32_t id,int fd,LIBMTP_progressfunc_t cb,void const*ctx){
    (void)d;external_change();audit("get-attempt %u",id);struct object*x=find(id);if(!x||x->folder)return fail(LIBMTP_ERROR_GENERAL);
    size_t done=0;while(done<x->size){ssize_t w=write(fd,x->data+done,x->size-done);if(w<0&&errno==EINTR)continue;if(w<=0)return fail(LIBMTP_ERROR_GENERAL);done+=(size_t)w;if(cb&&cb(done,x->size,ctx))return fail(LIBMTP_ERROR_CANCELLED);}return 0;
}
int LIBMTP_Get_File_To_Handler(LIBMTP_mtpdevice_t*d,uint32_t id,MTPDataPutFunc put,void*priv,LIBMTP_progressfunc_t cb,void const*ctx){
    (void)d;external_change();audit("preview-attempt %u",id);struct object*x=find(id);if(!x||x->folder)return fail(LIBMTP_ERROR_GENERAL);
    size_t done=0;while(done<x->size){uint32_t chunk=(uint32_t)(x->size-done);if(chunk>3)chunk=3;uint32_t n=0;
        uint16_t status=put(NULL,priv,chunk,x->data+done,&n);
        if(status!=LIBMTP_HANDLER_RETURN_OK||n!=chunk)return fail(status==LIBMTP_HANDLER_RETURN_CANCEL?LIBMTP_ERROR_CANCELLED:LIBMTP_ERROR_GENERAL);
        done+=n;if(cb&&cb(done,x->size,ctx))return fail(LIBMTP_ERROR_CANCELLED);
    }if(mode("preview-short"))return fail(LIBMTP_ERROR_GENERAL);return 0;
}
uint32_t LIBMTP_Create_Folder(LIBMTP_mtpdevice_t*d,char*name,uint32_t parent,uint32_t storage){
    (void)d;external_change();audit("mkdir-attempt %u %u %s",storage,parent,name);
    /* LIBMTP_Create_Folder requires 0xffffffff for root, unlike
     * descriptor upload. Redmi rejects zero with Invalid Object Handle. */
    if(parent==0||!valid_parent(storage,parent)){fail(LIBMTP_ERROR_GENERAL);return 0;}
    struct object*x=add(next_id++,storage,parent,name,1,NULL,0);audit("mkdir-committed %u",x->id);if(mode("drop-parent-touch")&&parent!=ROOT){struct object*p=find(parent);if(p)p->mtime++;}return x->id;
}
static int rename_object(uint32_t id,const char*name){external_change();audit("rename-attempt %u %s",id,name);struct object*x=find(id);if(!x||x->storage!=7||strlen(name)>=sizeof(x->name))return fail(LIBMTP_ERROR_GENERAL);strcpy(x->name,name);x->mtime++;audit("rename-committed %u",id);return 0;}
int LIBMTP_Set_Object_Filename(LIBMTP_mtpdevice_t*d,uint32_t id,char*name){(void)d;return rename_object(id,name);}
int LIBMTP_Set_File_Name(LIBMTP_mtpdevice_t*d,LIBMTP_file_t*f,const char*name){(void)d;return rename_object(f->item_id,name);}
int LIBMTP_Delete_Object(LIBMTP_mtpdevice_t*d,uint32_t id){
    (void)d;external_change();audit("delete-attempt %u",id);struct object*x=find(id);if(!x||x->storage!=7)return fail(LIBMTP_ERROR_GENERAL);
    /* A destructive device may recursively remove children. Real worker
     * must reject non-empty folders before invoking this operation. */
    for(size_t i=0;i<count;i++)if(items[i].alive&&items[i].parent==id&&items[i].storage==x->storage)items[i].alive=0;
    x->alive=0;audit("delete-committed %u",id);return 0;
}
