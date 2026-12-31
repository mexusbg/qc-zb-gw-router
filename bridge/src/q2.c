/* Router bridge q5, compatible with q2 management and r3 telemetry. */
#include <stdint.h>
#ifndef Q2_TEST
#include "FreeRTOS.h"
#include "task.h"
#include <platform/platform_stdlib.h>
#include <lwip/sockets.h>
#include <lwip/netif.h>
#include <osdep_service.h>
#include "serial_api.h"
#include "serial_ex_api.h"
#include "gpio_api.h"
#include "wdt_api.h"
#include "wifi_conf.h"
#include "lwip_netconf.h"
#include "flash_api.h"
#include "device_lock.h"
#endif
#include "mbedtls/chachapoly.h"
#include "qcgw-board.h"

#include "q2-image.h"

/* DRAM_C prefixes .bss.* with .sdram at objcopy time. A second prefix
 * would pack the entire zero-filled staging area into the flash image. */
#define MS(t) pdMS_TO_TICKS(t)
#define EPOCH_PAGE 0x176000u
#define RING 2048
#ifndef Q2_TEST
extern struct netif xnetif[];
extern u8_t dhcp_supplied_address(struct netif *);
extern void ota_platform_reset(void);
#endif
static flash_t spi;
static serial_t uart;
static gpio_t wifi_led, mesh_led;
static uint8_t image[IMAGE_MAX+4], verify[4096], rx[RING];
static volatile unsigned head,tail,drops,updating,service_tick;
static unsigned boot,requests,bad,good,wifi_drops;
static volatile unsigned led_mask, setup_active;
#include "s1.h"
static volatile unsigned test_ticks,radio_seen,radio_tick;
static char telemetry[256];
static char result[48]="none";
static const char *radio_stage="idle";
static volatile int wifi_up, rssi;
static unsigned uptime(void){return xTaskGetTickCount()/configTICK_RATE_HZ;}
static void alive(void){service_tick=xTaskGetTickCount();}
static int fresh(void){return radio_seen && (unsigned)(xTaskGetTickCount()-radio_tick)<MS(16000);}

static void uart_irq(uint32_t id, SerialIrq event)
{
    if(event!=RxIrq) return;
    while(serial_readable(&uart)){
        int c=serial_getc(&uart);
        unsigned next=(head+1)%RING;
        if(next==tail){drops++;continue;}
        rx[head]=c;
        __DMB();
        head=next;
    }
}
static int take_byte(void)
{
    if(head==tail)return -1;
    __DMB();
    int c=rx[tail];
    tail=(tail+1)%RING;
    return c;
}
static void listen_radio(void)
{
    static unsigned used;
    static char line[256];
    int c;
    for(int count=0;count<RING && (c=take_byte())>=0;count++){
        if(c=='\r'||c=='\n'){
            line[used]=0;
            if(!strncmp(line,"QCR3 joined=",12) && strstr(line," loader=")){
                taskENTER_CRITICAL();
                memcpy(telemetry,line,used+1);
                radio_tick=xTaskGetTickCount();
                radio_seen=1;
                taskEXIT_CRITICAL();
            }
            used=0;
        }else if(c>=32 && c<127 && used<sizeof(line)-1)line[used++]=c;
    }
}
#ifndef Q2_TEST
static void health_task(void *arg)
{
    unsigned phase=0;
    watchdog_init(30000);
    watchdog_start();
    for(;;){
        if(!updating)listen_radio();
        if(learn_ticks||enabled_pin){
            uint32_t ports[3];
            for(unsigned i=0;i<3;i++)ports[i]=*(volatile uint32_t*)(0x40001050u+4*i);
            sample_button(ports);
        }
        int online=!setup_active && dhcp_supplied_address(&xnetif[0]) && wifi_is_connected_to_ap()==RTW_SUCCESS;
        if(wifi_up&&!online)wifi_drops++;
        wifi_up=online;
        if(!online)rssi=0;
        if(online && (phase%100==0 || !rssi)){
            int sample=0;
            rssi=wifi_get_rssi(&sample)==0 && sample<0 && sample>=-127 ? sample : 0;
        }
        // Only the health task sends periodic samples. It runs above the
        // update task and must not send while Gecko owns the UART.
        if(!updating && fresh() && phase%100==10 && strstr(telemetry," rev=4 ")){
            char msg[16];
            int len=snprintf(msg,sizeof(msg),"wrssi %u\r",(unsigned)-rssi);
            for(int i=0;i<len && i<(int)sizeof(msg)-1;i++){
                if(updating) break;
                serial_putc(&uart,msg[i]);
            }
        }
        int a=online || phase%20<2;
        int b=fresh() ? (strstr(telemetry,"joined=1")!=NULL) : phase%30<1;
        if(fresh() && strstr(telemetry,"joined=0"))b=phase%10<5;
        if(led_mask||strstr(telemetry," led=0 "))a=b=0;
        if(updating || (fresh() && strstr(telemetry,"identify=1"))){
            a=phase%4<2; b=!a;
        }
        if(test_ticks){a=test_ticks>10;b=!a;test_ticks--;}
        gpio_write(&wifi_led,a);
        gpio_write(&mesh_led,b);
        phase++;
        if((unsigned)(xTaskGetTickCount()-service_tick)<MS(25000))watchdog_refresh();
        vTaskDelay(MS(100));
    }
}

#endif
/* No guessing at flash layout. The board's saved second image address must
 * match. Never erase the bootloader, system pages, profile, or current slot. */
static unsigned read32(unsigned off)
{
    uint32_t v=0;
    flash_read_word(&spi,off,&v);
    return v;
}
#include "settings.h"
static int valid_at(unsigned off)
{
    return read32(off+8)==VALID && read32(off+12)==SUFFIX;
}
static unsigned current_slot(void)
{
    if(read32(0x9000)!=SLOT_B || (read32(0x18)&65535)*1024!=SLOT_A)return 0;
    int a=valid_at(SLOT_A), b=valid_at(SLOT_B);
    if(a==b)return 0;
    return a?SLOT_A:SLOT_B;
}
/* One bit per managed boot, no erase. Never reset this sector with the same
 * management keys. If full or inconsistent, fail closed. */
static unsigned reserve_epoch(void)
{
    if(!current_slot())return 0;
    unsigned next=0;
    for(unsigned off=0;off<4096;off+=4){
        uint32_t v=read32(EPOCH_PAGE+off);
        if(next && v!=0xffffffffu)return 0;
        if(!next && v){
            unsigned bits=__builtin_ctz(v);
            if(v!=(0xffffffffu<<bits))return 0;
            next=off*8+bits+1;
        }
    }
    if(!next)return 0;
    unsigned addr=EPOCH_PAGE+((next-1)/32)*4;
    uint32_t v=read32(addr);
    if(!v)return 0;
    flash_write_word(&spi,addr,v&(v-1));
    return read32(addr)==(v&(v-1))?next:0;
}
static int install_bridge(unsigned n)
{
    if(!bridge_image(image,n) || !compatible(image,n))return 0;
    unsigned old=current_slot(), dest=old==SLOT_A?SLOT_B:SLOT_A;
    if(!old)return 0;
    n-=4;
    for(unsigned j=0;j<n;j+=4096){
        unsigned amount=n-j>4096?4096:n-j;
        alive();
        flash_erase_sector(&spi,dest+j);
        if(flash_stream_write(&spi,dest+j,amount,image+j)!=1 ||
           flash_stream_read(&spi,dest+j,amount,verify)!=1 || memcmp(verify,image+j,amount))return 0;
    }
    flash_write_word(&spi,dest+12,SUFFIX);
    flash_write_word(&spi,dest+8,VALID);
    if(!valid_at(dest))return 0;
    flash_write_word(&spi,old+8,RETIRED);
    return current_slot()==dest;
}

/* XMODEM-CRC from local RAM. The management socket is never a UART. */
static void tx(const uint8_t *p, unsigned n)
{
    while(n--) serial_putc(&uart,*p++);
}
static int await_text(const char *text, unsigned ms)
{
    unsigned pos=0, start=xTaskGetTickCount();
    do{
        int c=take_byte();
        if(c<0){vTaskDelay(1);continue;}
        if(c==text[pos]){if(!text[++pos])return 1;}
        else pos=(c==text[0]);
    }while((unsigned)(xTaskGetTickCount()-start)<MS(ms));
    return 0;
}
static int ack(void)
{
    unsigned start=xTaskGetTickCount();
    do{
        int c=take_byte();
        if(c==6 || c==21 || c==24)return c;
        if(c<0)vTaskDelay(1);
    }while((unsigned)(xTaskGetTickCount()-start)<MS(3500));
    return 0;
}
static int install_radio(unsigned n)
{
    radio_stage="image";
    if(!radio_image(image,n))return 0;
    radio_stage="prompt";
    tail=head;
    /* Support a retry if already at the Gecko prompt. */
    tx((uint8_t*)"\r",1);
    if(!await_text("BL >",800)){
        tx((uint8_t*)"bootloader reboot\r",18);
        if(!await_text("BL >",2500)){
            tx((uint8_t*)"\r",1);
            if(!await_text("BL >",3000))return 0;
        }
    }
    radio_stage="start";
    tx((uint8_t*)"1",1);
    if(!await_text("C",4500))return 0;
    radio_stage="blocks";
    for(unsigned off=0;off<n;off+=128){
        uint8_t packet[133];
        packet[0]=1;
        packet[1]=1+off/128;
        packet[2]=255-packet[1];
        memset(packet+3,0xff,128);
        memcpy(packet+3,image+off,n-off>128?128:n-off);
        uint16_t crc=xcrc(packet+3);
        packet[131]=crc>>8;packet[132]=crc;
        int response=0;
        for(int tries=0;tries<5;tries++){
            alive();
            tx(packet,sizeof(packet));
            response=ack();
            if(response==6)break;
            if(response!=21)return 0;
        }
        if(response!=6)return 0;
    }
    radio_stage="finish";
    tx((uint8_t*)"\004",1);
    if(ack()!=6 || !await_text("Serial upload complete",6000) || !await_text("BL >",4000))return 0;
    radio_seen=0;
    tx((uint8_t*)"2",1);
    radio_stage="run";
    return 1;
}

static int transfer(int fd, uint8_t *p, unsigned n, int send_mode)
{
    unsigned start=xTaskGetTickCount();
    while(n){
        unsigned amount=n>2048?2048:n;
        int r=send_mode ? send(fd,p,amount,0):recv(fd,p,amount,0);
        if(r<=0 || (unsigned)(xTaskGetTickCount()-start)>MS(45000))return 0;
        p+=r;n-=r;
        alive();
    }
    return 1;
}

/* Challenge binds each encrypted request to one TCP connection.
 * Separate per-device keys for request and response. Host supplies nonce. */
#ifdef Q2_TEST
#define uxTaskGetStackHighWaterMark(t) 0
#endif
static int describe(int ok){
    char line[256];
    taskENTER_CRITICAL();
    memcpy(line,telemetry,sizeof(line));
    taskEXIT_CRITICAL();
    device_mutex_lock(RT_DEV_LOCK_FLASH);
    unsigned slot=current_slot();
    device_mutex_unlock(RT_DEV_LOCK_FLASH);
    return snprintf((char*)image,768,
        "%s QC-WRG1-managed-v1 build=q5 web=3 stack=%u id=%s profile=%u client=%u.%u.%u.%u lamps=%u s1=%u learn=%u candidate=%u format=QC-WRG1-config-v1 up=%u heap=%u slot=%u boot=%u rssi=%d wifi_drops=%u uart_drops=%u accepted=%u auth_errors=%u last=%s fresh=%d %s",
        ok?"OK":"ERR",(unsigned)uxTaskGetStackHighWaterMark(NULL)*4,self.id,active.state,active.client>>24,(active.client>>16)&255,(active.client>>8)&255,active.client&255,!led_mask,enabled_pin,learn_ticks,candidate,uptime(),(unsigned)xPortGetFreeHeapSize(),slot,boot,rssi,wifi_drops,drops,good,bad,result,fresh(),line);
}
static int handle(int fd)
{
    uint32_t challenge[3]={0x32474351u,boot,++requests};
    uint8_t header[20],aad[20],tag[16];
    if(!requests || !transfer(fd,(uint8_t*)challenge,12,1) || !transfer(fd,header,20,0))return 0;
    unsigned op=word(header),n=word(header+4);
    if(n>sizeof(image) || !transfer(fd,image,n,0) || !transfer(fd,tag,16,0))return 0;
    memcpy(aad,challenge,12);memcpy(aad+12,header,8);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int err=mbedtls_chachapoly_setkey(&ctx,request_key) ||
        mbedtls_chachapoly_auth_decrypt(&ctx,n,header+8,aad,sizeof(aad),tag,image,image);
    mbedtls_chachapoly_free(&ctx);
    if(err){bad++;return 0;}
    good++;
    int restart=0, ok=0;
    if(op==1 && !n)ok=1;
    if(op==2 && !n){test_ticks=20;ok=1;}
    if(op==3 && active.state!=TRIAL){
        updating=1;
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=restart=install_bridge(n);
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
        strcpy(result,ok?"bridge_written":"bridge_failed");
        updating=0;
    }
    if(op==4){
        updating=1;
        ok=install_radio(n);
        snprintf(result,sizeof(result),"%s stage=%s",ok?"radio_written":"radio_failed",radio_stage);
        updating=0;
    }
    if(op==5){
        Profile p={0};
        if(parse_network(image,n,&p)){
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            ok=restart=stage_profile(p);
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
        }
    }
    if(op==6 && n==7 && !memcmp(image,"SETUP-4",7)){
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=restart=reset_wifi();
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
    }
    if(op==7 && n==1 && image[0]<=1){
        led_mask=!image[0];ok=1;
    }
    if(op==10 && n==7 && !memcmp(image,"TEST-AP",7) && active.state==NORMAL){
        ok=1;restart=2;
    }
    if(op==8 && n==0){candidate=0;learn_ticks=150;ok=1;}
    if(op==9 && n==1 && !learn_ticks && (!image[0]||image[0]==candidate) && active.state==NORMAL){
        Profile p=active;
        p.id[27]=image[0];
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=save_profile(p);
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
        if(ok){enabled_pin=image[0];candidate=0;}
    }
    int len=describe(ok);
    mbedtls_chachapoly_init(&ctx);
    if(len>0 && len<768 && !mbedtls_chachapoly_setkey(&ctx,reply_key) &&
       !mbedtls_chachapoly_encrypt_and_tag(&ctx,len,header+8,aad,sizeof(aad),image,image,tag)){
        transfer(fd,image,len,1);
        transfer(fd,tag,16,1);
    }
    mbedtls_chachapoly_free(&ctx);
    return restart;
}

#ifndef Q2_TEST
static int open_listener(int port)
{
    struct sockaddr_in server_addr;
    int one = 1;
    int poll_ms = 1000;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    server_addr.sin_addr.s_addr = INADDR_ANY;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) != 0 ||
        listen(fd, 2) != 0) {
        close(fd);
        return -1;
    }
    /* accept() returns every second, which drives the accept heartbeat. */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &poll_ms, sizeof(poll_ms));
    return fd;
}


#include "onboard.h"
#include "web.h"
#include "mdns.h"
static void service_task(void *arg)
{
    alive();
    self=provision;
    device_mutex_lock(RT_DEV_LOCK_FLASH);
    boot=identity_ok(&self)?reserve_epoch():0;
    int ready=boot && load_profile();
    device_mutex_unlock(RT_DEV_LOCK_FLASH);
    if(!ready){
        for(;;){alive();vTaskDelay(MS(1000));}
    }
    enabled_pin=(uint8_t)active.id[27];
    int ap=active.state==SETUP;
    if(ap){
        vTaskDelay(MS(5000));
        if(!begin_ap()){vTaskDelete(NULL);return;}
    } else {
        xTaskCreate(wifi_task,"qc_wifi",1024,NULL,tskIDLE_PRIORITY+1,NULL);
    }
    int server=open_listener(ap?80:9443);
    if(server<0){vTaskDelete(NULL);return;}
    int web=(!ap && web_init())?open_listener(443):-1, dns=-1;
    while(requests!=0xffffffffu){
        struct sockaddr_in addr;
        socklen_t size=sizeof(addr);
        alive();
        if(reset_request){
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            int saved=reset_wifi();
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
            if(saved)ota_platform_reset();
            reset_request=0;
        }
        if(active.state==TRIAL && (wifi_up || uptime()>105)){
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            int success=wifi_up;
            int saved=finish_trial(success);
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
            if(!saved||!success)ota_platform_reset();
        }
        if(active.state==LEGACY && wifi_up && !trial_ready){
            trial_ready=1;
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            Profile p=active;
            legacy_wifi(&p);
            p.state=NORMAL;
            if(p.ssid[0])save_profile(p);
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
        }
        if(active.state==LEGACY && !trial_ready && uptime()>135){
            /* Initially missing SDK profile. Only allow the private AP. */
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            Profile fallback={0};
            int saved=save_profile(fallback);
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
            if(saved)ota_platform_reset();
        }
        if(ap && uptime()>900){
            close(server);dhcps_deinit();wifi_off();
            for(;;){alive();vTaskDelay(MS(1000));}
        }
        int listener=server;
        if(web>=0 && wifi_up){
            if(dns==-1)dns=mdns_open();
            fd_set rd;
            FD_ZERO(&rd);
            FD_SET(server,&rd); FD_SET(web,&rd);
            if(dns>=0)FD_SET(dns,&rd);
            struct timeval wait={1,0};
            int max=server>web?server:web;
            if(dns>max)max=dns;
            if(select(max+1,&rd,NULL,NULL,&wait)<=0){vTaskDelay(1);continue;}
            if(dns>=0 && FD_ISSET(dns,&rd))mdns_answer(dns);
            if(!FD_ISSET(server,&rd)){
                if(!FD_ISSET(web,&rd))continue;
                listener=web;
            }
        }
        int fd=accept(listener,(struct sockaddr*)&addr,&size);
        if(fd<0){vTaskDelay(1);continue;}
        /* Allow the maintenance computer only. */
        if(!ap && listener!=web && addr.sin_addr.s_addr!=htonl(active.client)){
            close(fd);
            vTaskDelay(MS(50));
            continue;
        }
        int ms=4000;
        setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&ms,sizeof(ms));
        setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&ms,sizeof(ms));
        int restart=ap ? onboard(fd) : listener==web ? web_request(fd,addr.sin_addr.s_addr) : handle(fd);
        close(fd);
        if(restart==2){
            close(server);
            vTaskDelay(MS(1200));
            /* Temporary WPA2 beacon test only. No configuration listener.
             * Never persist this mode. A watchdog reset also exits it. */
            setup_active=1;
            if(begin_ap()){
                for(int i=0;i<60;i++){alive();vTaskDelay(MS(1000));}
            }
        }
        if(restart){vTaskDelay(MS(1000));ota_platform_reset();}
        vTaskDelay(MS(100));
    }
    vTaskDelete(NULL);
}

void example_socket_tcp_trx_1(void)
{
    serial_init(&uart, PA_7, PA_6);
    serial_baud(&uart,115200);
    serial_format(&uart,8,ParityNone,1);
    serial_set_flow_control(&uart,FlowControlNone,NC,NC);
    serial_irq_handler(&uart,uart_irq,(uint32_t)&uart);
    serial_irq_set(&uart,RxIrq,1);
    gpio_init(&wifi_led,PC_1);
    gpio_init(&mesh_led,PC_0);
    gpio_dir(&wifi_led,PIN_OUTPUT);
    gpio_dir(&mesh_led,PIN_OUTPUT);
    test_ticks=20;
    alive();
    xTaskCreate(health_task,(const char*)"qc_health",768,NULL,tskIDLE_PRIORITY+5,NULL);
    xTaskCreate(service_task,(const char*)"qc_maint",2048,NULL,tskIDLE_PRIORITY+2,NULL);
}
#endif
