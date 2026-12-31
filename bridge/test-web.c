/* Host TLS tests with socket pairs and the same flash/Gecko simulator. */
#define main bridge_tests
#include <arpa/inet.h>
#include "test-q2.c"
#undef main
struct {struct {uint32_t addr;} ip_addr,netmask;} xnetif[1]={{{0x0100007f},{0xffffffff}}};
#include "web.h"
int main(int argc,char **argv){
    assert(argc==2);
    memset(nor,255,sizeof(nor));
    unsigned slot=SLOT_B;
    memcpy(nor+0x9000,&slot,4);
    nor[0x18]=44;nor[0x19]=0;
    memcpy(nor+SLOT_A+8,"81958711",8);
    boot=reserve_epoch();
    test_cfg(argv[1]);
    FILE *f=fopen(argv[1],"rb"); assert(f);
    unsigned n=fread(image,1,sizeof(image),f);fclose(f);
    for(unsigned i=0;i+sizeof(web_seed)<=n;i+=4)
        if(!memcmp(image+i,"QC5-HTTPS-v1",13) && word(image+i+112)>0 && word(image+i+112)<=640)
            memcpy((void*)&web_seed,image+i,sizeof(web_seed));
    assert(web_init());
    active.state=NORMAL;
    feed("\r\nQCR3 joined=1 identify=0 up=15 loader=1\r\n");
    listen_radio();
    int fd;
    while(scanf("%d",&fd)==1){
        ticks+=4000;
        web_request(fd,0x0100007f);
        shutdown(fd,SHUT_RDWR);
    }
    return 0;
}
