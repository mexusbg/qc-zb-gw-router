/* Compile the production handler with in-memory NOR and Gecko peripherals. */
#include <assert.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <stdint.h>
#define Q2_TEST
#define taskENTER_CRITICAL()
#define taskEXIT_CRITICAL()
#define device_mutex_lock(x)
#define device_mutex_unlock(x)
#define __DMB()
#define pdMS_TO_TICKS(x) (x)
#define configTICK_RATE_HZ 1000
#define xPortGetFreeHeapSize() 12345
#define RxIrq 1
typedef int serial_t,flash_t,gpio_t,SerialIrq;
static unsigned ticks;
#define xTaskGetTickCount() ticks
#define vTaskDelay(n) (ticks+=(n))
#define serial_readable(p) 0
#define serial_getc(p) 0
static uint8_t nor[0x400000];
static int corrupt;
static void serial_putc(int *u, uint8_t c);
static void flash_read_word(int *f, unsigned a, unsigned *out){memcpy(out,nor+a,4);}
static void flash_write_word(int *f,unsigned a,unsigned v){
    assert(a==0xb008 || a==0xb00c || a==0x177008 || a==0x17700c || (a>=0x176000&&a<0x177000));
    for(unsigned i=0;i<4;i++)nor[a+i]&=v>>(8*i);
}
static void flash_erase_sector(int *f,unsigned a){
    assert((a>=0xb000 && a<=0x7f000)||(a>=0x177000 && a<0x1eb000)||a==0x174000||a==0x175000);
    memset(nor+a,255,4096);
}
static int flash_stream_write(int *f,unsigned a,unsigned n,uint8_t *p){
    for(unsigned i=0;i<n;i++)nor[a+i]&=p[i];
    return 1;
}
static int flash_stream_read(int *f,unsigned a,unsigned n,uint8_t *p){
    memcpy(p,nor+a,n); if(corrupt)p[2]^=1;return 1;
}
#include "q2.c"
#include "onboard.h"
static void feed(const char *s){while(*s){rx[head]=*s++;head=(head+1)%RING;}}
static unsigned frames, runs, used;
static int nack;
static void serial_putc(int *u, uint8_t c){
    static uint8_t frame[133];
    if(used||c==1){
        frame[used++]=c;
        if(used==133){
            used=0;
            assert(frame[1]==(uint8_t)(frames+1)&&frame[2]+frame[1]==255);
            assert(xcrc(frame+3)==(frame[131]*256+frame[132]));
            if(nack){nack=0;feed("\025");return;}
            frames++;feed("\006");
        }
    }else if(c=='\r')feed("BL > ");
    else if(c=='1')feed("\r\nbegin upload\r\nC");
    else if(c==4)feed("\006\r\nSerial upload complete\r\nBL > ");
    else if(c=='2')runs++;
}
static void test_cfg(const char *path){
    FILE *f=fopen(path,"rb");assert(f);
    unsigned n=fread(image,1,sizeof(image),f);fclose(f);
    int found=0;
    for(unsigned off=0;off+sizeof(self)<=n;off+=4){
        if(!memcmp(image+off,"QC4-SEED-v1",12)){
            memcpy(&self,image+off,sizeof(self));
            if(identity_ok(&self)){found=1;break;}
        }
    }
    assert(found&&compatible(image,n));
    assert(load_profile()&&active.state==SETUP);
    setup_active=1;
    int pair[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,pair));
    const char *body="192.0.2.10\nTestAP\n12345678";
    dprintf(pair[1],"POST /setup HTTP/1.1\r\nHost: 192.168.4.1\r\nOrigin: http://192.168.4.1\r\nX-QC-Setup: 1\r\nContent-Length: %u\r\n\r\n%s",(unsigned)strlen(body),body);
    assert(onboard(pair[0]));close(pair[0]);close(pair[1]);
    setup_active=0;
    assert(load_profile()&&active.state==TRIAL&&active.client==0xc000020a);
    assert(finish_trial(1)&&load_profile()&&active.state==NORMAL);
    Profile p=active;
    strcpy(p.ssid,"BadNetwork");
    assert(stage_profile(p)&&load_profile()&&finish_trial(0)&&load_profile()&&!strcmp(active.ssid,"TestAP"));
    assert(stage_profile(p));nor[cfg_page+47]^=1;
    assert(load_profile()&&active.state==NORMAL&&!strcmp(active.ssid,"TestAP"));
    assert(reset_wifi()&&load_profile()&&active.state==SETUP);
    unsigned gp[3]={~0u,~0u,~0u};
    learn_ticks=150;
    for(int i=0;i<150;i++){gp[1]=(i==20||i==21||i==40||i==41||i==60||i==61)?~4u:~0u; sample_button(gp);}
    assert(candidate==35);enabled_pin=candidate;
    for(int i=0;i<12;i++)sample_button(gp);
    gp[1]=~4u;
    for(int i=0;i<101;i++)sample_button(gp);
    assert(!reset_request);gp[1]=~0u;sample_button(gp);assert(reset_request);
    enabled_pin=reset_request=0;
    memset(nor+CFG0,255,8192);
    self.client=0xc000020a;
    assert(load_profile()&&active.state==LEGACY);
    strcpy((char*)nor+FAST_PAGE,"LegacyWiFi");strcpy((char*)nor+FAST_PAGE+36,"Password123");
    assert(stage_profile(p)&&finish_trial(0)&&!strcmp(active.ssid,"LegacyWiFi"));
    self.client=0;
    puts("PASS q5 template, setup HTTP, journal, rollback, migration, reset and S1 learning");
}
int main(int argc,char **argv){
    memset(nor,255,sizeof(nor));
    unsigned slot=SLOT_B;
    memcpy(nor+0x9000,&slot,4);
    nor[0x18]=44;nor[0x19]=0;
    memcpy(nor+SLOT_A+8,"81958711",8);
    assert(current_slot()==SLOT_A);
    for(int i=1;i<=35;i++)assert(reserve_epoch()==(unsigned)i);
    boot=reserve_epoch();
    assert(argc==2);test_cfg(argv[1]);
    feed("\r\nQCR3 joined=1 identify=0 up=15 loader=1\r\n");
    listen_radio();
    assert(fresh() && strstr(telemetry,"joined=1"));
    assert(xcrc((uint8_t[128]){0})==0);
    int fd;
    while(scanf("%d",&fd)==1){
        if(fd==-1){corrupt=1;continue;}
        if(fd==-2){corrupt=0;continue;}
        if(fd==-3){nack=1;continue;}
        if(fd==-4){unsigned expected;assert(scanf("%u",&expected)==1);
            assert(frames==(expected+127)/128 && runs==1);break;}
        handle(fd);
        shutdown(fd,SHUT_RDWR);
    }
    return 0;
}
