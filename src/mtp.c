#include <libmtp.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
typedef void (*emit_t)(void*,const char*,uint64_t,int64_t,uint32_t,uint32_t);
int mtp_run(unsigned bus,unsigned dev,unsigned storage,unsigned parent,const char *op,const char *path,emit_t emit,void *ctx){
 LIBMTP_Init();LIBMTP_raw_device_t *raw=NULL;int count=0;
 int r=LIBMTP_Detect_Raw_Devices(&raw,&count);
 if(!strcmp(op,"detect")){
 for(int i=0;i<count;i++){char name[256];snprintf(name,sizeof name,"%s %s",raw[i].device_entry.vendor?raw[i].device_entry.vendor:"USB",raw[i].device_entry.product?raw[i].device_entry.product:"MTP");emit(ctx,name,raw[i].bus_location,raw[i].devnum,1,0);}
 free(raw);return 0;}
 if(r){free(raw);return -1;}
 LIBMTP_mtpdevice_t *d=NULL;for(int i=0;i<count;i++)if(raw[i].bus_location==bus&&raw[i].devnum==dev){d=LIBMTP_Open_Raw_Device_Uncached(raw+i);break;}free(raw);if(!d)return -1;
 r=0;
 if(!strcmp(op,"list")){
 if(!storage){r=LIBMTP_Get_Storage(d,LIBMTP_STORAGE_SORTBY_NOTSORTED);if(!r)for(LIBMTP_devicestorage_t*s=d->storage;s;s=s->next)emit(ctx,s->StorageDescription?s->StorageDescription:"Storage",s->MaxCapacity,0,1,s->id);}
 else {LIBMTP_file_t*f=LIBMTP_Get_Files_And_Folders(d,storage,parent);if(!f&&LIBMTP_Get_Errorstack(d))r=-1;while(f){LIBMTP_file_t*n=f->next;emit(ctx,f->filename?f->filename:"Unnamed",f->filesize,f->modificationdate,f->filetype==LIBMTP_FILETYPE_FOLDER,f->item_id);LIBMTP_destroy_file_t(f);f=n;}}
 }else if(!strcmp(op,"get")){int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0600);if(fd<0)r=-1;else{r=LIBMTP_Get_File_To_File_Descriptor(d,parent,fd,NULL,NULL);close(fd);if(r)unlink(path);}}
 else if(!strcmp(op,"put")){int fd=open(path,O_RDONLY|O_NONBLOCK);struct stat st;if(fd<0||fstat(fd,&st)||!S_ISREG(st.st_mode)){if(fd>=0)close(fd);r=-1;}else{LIBMTP_file_t*f=LIBMTP_new_file_t();const char*name=strrchr(path,'/');f->filename=strdup(name?name+1:path);f->filesize=st.st_size;f->storage_id=storage;f->parent_id=parent==LIBMTP_FILES_AND_FOLDERS_ROOT?0:parent;f->filetype=LIBMTP_FILETYPE_UNKNOWN;r=LIBMTP_Send_File_From_File_Descriptor(d,fd,f,NULL,NULL);LIBMTP_destroy_file_t(f);close(fd);}}
 else r=-1;
 LIBMTP_Release_Device(d);return r;
}
