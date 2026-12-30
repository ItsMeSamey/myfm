/* SPDX-License-Identifier: MIT
 * Owned native-host ABI fixture only. The actual Rust host receives typed
 * commands from the isolated Python test driver without launching a helper.
 */
#define _GNU_SOURCE
#include <mysync.h>
#include <stdint.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/un.h>
#define ROOT "/tmp/myfm-native-host"
struct mysync_client{int unused;};
struct mysync_folder_host{int fd;};
struct mysync_folder_frame{uint8_t *meta,*raw;size_t hlen,rlen;};
static int exact(int fd,void*raw,size_t n,int writing){
 uint8_t *p=raw;
 while(n){ssize_t k=writing?write(fd,p,n):read(fd,p,n);if(k<=0)return -1;p+=k;n-=(size_t)k;}return 0;
}
static int send_part(int fd,mysync_slice data){
 uint32_t n=htonl((uint32_t)data.len);return exact(fd,&n,4,1)||exact(fd,(void*)data.data,data.len,1);
}
static int read_part(int fd,uint8_t**data,size_t*len,size_t max){
 uint32_t n;if(exact(fd,&n,4,0))return -1;*len=ntohl(n);
 if(*len>max)return -1;
 *data=malloc(*len?*len:1);
 if(!*data)return -1;
 return exact(fd,*data,*len,0);
}
static mysync_folder_frame *metadata_frame(const char *body){
 mysync_folder_frame*f=calloc(1,sizeof(*f));if(!f)return NULL;
 f->hlen=strlen(body);f->meta=malloc(f->hlen);
 if(!f->meta){free(f);return NULL;}memcpy(f->meta,body,f->hlen);return f;
}
uint32_t mysync_v1_abi_version(void){return 1;}
mysync_status mysync_v1_client_open(mysync_cancel*c,mysync_client**out,mysync_identity*id){
 (void)c;*out=NULL;if(!access(ROOT "/identity-unavailable",F_OK))return MYSYNC_UNAVAILABLE;
 if(!access(ROOT "/identity-empty-success",F_OK))return MYSYNC_OK;
 *out=calloc(1,sizeof(mysync_client));if(!*out)return MYSYNC_INTERNAL;
 memset(id->account,'a',64);memset(id->device,'0',64);return MYSYNC_OK;
}
void mysync_v1_client_free(mysync_client*c){free(c);}
mysync_status mysync_v1_folder_host_open(const mysync_client*c,mysync_cancel*cancel,mysync_folder_host**out,mysync_folder_frame**err){
 (void)c;(void)cancel;*err=NULL;*out=NULL;
 if(!access(ROOT "/claim-empty-success",F_OK))return MYSYNC_OK;
 if(!access(ROOT "/claim-refused",F_OK)){
  *err=metadata_frame("{\"kind\":\"error\",\"state\":\"refused\",\"error\":\"Original folder application registration revision changed\"}");
  return MYSYNC_REJECTED;
 }
 int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);if(fd<0)return MYSYNC_UNAVAILABLE;
 struct sockaddr_un addr={.sun_family=AF_UNIX};strcpy(addr.sun_path,ROOT "/native-host.sock");
 if(connect(fd,(struct sockaddr*)&addr,sizeof(addr))){close(fd);return MYSYNC_UNAVAILABLE;}
 mysync_folder_host*h=malloc(sizeof(*h));if(!h){close(fd);return MYSYNC_INTERNAL;}h->fd=fd;*out=h;return MYSYNC_OK;
}
void mysync_v1_folder_frame_free(mysync_folder_frame*f){if(f){free(f->meta);free(f->raw);free(f);}}
mysync_slice mysync_v1_folder_frame_header(const mysync_folder_frame*f){
 if(!access(ROOT "/receive-null-metadata",F_OK))return (mysync_slice){NULL,17};
 if(!access(ROOT "/receive-oversized-metadata",F_OK))return (mysync_slice){f->meta,600001};
 return (mysync_slice){f->meta,f->hlen};
}
mysync_slice mysync_v1_folder_frame_raw(const mysync_folder_frame*f){
 if(!access(ROOT "/receive-oversized-raw",F_OK))return (mysync_slice){f->raw,262145};
 if(!access(ROOT "/receive-null-raw",F_OK))return (mysync_slice){NULL,17};
 return (mysync_slice){f->raw,f->rlen};
}
mysync_status mysync_v1_folder_host_next(const mysync_folder_host*h,mysync_cancel*c,mysync_folder_frame**out){
 (void)c;*out=NULL;
 if(!access(ROOT "/receive-unknown",F_OK))return MYSYNC_UNKNOWN;
 if(!access(ROOT "/receive-empty-success",F_OK))return MYSYNC_OK;
 mysync_folder_frame*f=calloc(1,sizeof(*f));if(!f)return MYSYNC_INTERNAL;
 if(read_part(h->fd,&f->meta,&f->hlen,600000)||read_part(h->fd,&f->raw,&f->rlen,262144)){mysync_v1_folder_frame_free(f);return MYSYNC_UNAVAILABLE;}
 *out=f;return MYSYNC_OK;
}
mysync_status mysync_v1_folder_host_reply(const mysync_folder_host*h,mysync_cancel*c,uint64_t id,mysync_slice header,mysync_slice raw,mysync_folder_frame**out){
 (void)c;*out=NULL;if(send_part(h->fd,header)||send_part(h->fd,raw))return MYSYNC_UNKNOWN;
 if(!access(ROOT "/reply-unknown",F_OK))return MYSYNC_UNKNOWN;
 if(!access(ROOT "/reply-settled-unknown",F_OK)){
  char unknown[240];int n=snprintf(unknown,sizeof(unknown),"{\"kind\":\"settled\",\"request_id\":%llu,\"state\":\"unknown\",\"error\":\"Original folder transport changed\"}",(unsigned long long)id);
  if(n<0||(size_t)n>=sizeof(unknown))return MYSYNC_UNKNOWN;
  *out=metadata_frame(unknown);return MYSYNC_UNKNOWN;
 }
 mysync_folder_frame*f=calloc(1,sizeof(*f));if(!f)return MYSYNC_UNKNOWN;
 char receipt[160];int n=snprintf(receipt,sizeof(receipt),"{\"kind\":\"settled\",\"request_id\":%llu,\"state\":\"sent\"}",(unsigned long long)id);
 if(n<0||(size_t)n>=sizeof(receipt)){free(f);return MYSYNC_UNKNOWN;}
 f->meta=malloc((size_t)n);if(!f->meta){free(f);return MYSYNC_UNKNOWN;}memcpy(f->meta,receipt,(size_t)n);f->hlen=(size_t)n;*out=f;return MYSYNC_OK;
}
void mysync_v1_folder_host_free(mysync_folder_host*h){if(h){close(h->fd);free(h);}}

/* The actual host thumbnail subprocess loads MyFM's standard GUI DSO with
 * RTLD_NOW. Satisfy only its exact additional typed imports; these operations
 * are not part of the host ABI fixture and must never actually execute.
 * No forwarding to a real provider and no fabricated operation success. */
static _Noreturn void unexpected_gui_api(const char *name){
 fprintf(stderr,"Unexpected linked GUI API in host fixture: %s\n",name);
 fflush(stderr);
 _Exit(125);
}
#define UNUSED_GUI_API(result,name,...) result name(__VA_ARGS__){unexpected_gui_api(#name);}
UNUSED_GUI_API(mysync_cancel*,mysync_v1_cancel_new,void)
UNUSED_GUI_API(void,mysync_v1_cancel_request,mysync_cancel *cancel)
UNUSED_GUI_API(void,mysync_v1_cancel_free,mysync_cancel *cancel)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_request,const mysync_client *client,mysync_cancel *cancel,const mysync_folder_query *query,mysync_slice raw,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_open_v2,const mysync_client *client,mysync_cancel *cancel,mysync_folder_browse **browse,mysync_folder_frame **begin)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_wake,const mysync_folder_browse *browse,mysync_cancel *cancel,mysync_slice device_id,mysync_slice request_id,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_catalog_next,const mysync_folder_browse *browse,mysync_cancel *cancel,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_refresh,const mysync_folder_browse *browse,mysync_cancel *cancel,mysync_folder_frame **begin)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_select,const mysync_folder_browse *browse,mysync_cancel *cancel,mysync_slice selected_catalog_json,mysync_slice operation_namespace,uint64_t sequence,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_request,const mysync_folder_browse *browse,mysync_cancel *cancel,uint64_t request_id,const mysync_folder_browse_query *query,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_ack,const mysync_folder_browse *browse,mysync_cancel *cancel,uint64_t request_id,mysync_folder_frame **out)
UNUSED_GUI_API(mysync_status,mysync_v1_folder_browse_close,const mysync_folder_browse *browse,mysync_cancel *cancel,mysync_folder_frame **out)
UNUSED_GUI_API(void,mysync_v1_folder_browse_free,mysync_folder_browse *browse)
#undef UNUSED_GUI_API
