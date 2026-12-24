// Actual raw Wayland URI-list sender/reader. No Qt portal MIME redirection.
#define _GNU_SOURCE
#include <wayland-client.h>
#include "xdg-shell.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <errno.h>

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct wl_data_device_manager *manager;
static struct wl_data_device *device;
static struct wl_data_source *source;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct xdg_surface *xdg;
static struct xdg_toplevel *top;
static struct wl_buffer *buffer;
static int width=400,height=400,pending_w=400,pending_h=400;
static const char *root,*ready,*result,*title,*payload_path,*mode;
static int sending,started,preferred,supported;
static uint32_t drag_action;
static char payload[65536];static size_t payload_len;
struct offer { struct wl_data_offer *obj; uint32_t available,selected;int uri; };
static struct offer *active;
static void die(const char*s){perror(s);exit(2);}
static void write_all(int fd,const void*data,size_t len){
 const char*p=data;while(len){ssize_t n=write(fd,p,len);if(n<0&&errno==EINTR)continue;if(n<=0)die("write");p+=n;len-=n;}
}
static void publish(const char*path,const char*data,size_t size){
 char *tmp=NULL;if(asprintf(&tmp,"%s.part",path)<0)die("asprintf");
 int fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)die("result open");
 write_all(fd,data,size);close(fd);if(rename(tmp,path))die("publish");free(tmp);
}
static void publish_action(uint32_t action,uint32_t offered,int uri){
 char out[128];int n=snprintf(out,sizeof out,"{\"action\":%u,\"offered\":%u,\"has-uris\":%s}",action,offered,uri?"true":"false");publish(result,out,n);
}
static void ping(void*p,struct xdg_wm_base*b,uint32_t serial){xdg_wm_base_pong(b,serial);}
static const struct xdg_wm_base_listener wml={.ping=ping};
static void source_target(void*p,struct wl_data_source*s,const char*mime){}
static void source_send(void*p,struct wl_data_source*s,const char*mime,int32_t fd){
 if(!strcmp(mime,"text/uri-list"))write_all(fd,payload,payload_len);close(fd);
}
static void source_cancel(void*p,struct wl_data_source*s){publish_action(0,0,1);wl_data_source_destroy(s);source=NULL;started=0;}
static void source_drop(void*p,struct wl_data_source*s){}
static void source_finish(void*p,struct wl_data_source*s){publish_action(drag_action,0,1);wl_data_source_destroy(s);source=NULL;started=0;}
static void source_action(void*p,struct wl_data_source*s,uint32_t action){drag_action=action;}
static const struct wl_data_source_listener sl={.target=source_target,.send=source_send,.cancelled=source_cancel,.dnd_drop_performed=source_drop,.dnd_finished=source_finish,.action=source_action};
static void penter(void*p,struct wl_pointer*a,uint32_t serial,struct wl_surface*b,wl_fixed_t x,wl_fixed_t y){}
static void pleave(void*p,struct wl_pointer*a,uint32_t serial,struct wl_surface*b){}
static void motion(void*p,struct wl_pointer*a,uint32_t t,wl_fixed_t x,wl_fixed_t y){}
static void button(void*p,struct wl_pointer*a,uint32_t serial,uint32_t t,uint32_t code,uint32_t state){
 if(sending&&!started&&code==272&&state==WL_POINTER_BUTTON_STATE_PRESSED){
  source=wl_data_device_manager_create_data_source(manager);wl_data_source_add_listener(source,&sl,NULL);
  wl_data_source_offer(source,"text/uri-list");wl_data_source_set_actions(source,supported);
  drag_action=0;started=1;wl_data_device_start_drag(device,source,surface,NULL,serial);wl_display_flush(display);
 }
}
static void axis(void*p,struct wl_pointer*a,uint32_t t,uint32_t z,wl_fixed_t n){}
static void frame(void*p,struct wl_pointer*a){}
static void axis_source(void*p,struct wl_pointer*a,uint32_t z){}
static void axis_stop(void*p,struct wl_pointer*a,uint32_t t,uint32_t z){}
static void axis_discrete(void*p,struct wl_pointer*a,uint32_t z,int32_t n){}
static const struct wl_pointer_listener pl={.enter=penter,.leave=pleave,.motion=motion,.button=button,.axis=axis,.frame=frame,.axis_source=axis_source,.axis_stop=axis_stop,.axis_discrete=axis_discrete};
static void capabilities(void*p,struct wl_seat*s,uint32_t caps){if((caps&WL_SEAT_CAPABILITY_POINTER)&&!pointer){pointer=wl_seat_get_pointer(s);wl_pointer_add_listener(pointer,&pl,NULL);}}
static void seat_name(void*p,struct wl_seat*s,const char*n){}
static const struct wl_seat_listener seatl={.capabilities=capabilities,.name=seat_name};
static void offer_mime(void*p,struct wl_data_offer*o,const char*mime){struct offer*a=p;if(!strcmp(mime,"text/uri-list"))a->uri=1;}
static void offer_actions(void*p,struct wl_data_offer*o,uint32_t actions){((struct offer*)p)->available=actions;}
static void offer_action(void*p,struct wl_data_offer*o,uint32_t action){((struct offer*)p)->selected=action;}
static const struct wl_data_offer_listener ol={.offer=offer_mime,.source_actions=offer_actions,.action=offer_action};
static void offer_free(struct offer*a){if(a){wl_data_offer_destroy(a->obj);free(a);}}
static void new_offer(void*p,struct wl_data_device*d,struct wl_data_offer*o){
 struct offer*a=calloc(1,sizeof *a);if(!a)die("calloc");a->obj=o;wl_data_offer_add_listener(o,&ol,a);
}
static void enter(void*p,struct wl_data_device*d,uint32_t serial,struct wl_surface*s,wl_fixed_t x,wl_fixed_t y,struct wl_data_offer*o){
 if(active)offer_free(active);active=o?wl_data_offer_get_user_data(o):NULL;
 if(!active)return;
 wl_data_offer_set_actions(o,supported,preferred);
 int safe=!sending&&active->uri&&(active->available&supported);
 wl_data_offer_accept(o,serial,safe?"text/uri-list":NULL);
 if(!safe&&!sending)publish_action(0,active->available,active->uri);
}
static void leave(void*p,struct wl_data_device*d){if(active){offer_free(active);active=NULL;}}
static void dmotion(void*p,struct wl_data_device*d,uint32_t t,wl_fixed_t x,wl_fixed_t y){}
static void drop(void*p,struct wl_data_device*d){
 if(!active||sending||!active->uri||!active->selected)return;
 int fds[2];if(pipe2(fds,O_CLOEXEC))die("pipe");
 wl_data_offer_receive(active->obj,"text/uri-list",fds[1]);close(fds[1]);wl_display_flush(display);
 char raw[65536];size_t used=0;
 for(;;){
  struct pollfd f={.fd=fds[0],.events=POLLIN};int rc=poll(&f,1,3000);if(rc<=0)die("URI receive timeout");
  if(used==sizeof raw)die("oversized URI list");
  ssize_t n=read(fds[0],raw+used,sizeof raw-used);if(n<0&&errno==EINTR)continue;if(n<0)die("URI read");if(!n)break;used+=n;
 }
 close(fds[0]);char *path=NULL;if(asprintf(&path,"%s.uris",result)<0)die("asprintf");
 publish(path,raw,used);free(path);
 uint32_t action=active->selected,offered=active->available;int uri=active->uri;
 wl_data_offer_finish(active->obj);offer_free(active);active=NULL;wl_display_flush(display);
 publish_action(action,offered,uri);
}
static void selection(void*p,struct wl_data_device*d,struct wl_data_offer*o){if(o&&(!active||active->obj!=o))offer_free(wl_data_offer_get_user_data(o));}
static const struct wl_data_device_listener dl={.data_offer=new_offer,.enter=enter,.leave=leave,.motion=dmotion,.drop=drop,.selection=selection};
static void global(void*p,struct wl_registry*r,uint32_t name,const char*type,uint32_t v){
 if(!strcmp(type,"wl_compositor"))compositor=wl_registry_bind(r,name,&wl_compositor_interface,v<4?v:4);
 else if(!strcmp(type,"wl_shm"))shm=wl_registry_bind(r,name,&wl_shm_interface,1);
 else if(!strcmp(type,"wl_seat")){seat=wl_registry_bind(r,name,&wl_seat_interface,v<5?v:5);wl_seat_add_listener(seat,&seatl,NULL);}
 else if(!strcmp(type,"wl_data_device_manager")&&v>=3)manager=wl_registry_bind(r,name,&wl_data_device_manager_interface,3);
 else if(!strcmp(type,"xdg_wm_base")){wm=wl_registry_bind(r,name,&xdg_wm_base_interface,1);xdg_wm_base_add_listener(wm,&wml,NULL);}
}
static void removed(void*p,struct wl_registry*r,uint32_t n){}
static const struct wl_registry_listener rl={.global=global,.global_remove=removed};
static void configure(void*p,struct xdg_surface*s,uint32_t serial){
 xdg_surface_ack_configure(s,serial);
 if(pending_w>0&&pending_h>0){width=pending_w;height=pending_h;}
 if(width<1||height<1||width>4096||height>4096)exit(3);
 size_t size=(size_t)width*height*4;int fd=memfd_create("private-uri-dnd",MFD_CLOEXEC);
 if(fd<0||ftruncate(fd,size))die("buffer");uint32_t*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
 if(map==MAP_FAILED)die("mmap");for(size_t i=0;i<size/4;i++)map[i]=0xff426080;
 struct wl_shm_pool*pool=wl_shm_create_pool(shm,fd,size);struct wl_buffer*b=wl_shm_pool_create_buffer(pool,0,width,height,width*4,WL_SHM_FORMAT_XRGB8888);
 wl_shm_pool_destroy(pool);munmap(map,size);close(fd);if(buffer)wl_buffer_destroy(buffer);buffer=b;
 wl_surface_attach(surface,buffer,0,0);wl_surface_damage(surface,0,0,width,height);xdg_surface_set_window_geometry(s,0,0,width,height);wl_surface_commit(surface);
 char out[128];int n=snprintf(out,sizeof out,"{\"width\":%d,\"height\":%d,\"point\":[%d,%d]}",width,height,width/2,height/2);publish(ready,out,n);
}
static const struct xdg_surface_listener xl={.configure=configure};
static void toplevel_configure(void*p,struct xdg_toplevel*t,int32_t w,int32_t h,struct wl_array*s){pending_w=w;pending_h=h;}
static void toplevel_close(void*p,struct xdg_toplevel*t){exit(0);}
static const struct xdg_toplevel_listener tl={.configure=toplevel_configure,.close=toplevel_close};
static int within(const char*p){size_t n=strlen(root);return !strncmp(p,root,n)&&p[n]=='/'&&strstr(p,"/../")==NULL;}
int main(int argc,char**argv){
 if(argc!=8||!getenv("MYFM_PRIVATE_DRAG_TEST")||strcmp(getenv("MYFM_PRIVATE_DRAG_TEST"),"1"))return 4;
 root=argv[1];ready=argv[2];result=argv[3];payload_path=argv[4];title=argv[5];mode=argv[7];sending=!strcmp(argv[6],"send");
 if(!getenv("MYFM_PRIVATE_DND_ROOT")||strcmp(root,getenv("MYFM_PRIVATE_DND_ROOT"))||!within(ready)||!within(result)||!within(payload_path))return 5;
 if(strcmp(argv[6],"send")&&strcmp(argv[6],"receive"))return 5;
 preferred=!strcmp(mode,"copy")||!strcmp(mode,"mixed")?WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY:WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
 supported=!strcmp(mode,"move-only")?WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE:(WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY|WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
 if(sending){int fd=open(payload_path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);if(fd<0)die("payload");
  ssize_t n=read(fd,payload,sizeof payload);close(fd);if(n<=0||n==sizeof payload)return 6;payload_len=n;
 }
 display=wl_display_connect(NULL);if(!display)return 7;struct wl_registry*r=wl_display_get_registry(display);wl_registry_add_listener(r,&rl,NULL);
 if(wl_display_roundtrip(display)<0||wl_display_roundtrip(display)<0||!compositor||!shm||!seat||!pointer||!manager||!wm)return 8;
 device=wl_data_device_manager_get_data_device(manager,seat);wl_data_device_add_listener(device,&dl,NULL);
 surface=wl_compositor_create_surface(compositor);xdg=xdg_wm_base_get_xdg_surface(wm,surface);xdg_surface_add_listener(xdg,&xl,NULL);
 top=xdg_surface_get_toplevel(xdg);xdg_toplevel_add_listener(top,&tl,NULL);xdg_toplevel_set_title(top,title);wl_surface_commit(surface);
 while(wl_display_dispatch(display)>=0){}
 return 9;
}
