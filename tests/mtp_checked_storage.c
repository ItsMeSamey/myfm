/* Actual production C gate, synthetic libmtp calls. No USB device. */
#define LIBMTP_Get_Storage fixture_get_storage
#define LIBMTP_Get_Filemetadata fixture_get_metadata
#define LIBMTP_Send_File_From_File_Descriptor fixture_send
#define LIBMTP_Create_Folder fixture_create
#define LIBMTP_Get_Errorstack fixture_errors
#define LIBMTP_Clear_Errorstack fixture_clear
#define LIBMTP_Dump_Errorstack fixture_dump
#include "../src/mtp.c"
#include <assert.h>
static int sends,folders,queries,folder_queries,fail_storage;
static const char *folder_name="destination";
static uint32_t folder_parent_id=11;
static int64_t folder_mtime=42;
static LIBMTP_error_t lost;
int fixture_get_storage(LIBMTP_mtpdevice_t*d,int sort){(void)d;(void)sort;queries++;return fail_storage?-1:0;}
LIBMTP_error_t *fixture_errors(LIBMTP_mtpdevice_t*d){(void)d;return fail_storage==2?&lost:NULL;}
void fixture_clear(LIBMTP_mtpdevice_t*d){(void)d;}
void fixture_dump(LIBMTP_mtpdevice_t*d){(void)d;}
LIBMTP_file_t *fixture_get_metadata(LIBMTP_mtpdevice_t*d,uint32_t id){
 (void)d;folder_queries++;if(id!=22)return NULL;
 LIBMTP_file_t*f=LIBMTP_new_file_t();assert(f);
 f->item_id=id;f->storage_id=5;f->parent_id=folder_parent_id;f->filename=strdup(folder_name);
 f->filetype=LIBMTP_FILETYPE_FOLDER;f->modificationdate=folder_mtime;return f;
}
int fixture_send(LIBMTP_mtpdevice_t*d,int fd,LIBMTP_file_t*f,LIBMTP_progressfunc_t p,const void*opaque){
 (void)d;(void)fd;(void)p;(void)opaque;sends++;assert(f->storage_id==5);f->item_id=99;return 0;
}
uint32_t fixture_create(LIBMTP_mtpdevice_t*d,char*name,uint32_t parent,uint32_t storage){
 (void)d;(void)name;(void)parent;assert(storage==5);folders++;return 100;
}
static int capture(void*ctx,const struct expected_storage*r){*(struct expected_storage*)ctx=*r;return 0;}
static int emit_fixture(void*ctx,const char*name,uint64_t size,int64_t mtime,uint32_t flags,uint32_t id){
 (void)ctx;(void)name;(void)size;(void)mtime;(void)flags;assert(id==99||id==100);return 0;
}
int main(void){
 LIBMTP_mtpdevice_t d={0};LIBMTP_devicestorage_t s={0},other={0};
 s.id=5;s.StorageType=3;s.FilesystemType=2;s.AccessCapability=0;s.MaxCapacity=1024;
 s.StorageDescription="memory";s.VolumeIdentifier=NULL;d.storage=&s;
 struct expected_storage held={0};assert(mtp_session_storage_receipt(&d,5,capture,&held)==0);
 assert(held.id==5&&held.access==0&&held.volume==NULL&&!strcmp(held.description,"memory"));
 int fd=open("/dev/null",O_RDONLY|O_CLOEXEC);assert(fd>=0);
 const uint32_t root=LIBMTP_FILES_AND_FOLDERS_ROOT;
 struct expected_object expected={"destination",0,42,1};
 #define PUT(parent,ep,eo) mtp_session_request_storage_checked(&d,5,parent,2,fd,"file",3,ep,eo,&held,NULL,NULL,emit_fixture,NULL)
 #define MKDIR(parent,ep,eo) mtp_session_request_storage_checked(&d,5,parent,3,-1,"folder",0,ep,eo,&held,NULL,NULL,emit_fixture,NULL)
 assert(PUT(root,root,NULL)==0&&sends==1);
 s.FreeSpaceInBytes=123;s.FreeSpaceInObjects=17;
 assert(PUT(22,11,&expected)==0&&sends==2&&folder_queries>0);
 assert(MKDIR(root,root,NULL)==0&&folders==1);
 assert(PUT(22,11,NULL)!=0&&sends==2);
 s.VolumeIdentifier="";assert(PUT(root,root,NULL)!=0&&sends==2);s.VolumeIdentifier=NULL;
 s.StorageDescription="replacement";assert(PUT(root,root,NULL)!=0&&sends==2);s.StorageDescription="memory";
 s.MaxCapacity++;assert(MKDIR(root,root,NULL)!=0&&folders==1);s.MaxCapacity--;
 s.AccessCapability=2;assert(PUT(root,root,NULL)!=0&&sends==2);s.AccessCapability=0;
 other.id=5;s.next=&other;assert(PUT(root,root,NULL)!=0&&sends==2);s.next=NULL;
 d.storage=NULL;assert(PUT(root,root,NULL)!=0&&sends==2);d.storage=&s;
 folder_name="replaced";assert(PUT(22,11,&expected)!=0&&sends==2);folder_name="destination";
 folder_parent_id=12;assert(MKDIR(22,11,&expected)!=0&&folders==1);folder_parent_id=11;
 folder_mtime=43;assert(PUT(22,11,&expected)!=0&&sends==2);folder_mtime=42;
 fail_storage=2;lost.errornumber=LIBMTP_ERROR_USB_LAYER;
 assert(PUT(root,root,NULL)==-2&&sends==2);fail_storage=0;
 session_cancelled=1;assert(PUT(root,root,NULL)==-2&&sends==2);session_cancelled=0;
 assert(PUT(22,11,&expected)==0&&sends==3&&queries>10);close(fd);
 puts("MTP_CHECKED_STORAGE_PASS exact nullable descriptor, unchanged free space authority, unique storage, folder identity, loss and no native mutation on stale");
}
