/* Extend the exact FM25 synthetic device without modifying its runtime
 * behavior. The renamed base symbols are compiled into this fixture only.
 * All discovery/open still uses the fake bus99/dev2 endpoint. */
#define LIBMTP_Open_Raw_Device_Uncached base_open
#define LIBMTP_Get_Children base_children
#define LIBMTP_Get_Filemetadata base_metadata
#define LIBMTP_Create_Folder base_mkdir
#define LIBMTP_Delete_Object base_delete
#define LIBMTP_Get_File_To_File_Descriptor base_get
#include "mtp_rw_mock.c"
#undef LIBMTP_Open_Raw_Device_Uncached
#undef LIBMTP_Get_Children
#undef LIBMTP_Get_Filemetadata
#undef LIBMTP_Create_Folder
#undef LIBMTP_Delete_Object
#undef LIBMTP_Get_File_To_File_Descriptor

static unsigned tree_deletes,tree_mkdirs,tree_gets;
static int late_identity_changed;
static void touched(uint32_t id){struct object*x=find(id);if(x&&x->folder)x->mtime++;}
static void tree_external(void){
    const char*path=getenv("MYFM_MTP_TREE_CONTROL");if(!path)return;
    FILE*in=fopen(path,"r");if(!in)return;
    char command[64]={0};if(!fgets(command,sizeof(command),in))command[0]=0;fclose(in);unlink(path);
    if(!strncmp(command,"replace51",9)){
        struct object*x=find(51);if(!x)abort();strcpy(x->name,"replaced-child.bin");x->mtime++;audit("tree external replace51");
    }else if(!strncmp(command,"add14",5)){
        add(90,7,14,"new-independent.bin",0,"outside",7);touched(14);audit("tree external add14");
    }else abort();
}
static void wait_release(const char *marker,uint32_t id){
    const char*path=getenv("MYFM_MTP_TREE_RELEASE");if(!path)abort();audit("%s %u",marker,id);
    for(int i=0;i<1500;i++){if(access(path,F_OK)==0)return;usleep(10000);}
    audit("tree wait timeout %u",id);
}
LIBMTP_mtpdevice_t*LIBMTP_Open_Raw_Device_Uncached(LIBMTP_raw_device_t*raw){
    LIBMTP_mtpdevice_t*d=base_open(raw);if(!d)return NULL;
    add(15,7,14,"Deep",1,NULL,0);
    add(53,7,14,"top.bin",0,"top-bytes",9);
    add(54,7,15,"deep.bin",0,"deep-data",9);
    add(61,8,ROOT,"ReadOnlyTree",1,NULL,0);add(62,8,61,"readonly-child",0,"ro",2);
    if(mode("duplicate-tree"))add(51,7,14,"duplicate-id.bin",0,"dup",3);
    if(mode("case-remote-tree"))add(55,7,14,"TOP.BIN",0,"collision",9);
    return d;
}
int LIBMTP_Get_Children(LIBMTP_mtpdevice_t*d,uint32_t storage,uint32_t parent,uint32_t**handles){
    tree_external();
    if(mode("deep-tree")&&storage==7&&(parent==14||(parent>=1000&&parent<=1130))){
        *handles=NULL;if(parent==1130)return 0;
        *handles=malloc(sizeof(uint32_t));if(!*handles)abort();(*handles)[0]=parent==14?1000:parent+1;return 1;
    }
    int n=base_children(d,storage,parent,handles);
    /* Model a rename exactly between the fresh empty-child check and the
     * re-observation of the folder's identity before native deletion. */
    if(mode("late-folder-identity")&&storage==7&&parent==15&&n==0&&tree_deletes&&!late_identity_changed){
        struct object*x=find(15);if(!x)abort();strcpy(x->name,"deep-now-independent");x->mtime++;late_identity_changed=1;audit("tree late-folder-identity 15");
    }
    return n;
}
LIBMTP_file_t*LIBMTP_Get_Filemetadata(LIBMTP_mtpdevice_t*d,uint32_t id){
    tree_external();
    if(mode("deep-tree")&&id>=1000&&id<=1130){
        LIBMTP_file_t*f=LIBMTP_new_file_t();if(!f)abort();f->item_id=id;f->storage_id=7;f->parent_id=id==1000?14:id-1;
        char name[40];snprintf(name,sizeof(name),"deep-%u",id);f->filename=strdup(name);f->filetype=LIBMTP_FILETYPE_FOLDER;f->modificationdate=1700000000;return f;
    }
    LIBMTP_file_t*f=base_metadata(d,id);
    if(f&&mode("unknown-tree-size")&&id==54)f->filesize=UINT64_MAX;
    return f;
}
uint32_t LIBMTP_Create_Folder(LIBMTP_mtpdevice_t*d,char*name,uint32_t parent,uint32_t storage){
    tree_external();uint32_t id=base_mkdir(d,name,parent,storage);
    if(id){tree_mkdirs++;touched(parent_id(parent));
        if(mode("wait-tree-mkdir")&&tree_mkdirs==1)wait_release("tree mkdir-wait",id);
        if(mode("late-tree-upload-collision")&&tree_mkdirs==1){
            add(90,storage,id,"top.bin",0,"independent",11);touched(id);audit("tree late-upload-collision 90");
        }
    }return id;
}
int LIBMTP_Delete_Object(LIBMTP_mtpdevice_t*d,uint32_t id){
    tree_external();struct object*x=find(id);if(!x)return fail(LIBMTP_ERROR_GENERAL);uint32_t parent=x->parent;
    if(x->folder){for(size_t i=0;i<count;i++)if(items[i].alive&&items[i].storage==x->storage&&items[i].parent==id){audit("unsafe-nonempty-delete %u",id);return fail(LIBMTP_ERROR_GENERAL);}}
    if(mode("fail-tree-delete-second")&&tree_deletes==1){audit("delete-attempt %u",id);audit("tree delete-failure %u",id);return fail(LIBMTP_ERROR_GENERAL);}
    if(mode("wait-tree-delete-second")&&tree_deletes==1){audit("delete-attempt %u",id);wait_release("tree delete-wait",id);return fail(LIBMTP_ERROR_GENERAL);}
    int r=base_delete(d,id);if(!r){tree_deletes++;touched(parent);
        if(mode("late-tree-child")&&tree_deletes==1){add(90,7,15,"late-independent.bin",0,"keep-late",9);touched(15);audit("tree late-child 90");}
    }return r;
}
int LIBMTP_Get_File_To_File_Descriptor(LIBMTP_mtpdevice_t*d,uint32_t id,int fd,LIBMTP_progressfunc_t cb,void const*ctx){
    tree_external();tree_gets++;
    if(mode("cancel-tree-get")&&tree_gets==1){
        audit("get-attempt %u",id);audit("tree get-cancel-wait %u",id);
        for(int i=0;i<1000;i++){if(cb&&cb(i,1000,ctx)){audit("tree get-cancelled %u",id);return fail(LIBMTP_ERROR_CANCELLED);}usleep(10000);}
        return fail(LIBMTP_ERROR_GENERAL);
    }
    int r=base_get(d,id,fd,cb,ctx);
    if(!r&&tree_gets==1){
        if(mode("wait-tree-get"))wait_release("tree get-wait",id);
        if(mode("mutate-tree-source")){
            /* Mutate a file that is not the one currently being copied. */
            struct object*x=find(id==54?53:54);if(!x)abort();x->mtime++;x->data[0]^=1;audit("tree source-mutated %u",x->id);
        }
    }
    return r;
}
