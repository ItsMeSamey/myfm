/* Exercise the real libmtp handler ABI without a device, network or user data. */
#include "../src/mtp.c"
#include <assert.h>
int main(void){
 char name[]="preview-sink-XXXXXX";int fd=mkstemp(name);assert(fd>=0);assert(unlink(name)==0);
 struct preview_sink s={.fd=fd,.limit=8};MTPDataPutFunc sink=preview_put;
 unsigned char bytes[]={1,2,3,4,5,6,7,8,9};uint32_t n=99;
 assert(sink(NULL,&s,0,bytes,&n)==LIBMTP_HANDLER_RETURN_OK&&n==0&&s.count==0);
 assert(sink(NULL,&s,5,bytes,&n)==LIBMTP_HANDLER_RETURN_OK&&n==5&&s.count==5);
 assert(sink(NULL,&s,3,bytes+5,&n)==LIBMTP_HANDLER_RETURN_OK&&n==3&&s.count==8);
 assert(sink(NULL,&s,1,bytes+8,&n)==LIBMTP_HANDLER_RETURN_CANCEL&&n==0&&s.count==8&&s.exceeded);
 assert(lseek(fd,0,SEEK_END)==8);assert(lseek(fd,0,SEEK_SET)==0);unsigned char got[8];assert(read(fd,got,8)==8&&!memcmp(got,bytes,8));
 assert(ftruncate(fd,0)==0&&lseek(fd,0,SEEK_SET)==0);s=(struct preview_sink){.fd=fd,.limit=8};
 assert(sink(NULL,&s,9,bytes,&n)==LIBMTP_HANDLER_RETURN_CANCEL&&n==0&&s.count==0&&s.exceeded&&lseek(fd,0,SEEK_END)==0);
 s=(struct preview_sink){.fd=fd,.limit=8};session_cancelled=1;
 assert(sink(NULL,&s,1,bytes,&n)==LIBMTP_HANDLER_RETURN_CANCEL&&n==0&&s.count==0&&lseek(fd,0,SEEK_END)==0);session_cancelled=0;
 assert(close(fd)==0);s=(struct preview_sink){.fd=fd,.limit=8};
 assert(sink(NULL,&s,1,bytes,&n)==LIBMTP_HANDLER_RETURN_ERROR&&n==0&&s.count==0&&s.failed);
 assert(sink(NULL,&s,1,bytes,&n)==LIBMTP_HANDLER_RETURN_ERROR&&n==0&&s.count==0);
 puts("MTP_PREVIEW_SINK_PASS zero, exact boundary, overflow before write, cancellation and invalid fd");
}
