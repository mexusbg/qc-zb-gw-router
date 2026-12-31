/* Router bridge q3, compatible with q2 management and r3 telemetry. */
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
#include "q2-private.h"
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
        int online=dhcp_supplied_address(&xnetif[0]) && wifi_is_connected_to_ap()==RTW_SUCCESS;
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
        if(strstr(telemetry," led=0 "))a=b=0;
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
    if(!bridge_image(image,n) || !contains(image,n,DEVICE_ID))return 0;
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
    if(op==3){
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
    char line[256];
    taskENTER_CRITICAL();
    memcpy(line,telemetry,sizeof(line));
    taskEXIT_CRITICAL();
    device_mutex_lock(RT_DEV_LOCK_FLASH);
    unsigned slot=current_slot();
    device_mutex_unlock(RT_DEV_LOCK_FLASH);
    int len=snprintf((char*)image,768,
        "%s QC-WRG1-managed-v1 build=q3 id=" DEVICE_ID " up=%u heap=%u slot=%u boot=%u rssi=%d wifi_drops=%u uart_drops=%u accepted=%u auth_errors=%u last=%s fresh=%d %s",
        ok?"OK":"ERR",uptime(),(unsigned)xPortGetFreeHeapSize(),slot,boot,rssi,wifi_drops,drops,good,bad,result,fresh(),line);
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


#if QCGW_HAS_WIFI
#include "qcgw-wifi.h"

/*
 * Join the built-in network when no saved profile has connected. wifi_connect()
 * hands a successful join to the fast-connect example, which stores it in flash
 * (0x7F000), so later boots reconnect on their own.
 */
static void wifi_task(void *param)
{
    (void)param;
    vTaskDelay(pdMS_TO_TICKS(20000));
    for (;;) {
        if (dhcp_supplied_address(&xnetif[0]) == 0 && wifi_is_connected_to_ap() != RTW_SUCCESS) {
            printf("\n[QCGW] Joining the built-in Wi-Fi network\n");
            int ret = wifi_connect((char *)QCGW_WIFI_SSID, RTW_SECURITY_WPA2_AES_PSK,
                                   (char *)QCGW_WIFI_PASSWORD, strlen(QCGW_WIFI_SSID),
                                   strlen(QCGW_WIFI_PASSWORD), -1, NULL);
            if (ret == RTW_SUCCESS) {
                LwIP_DHCP(0, DHCP_START);
            } else {
                printf("\n[QCGW] Wi-Fi join failed (%d)\n", ret);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(60000));
    }
}
#endif


static void service_task(void *arg)
{
    alive();
    device_mutex_lock(RT_DEV_LOCK_FLASH);
    boot=reserve_epoch();
    device_mutex_unlock(RT_DEV_LOCK_FLASH);
    if(!boot){
        printf("\n[QC] maintenance disabled: slot/epoch check failed\n");
        for(;;){alive();vTaskDelay(MS(1000));}
    }
    int server=open_listener(9443);
    if(server<0){vTaskDelete(NULL);return;}
    while(requests!=0xffffffffu){
        struct sockaddr_in addr;
        socklen_t size=sizeof(addr);
        alive();
        int fd=accept(server,(struct sockaddr*)&addr,&size);
        if(fd<0){vTaskDelay(1);continue;}
        /* Allow the maintenance computer only. */
        if(addr.sin_addr.s_addr!=htonl(QCGW_CLIENT_IPV4)){
            close(fd);
            vTaskDelay(MS(50));
            continue;
        }
        int ms=4000;
        setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&ms,sizeof(ms));
        setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&ms,sizeof(ms));
        int restart=handle(fd);
        close(fd);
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
#if QCGW_HAS_WIFI
    xTaskCreate(wifi_task,(const char*)"qc_wifi",1024,NULL,tskIDLE_PRIORITY+1,NULL);
#endif
}
#endif
