#include <libmtp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>
typedef void (*emit_t)(void*,const char*,uint64_t,int64_t,uint32_t,uint32_t);
/* USB function transitions and the previous MTP close can briefly leave
 * the interface busy/not enumerated. Retry only acquisition of the exact
 * endpoint; never retry a get/put after the operation has begun. */
static void sleep_ms(unsigned ms){struct timespec delay={ms/1000,(long)(ms%1000)*1000000};while(nanosleep(&delay,&delay)<0&&errno==EINTR){}}
static LIBMTP_mtpdevice_t *open_requested(unsigned bus,unsigned dev){
 static const unsigned delays_ms[]={0,80,160,320,640};
 for(unsigned attempt=0;attempt<sizeof delays_ms/sizeof delays_ms[0];++attempt){
  if(delays_ms[attempt])sleep_ms(delays_ms[attempt]);
  LIBMTP_raw_device_t *raw=NULL;int count=0;
  int r=LIBMTP_Detect_Raw_Devices(&raw,&count);
  if(r){fprintf(stderr,"MTP raw detection attempt %u failed (%d)\n",attempt+1,r);free(raw);continue;}
  LIBMTP_mtpdevice_t *d=NULL;int found=0;
  for(int i=0;i<count;i++)if(raw[i].bus_location==bus&&raw[i].devnum==dev){found=1;d=LIBMTP_Open_Raw_Device_Uncached(raw+i);break;}
  free(raw);if(d)return d;
  fprintf(stderr,"MTP endpoint acquisition attempt %u: %s\n",attempt+1,found?"device open failed (busy or permission denied)":"requested USB endpoint absent");
 }
 return NULL;
}
/* PTP Data Expected means the device did not deliver the data phase of
 * GetObjectHandles. Get_Children supplies an explicit nonnegative count
 * for empty/success, unlike Get_Files_And_Folders which conflates NULL.
 * Reopen only this read-only error before collecting any child metadata.
 * The Rust caller publishes the accumulated rows only on complete success. */
static int data_expected(LIBMTP_error_t *error){
 for(;error;error=error->next)if(error->errornumber==LIBMTP_ERROR_PTP_LAYER&&error->error_text&&strstr(error->error_text,"PTP Data Expected"))return 1;
 return 0;
}
static int list_folder(LIBMTP_mtpdevice_t **device,unsigned bus,unsigned dev,unsigned storage,unsigned parent,emit_t emit,void *ctx){
 for(unsigned attempt=0;attempt<3;++attempt){
  LIBMTP_mtpdevice_t *d=*device;uint32_t *handles=NULL;
  int count=LIBMTP_Get_Children(d,storage,parent,&handles);
  LIBMTP_error_t *error=LIBMTP_Get_Errorstack(d);
  if(count<0&&data_expected(error)&&attempt<2){
   free(handles);LIBMTP_Dump_Errorstack(d);fprintf(stderr,"MTP read-only folder listing retry %u after PTP Data Expected\n",attempt+1);
   LIBMTP_Release_Device(d);*device=NULL;sleep_ms(attempt?350:150);
   d=open_requested(bus,dev);if(!d)return -1;*device=d;LIBMTP_Clear_Errorstack(d);continue;
  }
  if(count<0||(count>0&&!handles)){free(handles);return -1;}
  for(int i=0;i<count;i++){
   LIBMTP_file_t *f=LIBMTP_Get_Filemetadata(d,handles[i]);
   if(!f||f->item_id!=handles[i]||!f->filename){if(f)LIBMTP_destroy_file_t(f);free(handles);fputs("MTP child metadata missing/stale; no listing published\n",stderr);return -1;}
   emit(ctx,f->filename,f->filesize,f->modificationdate,f->filetype==LIBMTP_FILETYPE_FOLDER,f->item_id);LIBMTP_destroy_file_t(f);
  }
  free(handles);return 0;
 }
 return -1;
}
static int mtp_run_native(unsigned bus,unsigned dev,unsigned storage,unsigned parent,const char *op,const char *path,emit_t emit,void *ctx){
 LIBMTP_Init();
 if(!strcmp(op,"detect")){
  LIBMTP_raw_device_t *raw=NULL;int count=0;
  int r=LIBMTP_Detect_Raw_Devices(&raw,&count);
  if(r&&r!=LIBMTP_ERROR_NO_DEVICE_ATTACHED)fprintf(stderr,"MTP raw detection failed (%d)\n",r);
  for(int i=0;i<count;i++){char name[256];snprintf(name,sizeof name,"%s %s",raw[i].device_entry.vendor?raw[i].device_entry.vendor:"USB",raw[i].device_entry.product?raw[i].device_entry.product:"MTP");emit(ctx,name,raw[i].bus_location,raw[i].devnum,1,0);}
  free(raw);return 0;
 }
 LIBMTP_mtpdevice_t *d=open_requested(bus,dev);if(!d)return -1;
 int r;
 /* Opening an uncached device can leave nonfatal probe/metadata warnings.
  * Attribute only errors raised by the requested operation to its result. */
 LIBMTP_Clear_Errorstack(d);r=0;
 if(!strcmp(op,"list")){
 if(!storage){r=LIBMTP_Get_Storage(d,LIBMTP_STORAGE_SORTBY_NOTSORTED);if(!r)for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next)emit(ctx,s->StorageDescription?s->StorageDescription:"Storage",s->MaxCapacity,0,1,s->id);}
 else r=list_folder(&d,bus,dev,storage,parent,emit,ctx);
 }else if(!strcmp(op,"get")){int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0600);if(fd<0)r=-1;else{r=LIBMTP_Get_File_To_File_Descriptor(d,parent,fd,NULL,NULL);close(fd);if(r)unlink(path);}}
 else r=-1;
 if(d){if(LIBMTP_Get_Errorstack(d))LIBMTP_Dump_Errorstack(d);LIBMTP_Release_Device(d);}return r;
}

/* This CLI worker reserves stdout for Rust's packed listing/JSON protocol.
 * libmtp/libusb diagnostics sometimes go to stdout, even when detection
 * returns no device. Redirect the process-local descriptor only during the
 * synchronous call, then restore it before Rust emits the response. */
static int redirect_fd(int from,int to){int r;do{r=dup2(from,to);}while(r<0&&errno==EINTR);return r;}
int mtp_run(unsigned bus,unsigned dev,unsigned storage,unsigned parent,const char *op,const char *path,emit_t emit,void *ctx){
 if(fflush(stdout)==EOF)return -1;
 int saved=fcntl(STDOUT_FILENO,F_DUPFD_CLOEXEC,3);if(saved<0)return -1;
 if(redirect_fd(STDERR_FILENO,STDOUT_FILENO)<0){close(saved);return -1;}
 int result=mtp_run_native(bus,dev,storage,parent,op,path,emit,ctx);
 if(fflush(stdout)==EOF)result=-1;
 if(redirect_fd(saved,STDOUT_FILENO)<0)result=-1;
 close(saved);return result;
}

/* Long-lived GUI worker. The native handle belongs to one Rust session;
 * object IDs MUST NOT survive releasing it. No implicit reopen or retry. */
#include <signal.h>
static volatile sig_atomic_t session_cancelled;
static void session_signal(int sig){(void)sig;session_cancelled=1;}
typedef int (*session_progress_t)(void*,uint64_t,uint64_t);
struct transfer_progress {session_progress_t callback;void *ctx;};
static int session_progress(uint64_t const sent,uint64_t const total,void const *ctx){
 const struct transfer_progress *p=ctx;
 if(session_cancelled)return 1;
 return p&&p->callback?p->callback(p->ctx,sent,total):0;
}
/* Preview transfers have an independent hard byte ceiling, including when
 * the device metadata has no usable size. Check each chunk before writing;
 * the ordinary file-descriptor download path remains unbounded. */
#define PREVIEW_LIMIT (UINT64_C(8)*1024*1024*1024)
struct preview_sink {int fd;uint64_t count,limit;int exceeded,failed;};
static uint16_t preview_put(void*params,void*priv,uint32_t sendlen,unsigned char*data,uint32_t*putlen){
 (void)params;struct preview_sink*s=priv;*putlen=0;
 if(session_cancelled)return LIBMTP_HANDLER_RETURN_CANCEL;
 if(s->failed)return LIBMTP_HANDLER_RETURN_ERROR;
 if(s->exceeded||s->count>s->limit||sendlen>s->limit-s->count){s->exceeded=1;return LIBMTP_HANDLER_RETURN_CANCEL;}
 while(*putlen<sendlen){
  if(session_cancelled)return LIBMTP_HANDLER_RETURN_CANCEL;
  ssize_t n=write(s->fd,data+*putlen,sendlen-*putlen);
  if(n<0&&errno==EINTR)continue;
  if(n<=0){s->failed=1;return LIBMTP_HANDLER_RETURN_ERROR;}
  *putlen+=(uint32_t)n;s->count+=(uint64_t)n;
 }
 return LIBMTP_HANDLER_RETURN_OK;
}
void mtp_session_install_cancel(void){struct sigaction sa={0};sa.sa_handler=session_signal;sigemptyset(&sa.sa_mask);sigaction(SIGTERM,&sa,NULL);}
int mtp_session_cancelled(void){return session_cancelled!=0;}
/* The Rust worker duplicates protocol stdout once and redirects descriptor
 * 1 to stderr for the entire native session, including asynchronous diagnostics. */
void *mtp_session_open(unsigned bus,unsigned dev){
 LIBMTP_Init();LIBMTP_mtpdevice_t*d=open_requested(bus,dev);
 if(session_cancelled&&d){LIBMTP_Release_Device(d);return NULL;}return d;
}
void mtp_session_close(void *handle){if(handle)LIBMTP_Release_Device(handle);}
typedef int (*session_emit_t)(void*,const char*,uint64_t,int64_t,uint32_t,uint32_t);
static unsigned storage_access_flags(LIBMTP_mtpdevice_t*d,unsigned storage){
 for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next)if(s->id==storage){
  if(s->AccessCapability==1)return 128|4;
  if(s->AccessCapability==2)return 128;
  break;
 }
 return 0;
}
static unsigned normalize_parent(unsigned parent){return parent==0?LIBMTP_FILES_AND_FOLDERS_ROOT:parent;}
static int session_list(LIBMTP_mtpdevice_t*d,unsigned storage,unsigned parent,int strict,session_emit_t emit,void*ctx){
 if(!storage){
  int r=LIBMTP_Get_Storage(d,LIBMTP_STORAGE_SORTBY_NOTSORTED);
  if(!r)for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next){
   if(session_cancelled)return -2;
   if(emit(ctx,s->StorageDescription?s->StorageDescription:"Storage",s->MaxCapacity,0,1|storage_access_flags(d,s->id),s->id))return -1;
  }
  return r;
 }
 uint32_t*handles=NULL;int count=LIBMTP_Get_Children(d,storage,parent,&handles);
 if(count<0||(count>0&&!handles)||(strict&&count>100000)){free(handles);return -1;}
 for(int i=0;i<count;i++){
  if(session_cancelled){free(handles);return -2;}
  LIBMTP_file_t*f=LIBMTP_Get_Filemetadata(d,handles[i]);
  /* A transport call can return valid metadata after SIGTERM. Do not
   * start a preview frame for a listing the consumer has abandoned. */
  if(session_cancelled){if(f)LIBMTP_destroy_file_t(f);free(handles);return -2;}
  if(!f||f->item_id!=handles[i]||!f->filename||
     (strict&&(f->storage_id!=storage||normalize_parent(f->parent_id)!=normalize_parent(parent)))){
   if(f)LIBMTP_destroy_file_t(f);free(handles);fputs("MTP child metadata missing/stale; listing not published\n",stderr);return -1;
  }
  int stopped=emit(ctx,f->filename,f->filesize,f->modificationdate,(f->filetype==LIBMTP_FILETYPE_FOLDER)|storage_access_flags(d,storage),f->item_id);LIBMTP_destroy_file_t(f);if(stopped){free(handles);return -1;}
 }
 free(handles);return 0;
}
struct expected_object {const char *name;uint64_t size;int64_t mtime;uint32_t folder;};
/* Exact observable storage descriptor. Free-space counters are mutable
 * outcomes, never identity. NULL and empty descriptions are distinct. */
struct expected_storage {
 uint32_t id;uint16_t storage_type,filesystem_type,access;
 uint64_t capacity;const char *description,*volume;
};
typedef int (*storage_receipt_t)(void*,const struct expected_storage*);
static LIBMTP_devicestorage_t *session_storage_fresh(LIBMTP_mtpdevice_t*d,uint32_t id){
 if(!id||LIBMTP_Get_Storage(d,LIBMTP_STORAGE_SORTBY_NOTSORTED))return NULL;
 LIBMTP_devicestorage_t*result=NULL;
 for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next)if(s->id==id){
  if(result)return NULL;result=s;
 }
 if(!result||result->AccessCapability!=0||
   (result->StorageDescription&&strnlen(result->StorageDescription,4097)>4096)||
   (result->VolumeIdentifier&&strnlen(result->VolumeIdentifier,4097)>4096))return NULL;
 return result;
}
static int storage_failure(LIBMTP_mtpdevice_t*d,int otherwise){
 if(session_cancelled)return -2;
 for(LIBMTP_error_t*e=LIBMTP_Get_Errorstack(d);e;e=e->next)
  if(e->errornumber==LIBMTP_ERROR_PTP_LAYER||e->errornumber==LIBMTP_ERROR_USB_LAYER||e->errornumber==LIBMTP_ERROR_CONNECTING)return -2;
 return otherwise;
}
static int same_optional_text(const char*a,const char*b){return a&&b?!strcmp(a,b):a==b;}
static int session_storage_matches(LIBMTP_mtpdevice_t*d,const struct expected_storage*e){
 if(!e||session_cancelled)return 0;
 LIBMTP_devicestorage_t*s=session_storage_fresh(d,e->id);
 return s&&s->StorageType==e->storage_type&&s->FilesystemType==e->filesystem_type&&
    s->AccessCapability==e->access&&s->MaxCapacity==e->capacity&&
    same_optional_text(s->StorageDescription,e->description)&&same_optional_text(s->VolumeIdentifier,e->volume);
}
int mtp_session_storage_receipt(void*handle,uint32_t storage,storage_receipt_t emit,void*ctx){
 if(!handle||session_cancelled)return -2;
 LIBMTP_mtpdevice_t*d=handle;LIBMTP_Clear_Errorstack(d);
 LIBMTP_devicestorage_t*s=session_storage_fresh(d,storage);
 if(session_cancelled)return -2;
 if(!s||!emit)return storage_failure(d,-1);
 struct expected_storage value={s->id,s->StorageType,s->FilesystemType,s->AccessCapability,
    s->MaxCapacity,s->StorageDescription,s->VolumeIdentifier};
 return emit(ctx,&value)?-1:0;
}

/* Verify the device's own object identity immediately before a mutation.
 * Root parents are represented as either 0 or UINT32_MAX by devices. */
static LIBMTP_file_t *session_object(LIBMTP_mtpdevice_t*d,unsigned storage,unsigned id,unsigned parent,const struct expected_object *expected){
 if(!id||id==LIBMTP_FILES_AND_FOLDERS_ROOT)return NULL;
 LIBMTP_file_t*f=LIBMTP_Get_Filemetadata(d,id);
 if(!f||f->item_id!=id||f->storage_id!=storage||normalize_parent(f->parent_id)!=normalize_parent(parent)||!f->filename||
    (expected&&(strcmp(expected->name,f->filename)||expected->size!=f->filesize||expected->mtime!=(int64_t)f->modificationdate||
     expected->folder!=(uint32_t)(f->filetype==LIBMTP_FILETYPE_FOLDER)))){
  if(f)LIBMTP_destroy_file_t(f);return NULL;
 }
 return f;
}
static int session_folder_valid(LIBMTP_mtpdevice_t*d,unsigned storage,unsigned folder,unsigned parent,const struct expected_object*expected){
 if(folder==LIBMTP_FILES_AND_FOLDERS_ROOT)return 1;
 LIBMTP_file_t*f=session_object(d,storage,folder,parent,expected);if(!f)return 0;
 int valid=f->filetype==LIBMTP_FILETYPE_FOLDER;LIBMTP_destroy_file_t(f);return valid;
}
/* op: 0 list, 1 download, 2 upload, 3 mkdir, 4 rename, 5 delete,
 * 6 strict tree listing (every object must report its storage and parent),
 * 7 inspect a single exact storage/parent object without relisting siblings,
 * 8 bounded read-only preview of a pinned regular object.
 * -2 means the session is no longer safe (cancel/transport/PTP error).
 * -3 means a non-empty folder cannot be deleted. Never recursively delete.
 * Requests are never automatically repeated after an operation begins. */
int mtp_session_request(void *handle,unsigned storage,unsigned parent,unsigned op,int fd,const char *name,uint64_t size,unsigned expected_parent,const struct expected_object*expected,session_progress_t progress,void *progress_ctx,session_emit_t emit,void *ctx){
 if(!handle||session_cancelled)return -2;
 LIBMTP_mtpdevice_t*d=handle;LIBMTP_Clear_Errorstack(d);int r=-1;
 const struct transfer_progress transfer={progress,progress_ctx};
 unsigned access=storage_access_flags(d,storage);
 if((op>=2&&op<=4&&(access&128))||(op==5&&(access&4)))return -4;
 if(op==0||op==6)r=session_list(d,storage,parent,op==6,emit,ctx);
 else if(op==7){
  LIBMTP_file_t*f=session_object(d,storage,parent,expected_parent,expected);
  if(f){r=emit(ctx,f->filename,f->filesize,f->modificationdate,
    (f->filetype==LIBMTP_FILETYPE_FOLDER)|access,f->item_id);LIBMTP_destroy_file_t(f);}
 }
 else if(op==1&&fd>=0){
  if(!expected)r=LIBMTP_Get_File_To_File_Descriptor(d,parent,fd,session_progress,&transfer);
  else {LIBMTP_file_t*f=session_object(d,storage,parent,expected_parent,expected);
   if(f){int folder=f->filetype==LIBMTP_FILETYPE_FOLDER;LIBMTP_destroy_file_t(f);if(!folder)r=LIBMTP_Get_File_To_File_Descriptor(d,parent,fd,session_progress,&transfer);}
  }
 }
 else if(op==8&&fd>=0&&expected){
  LIBMTP_file_t*f=session_object(d,storage,parent,expected_parent,expected);
  if(f){int folder=f->filetype==LIBMTP_FILETYPE_FOLDER;LIBMTP_destroy_file_t(f);if(!folder){
   struct preview_sink sink={.fd=fd,.limit=PREVIEW_LIMIT};
   r=LIBMTP_Get_File_To_Handler(d,parent,preview_put,&sink,session_progress,&transfer);
   if(sink.exceeded)r=-5;else if(sink.failed)r=-1;
   else if(!r&&emit(ctx,expected->name,sink.count,expected->mtime,0,parent))r=-1;
  }}
 }
 else if(op==2&&fd>=0&&name&&session_folder_valid(d,storage,parent,expected_parent,expected)){
  LIBMTP_file_t*f=LIBMTP_new_file_t();
  if(f){f->filename=strdup(name);if(f->filename){
   /* libmtp Send_File_From_File_Descriptor wants parent_id=0 for root.
    * Create_Folder below instead requires LIBMTP_FILES_AND_FOLDERS_ROOT. */
   f->filesize=size;f->storage_id=storage;f->parent_id=parent==LIBMTP_FILES_AND_FOLDERS_ROOT?0:parent;f->filetype=LIBMTP_FILETYPE_UNKNOWN;
   r=LIBMTP_Send_File_From_File_Descriptor(d,fd,f,session_progress,&transfer);
   if(!r&&(!f->item_id||f->item_id==LIBMTP_FILES_AND_FOLDERS_ROOT||
       emit(ctx,name,size,0,0,f->item_id)))r=-1;
  }LIBMTP_destroy_file_t(f);}
 }
 else if(op==3&&name&&session_folder_valid(d,storage,parent,expected_parent,expected)){
  /* libmtp 1.1.23 Create_Folder explicitly uses 0xffffffff for the
   * storage root, unlike the file-upload metadata API. Keep storage explicit. */
  char*copy=strdup(name);if(copy){uint32_t id=LIBMTP_Create_Folder(d,copy,parent,storage);free(copy);r=id&&id!=LIBMTP_FILES_AND_FOLDERS_ROOT&&!emit(ctx,name,0,0,1,id)?0:-1;}
 }
 else if(op==4&&name){
  LIBMTP_file_t*f=session_object(d,storage,parent,expected_parent,expected);
  if(f){LIBMTP_destroy_file_t(f);char*copy=strdup(name);if(copy){r=LIBMTP_Set_Object_Filename(d,parent,copy);free(copy);}}
 }
 else if(op==5){
  LIBMTP_file_t*f=session_object(d,storage,parent,expected_parent,expected);
  if(f){int folder=f->filetype==LIBMTP_FILETYPE_FOLDER;LIBMTP_destroy_file_t(f);
   if(folder){uint32_t *children=NULL;int count=LIBMTP_Get_Children(d,storage,parent,&children);free(children);
    if(count>0)r=-3;else if(count==0&&!session_cancelled){
     /* Narrow the race: recheck the directory's exact identity after
      * observing emptiness. MTP still has no atomic delete-if-empty. */
     LIBMTP_file_t*again=session_object(d,storage,parent,expected_parent,expected);
     if(again){int same_folder=again->filetype==LIBMTP_FILETYPE_FOLDER;LIBMTP_destroy_file_t(again);
      if(same_folder&&!session_cancelled)r=LIBMTP_Delete_Object(d,parent);}
    }
   }else if(!session_cancelled)r=LIBMTP_Delete_Object(d,parent);
  }
 }
 LIBMTP_error_t*error=LIBMTP_Get_Errorstack(d);
 if(error){LIBMTP_Dump_Errorstack(d);if(r)for(;error;error=error->next)if(error->errornumber==LIBMTP_ERROR_PTP_LAYER||error->errornumber==LIBMTP_ERROR_USB_LAYER||error->errornumber==LIBMTP_ERROR_CONNECTING){r=-2;break;}}
 if(session_cancelled)r=-2;fflush(stdout);return r;
}

/* The checked upload path supplies the pre-choice volume descriptor
 * and a pre-choice or transaction-owned exact folder receipt. It cannot
 * fall through to a path-only PUT. Old explicit Paste remains unchanged. */
int mtp_session_request_storage_checked(void *handle,unsigned storage,unsigned parent,unsigned op,int fd,const char *name,uint64_t size,unsigned expected_parent,const struct expected_object*expected,const struct expected_storage*volume,session_progress_t progress,void *progress_ctx,session_emit_t emit,void *ctx){
 if(!handle||session_cancelled)return -2;
 if((op!=2&&op!=3)||!volume||volume->id!=storage||
    (parent!=LIBMTP_FILES_AND_FOLDERS_ROOT&&(!expected||!expected->folder)))return -1;
 LIBMTP_mtpdevice_t*d=handle;LIBMTP_Clear_Errorstack(d);
 if(!session_storage_matches(d,volume))return storage_failure(d,-4);
 return mtp_session_request(handle,storage,parent,op,fd,name,size,expected_parent,expected,progress,progress_ctx,emit,ctx);
}
