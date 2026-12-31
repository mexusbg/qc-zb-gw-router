/* This web listener exists only during isolated WPA2 setup. */
#ifndef Q2_TEST
#include <dhcp/dhcps.h>
#include "setup-page.h"
static int begin_ap(void){
    char ssid[32];
    snprintf(ssid,sizeof(ssid),"QC-GW-Setup-%.6s",self.id);
    struct ip_addr ip,mask;
    IP4_ADDR(&ip,192,168,4,1);
    IP4_ADDR(&mask,255,255,255,0);
    dhcps_deinit();
    wifi_off();
    vTaskDelay(MS(250));
    netif_set_addr(&xnetif[0],&ip,&mask,&ip);
    if(wifi_on(RTW_MODE_AP)<0 ||
       wifi_start_ap(ssid,RTW_SECURITY_WPA2_AES_PSK,self.ap,strlen(ssid),24,6)<0)return 0;
    vTaskDelay(MS(1500));
    if(xnetif[0].ip_addr.addr!=ip.addr)return 0;
    dhcps_init(&xnetif[0]);
    setup_active=1;
    return 1;
}
#else
static const char setup_page[]="QC-GW-Setup";
#endif
static void reply_http(int fd,const char *status,const char *body){
    char header[320];
    int n=snprintf(header,sizeof(header),"HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\nCache-Control: no-store\r\nX-Frame-Options: DENY\r\nConnection: close\r\n\r\n",status,(unsigned)strlen(body));
    if(n>0&&n<(int)sizeof(header)&&transfer(fd,(uint8_t*)header,n,1))
        transfer(fd,(uint8_t*)body,strlen(body),1);
}
static int onboard(int fd){
    char *req=(char*)image,*end=NULL;
    unsigned n=0,start=xTaskGetTickCount();
    while(n<3072 && (unsigned)(xTaskGetTickCount()-start)<MS(5000)){
        int k=recv(fd,req+n,3072-n,0);
        if(k<=0)return 0;
        n+=k;req[n]=0;
        if((end=strstr(req,"\r\n\r\n")))break;
    }
    if(!end||!setup_active)return 0;
    end[2]=0;
    char *line=strstr(req,"\r\n");
    if(!line)return 0;
    for(char *p=line;p<end;p++)if(*p>='A'&&*p<='Z')*p+='a'-'A';
    if(!strstr(req,"\r\nhost: 192.168.4.1\r\n"))return 0;
    if(!strncmp(req,"GET / HTTP/1.",13)){
        reply_http(fd,"200 OK",setup_page);return 0;
    }
    char *sz=strstr(req,"\r\ncontent-length: ");
    if(strncmp(req,"POST /setup HTTP/1.",19)||!sz ||
       !strstr(req,"\r\norigin: http://192.168.4.1\r\n")||
       !strstr(req,"\r\nx-qc-setup: 1\r\n"))return 0;
    unsigned len=0;
    sz+=18;
    while(*sz>='0'&&*sz<='9'){len=len*10+(*sz++-'0');if(len>114)return 0;}
    char *body=end+4;
    unsigned got=n-(body-req);
    if(!len||*sz!='\r'||got>len||!transfer(fd,(uint8_t*)body+got,len-got,0))return 0;
    Profile p={0};
    int ok=0;
    if(parse_network((uint8_t*)body,len,&p)){
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=stage_profile(p);
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
    }
    reply_http(fd,ok?"200 OK":"400 Bad Request",ok?"Saved":"Rejected");
    return ok;
}
#ifndef Q2_TEST
static void wifi_task(void *arg){
    vTaskDelay(MS(16000));
    for(;;){
        if(!setup_active && active.state!=SETUP && !wifi_up){
            Profile p=active;
            if(p.state==LEGACY){
                device_mutex_lock(RT_DEV_LOCK_FLASH);
                legacy_wifi(&p);
                device_mutex_unlock(RT_DEV_LOCK_FLASH);
            }
            if(wifi_is_connected_to_ap()==RTW_SUCCESS ||
              (p.ssid[0]&&wifi_connect(p.ssid,RTW_SECURITY_WPA2_AES_PSK,p.pass,
                    strlen(p.ssid),strlen(p.pass),-1,NULL)==RTW_SUCCESS))
                LwIP_DHCP(0,DHCP_START);
        }
        vTaskDelay(MS(30000));
    }
}
#endif
