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
 else if(!strcmp(op,"put")){int fd=open(path,O_RDONLY|O_NONBLOCK);struct stat st;if(fd<0||fstat(fd,&st)||!S_ISREG(st.st_mode)){if(fd>=0)close(fd);r=-1;}else{LIBMTP_file_t*f=LIBMTP_new_file_t();const char*name=strrchr(path,'/');f->filename=strdup(name?name+1:path);f->filesize=st.st_size;f->storage_id=storage;f->parent_id=parent==LIBMTP_FILES_AND_FOLDERS_ROOT?0:parent;f->filetype=LIBMTP_FILETYPE_UNKNOWN;r=LIBMTP_Send_File_From_File_Descriptor(d,fd,f,NULL,NULL);LIBMTP_destroy_file_t(f);close(fd);}}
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
static int session_progress(uint64_t const sent,uint64_t const total,void const *ctx){(void)sent;(void)total;(void)ctx;return session_cancelled!=0;}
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
static int session_list(LIBMTP_mtpdevice_t*d,unsigned storage,unsigned parent,session_emit_t emit,void*ctx){
 if(!storage){int r=LIBMTP_Get_Storage(d,LIBMTP_STORAGE_SORTBY_NOTSORTED);if(!r)for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next)if(emit(ctx,s->StorageDescription?s->StorageDescription:"Storage",s->MaxCapacity,0,1,s->id))return -1;return r;}
 uint32_t*handles=NULL;int count=LIBMTP_Get_Children(d,storage,parent,&handles);
 if(count<0||(count>0&&!handles)){free(handles);return -1;}
 for(int i=0;i<count;i++){
  if(session_cancelled){free(handles);return -2;}
  LIBMTP_file_t*f=LIBMTP_Get_Filemetadata(d,handles[i]);
  if(!f||f->item_id!=handles[i]||!f->filename){if(f)LIBMTP_destroy_file_t(f);free(handles);fputs("MTP child metadata missing/stale; listing not published\n",stderr);return -1;}
  int stopped=emit(ctx,f->filename,f->filesize,f->modificationdate,f->filetype==LIBMTP_FILETYPE_FOLDER,f->item_id);LIBMTP_destroy_file_t(f);if(stopped){free(handles);return -1;}
 }
 free(handles);return 0;
}
/* op: 0 list, 1 download into Rust-owned fd, 2 upload from Rust-owned fd.
 * -2 means the session is no longer safe to use (cancel/transport/PTP error).
 * Neither upload nor download is automatically repeated. */
int mtp_session_request(void *handle,unsigned storage,unsigned parent,unsigned op,int fd,const char *name,uint64_t size,session_emit_t emit,void *ctx){
 if(!handle||session_cancelled)return -2;
 LIBMTP_mtpdevice_t*d=handle;LIBMTP_Clear_Errorstack(d);int r=-1;
 if(op==0)r=session_list(d,storage,parent,emit,ctx);
 else if(op==1&&fd>=0)r=LIBMTP_Get_File_To_File_Descriptor(d,parent,fd,session_progress,NULL);
 else if(op==2&&fd>=0&&name){LIBMTP_file_t*f=LIBMTP_new_file_t();if(f){f->filename=strdup(name);if(f->filename){f->filesize=size;f->storage_id=storage;f->parent_id=parent==LIBMTP_FILES_AND_FOLDERS_ROOT?0:parent;f->filetype=LIBMTP_FILETYPE_UNKNOWN;r=LIBMTP_Send_File_From_File_Descriptor(d,fd,f,session_progress,NULL);}LIBMTP_destroy_file_t(f);}}
 LIBMTP_error_t*error=LIBMTP_Get_Errorstack(d);
 if(error){LIBMTP_Dump_Errorstack(d);if(r)for(;error;error=error->next)if(error->errornumber==LIBMTP_ERROR_PTP_LAYER||error->errornumber==LIBMTP_ERROR_USB_LAYER||error->errornumber==LIBMTP_ERROR_CONNECTING){r=-2;break;}}
 if(session_cancelled)r=-2;fflush(stdout);return r;
}
