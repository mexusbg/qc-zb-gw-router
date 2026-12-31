/* Single HTTPS session in external RAM. Shared staging buffer and flash
 * operations are serialized with the maintenance socket by service_task. */
#include "bearssl.h"
#include "mobile-page.h"
typedef struct {
    char marker[16];
    uint8_t key[32],seed[32],password[32];
    uint32_t length;
    uint8_t der[640];
    uint32_t crc;
} WebRecord;
typedef char web_size[sizeof(WebRecord)==760?1:-1];
static volatile WebRecord web_seed={"QC5-HTTPS-v1"};
static WebRecord web_cfg;
static br_ssl_server_context tls;
static br_x509_certificate certificate;
static br_ec_private_key tls_key;
static br_sslio_context io;
/* Reuse TLS handshakes only. Authorization remains per request. */
static br_ssl_session_cache_lru sessions;
static unsigned char session_store[600];
static unsigned cache_time;
static uint8_t iobuf[BR_SSL_BUFSIZE_BIDI];
static char headers[4097], response[500];
static unsigned web_start,blocked_until;
static int web_init(void){
    web_cfg=web_seed;
    if(!web_cfg.length || web_cfg.length>sizeof(web_cfg.der) ||
        web_cfg.crc!=crc32q(&web_cfg,sizeof(web_cfg)-4) || !boot)return 0;
    certificate.data=web_cfg.der; certificate.data_len=web_cfg.length;
    tls_key.curve=BR_EC_secp256r1; tls_key.x=web_cfg.key; tls_key.xlen=32;
    br_ssl_server_init_minf2c(&tls,&certificate,1,&tls_key);
    br_ssl_engine_add_flags(&tls.eng,BR_OPT_NO_RENEGOTIATION);
    br_ssl_engine_set_buffer(&tls.eng,iobuf,sizeof(iobuf),1);
    /* Independent random seed per unit and unique monotonic epoch.
     * BearSSL keeps its DRBG state over all connections in this boot. */
    br_ssl_engine_inject_entropy(&tls.eng,web_cfg.seed,32);
    br_ssl_engine_inject_entropy(&tls.eng,&boot,sizeof(boot));
    return 1;
}
static int web_read(void *arg,unsigned char *p,size_t n){
    if((unsigned)(xTaskGetTickCount()-web_start)>MS(90000))return -1;
    alive();
    int r=recv(*(int*)arg,p,n>2048?2048:n,0);
    return r>0?r:-1;
}
static int web_write(void *arg,const unsigned char *p,size_t n){
    if((unsigned)(xTaskGetTickCount()-web_start)>MS(240000))return -1;
    alive();
    int r=send(*(int*)arg,p,n>2048?2048:n,0);
    return r>0?r:-1;
}
static void answer(int status,const char *body){
    int len=snprintf(response,sizeof(response),
        "HTTP/1.1 %u %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\nContent-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n\r\n",
        status,status==200?"OK":"Rejected",body==mobile_page?"text/html":"text/plain",(unsigned)strlen(body));
    if(len>0 && len<(int)sizeof(response) &&
        !br_sslio_write_all(&io,response,len) && !br_sslio_write_all(&io,body,strlen(body)))
        br_sslio_flush(&io);
}
static int equal_digest(const uint8_t *a,const uint8_t *b){
    volatile unsigned diff=0;
    for(int i=0;i<32;i++)diff|=a[i]^b[i];
    return diff==0;
}
static int check_digest(const char *hex,unsigned n){
    uint8_t hash[32],expected[32]={0};
    if(!hex||strlen(hex)!=64)return 0;
    for(int i=0;i<64;i++){
        int c=hex[i];
        if(c>='0'&&c<='9')c-='0';
        else if(c>='a'&&c<='f')c=c-'a'+10;
        else return 0;
        expected[i/2]=expected[i/2]*16+c;
    }
    br_sha256_context h;
    br_sha256_init(&h);br_sha256_update(&h,image,n);br_sha256_out(&h,hash);
    return equal_digest(hash,expected);
}
/* Preserve this device's two identities when accepting release templates.
 * Validate the input checksum BEFORE substitution and again before write. */
static int insert_record(unsigned n,const void *record,unsigned size){
    unsigned found=0;
    for(unsigned i=16;i+size<=n-4;i+=4){
        if(memcmp(image+i,record,16))continue;
        if(!memcmp(image+i,record,size)){found++;continue;}
        unsigned j=16;
        while(j<size && !image[i+j])j++;
        if(j==size){memcpy(image+i,record,size);found++;}
    }
    return found==1;
}
static int prepare_bridge(unsigned n){
    if(!bridge_image(image,n) || !insert_record(n,&self,sizeof(self)) ||
       !insert_record(n,&web_cfg,sizeof(web_cfg)))return 0;
    uint32_t sum=0;
    for(unsigned i=0;i<n-4;i++)sum+=image[i];
    memcpy(image+n-4,&sum,4);
    return compatible(image,n)&&bridge_image(image,n);
}
static int action(const char *path,unsigned n,const char *digest){
    int ok=0,restart=0;
    if(!strcmp(path,"/status")&&!n){
        int len=describe(1);
        if(len>0&&len<768)answer(200,(char*)image);
        return 0;
    }
    if(!strcmp(path,"/lamps")&&!n){test_ticks=20;ok=1;}
    if(!strcmp(path,"/led")&&n==1&&(image[0]=='0'||image[0]=='1')){
        led_mask=image[0]=='0';ok=1;
    }
    if(!strcmp(path,"/learn")&&!n&&!learn_ticks){candidate=0;learn_ticks=150;ok=1;}
    if(!strcmp(path,"/pin")&&n==1&&!learn_ticks&&active.state==NORMAL&&
       (!image[0]||(image[0]==candidate&&candidate<=96))){
        Profile p=active;p.id[27]=image[0];
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=save_profile(p);
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
        if(ok){enabled_pin=image[0];candidate=0;}
    }
    if(!strcmp(path,"/wifi")&&n<=114){
        Profile p={0};
        if(parse_network(image,n,&p)){
            device_mutex_lock(RT_DEV_LOCK_FLASH);
            ok=restart=stage_profile(p);
            device_mutex_unlock(RT_DEV_LOCK_FLASH);
        }
    }
    if(!strcmp(path,"/reset")&&n==5&&!memcmp(image,"RESET",5)){
        device_mutex_lock(RT_DEV_LOCK_FLASH);
        ok=restart=reset_wifi();
        device_mutex_unlock(RT_DEV_LOCK_FLASH);
    }
    int apply=!strncmp(path,"/install/",9);
    if((apply||!strncmp(path,"/check/",7))&&active.state==NORMAL&&check_digest(digest,n)){
        const char *target=path+(apply?9:7);
        int bridge=!strcmp(target,"bridge");
        ok=bridge?prepare_bridge(n):!strcmp(target,"radio")&&radio_image(image,n);
        if(ok&&apply){
            updating=1;
            if(bridge){
                device_mutex_lock(RT_DEV_LOCK_FLASH);
                ok=restart=install_bridge(n);
                device_mutex_unlock(RT_DEV_LOCK_FLASH);
            }else ok=install_radio(n);
            updating=0;
            strcpy(result,ok?"written":"write_failed");
        }
    }
    answer(ok?200:400,ok?(restart?"Restarting":"OK"):"Rejected. Check settings, file and checksum.");
    return restart;
}
static int serve_https(const char *ip){
    char *end=NULL;
    unsigned got=0;
    while(got<sizeof(headers)-1){
        int r=br_sslio_read(&io,headers+got,sizeof(headers)-1-got);
        if(r<=0)return 0;
        got+=r;headers[got]=0;
        end=strstr(headers,"\r\n\r\n");
        if(end)break;
    }
    if(!end)return 0;
    unsigned pending=got-(end+4-headers);
    end[2]=0;
    char *line=strstr(headers,"\r\n");
    if(!line)return 0;
    *line=0;
    char *host=NULL,*origin=NULL,*pass=NULL,*length=NULL,*digest=NULL;
    for(char *p=line+2;p<end;){
        char *next=strstr(p,"\r\n");
        if(!next)return 0;
        *next=0;
        char *value=strchr(p,':');
        if(!value)return 0;
        *value++=0;
        while(*value==' '||*value=='\t')value++;
        for(char *k=p;*k;k++)if(*k>='A'&&*k<='Z')*k+='a'-'A';
        char **field=NULL;
        if(!strcmp(p,"host"))field=&host;
        if(!strcmp(p,"origin"))field=&origin;
        if(!strcmp(p,"x-qc-password"))field=&pass;
        if(!strcmp(p,"content-length"))field=&length;
        if(!strcmp(p,"x-qc-sha256"))field=&digest;
        if(!strcmp(p,"transfer-encoding"))return 0;
        if(field){if(*field)return 0;*field=value;}
        p=next+2;
    }
    if(!host||(strcmp(host,ip)&&strcmp(host,"zigbee-router.local")))return 0;
    if(!strcmp(headers,"GET / HTTP/1.1")){answer(200,mobile_page);return 0;}
    if(strncmp(headers,"POST /",6)||!origin||strncmp(origin,"https://",8)||
       strcmp(origin+8,host)||!pass||!length||!*length){
        answer(403,"Unauthorized");return 0;
    }
    if(blocked_until && (int32_t)(blocked_until-uptime())>0){answer(429,"Wait a few seconds");return 0;}
    br_sha256_context h;
    uint8_t hash[32];
    br_sha256_init(&h);br_sha256_update(&h,pass,strlen(pass));br_sha256_out(&h,hash);
    if(!equal_digest(web_cfg.password,hash)){
        blocked_until=uptime()+3;answer(403,"Invalid password");return 0;
    }
    blocked_until=0;
    char *path=headers+5,*ver=strchr(path,' ');
    if(!ver||strcmp(ver," HTTP/1.1"))return 0;
    *ver=0;
    unsigned n=0;
    for(char *p=length;*p;p++){
        if(*p<'0'||*p>'9')return 0;
        n=n*10+(*p-'0');
        if(n>sizeof(image))return 0;
    }
    if(pending>n)return 0;
    memcpy(image,end+4,pending);
    if(n>pending && br_sslio_read_all(&io,image+pending,n-pending))return 0;
    return action(path,n,digest);
}
static int web_request(int fd,uint32_t addr){
    uint32_t local=xnetif[0].ip_addr.addr,mask=xnetif[0].netmask.addr;
    /* Some installations route a separate management WLAN to IoT.
     * Permit its private /24 only when explicitly selected by the owner. */
    unsigned pc=active.client;
    int private_pc=(pc>>24)==10 || (pc>>20)==0xac1 || (pc>>16)==0xc0a8;
    if((!mask || ((addr^local)&mask)) &&
       !(private_pc && ((htonl(addr)^pc)>>8)==0))return 0;
    char ip[16];
    uint8_t *p=(uint8_t*)&local;
    snprintf(ip,sizeof(ip),"%u.%u.%u.%u",p[0],p[1],p[2],p[3]);
    web_start=xTaskGetTickCount();
    if(!cache_time || (unsigned)(uptime()-cache_time)>=300){
        memset(session_store,0,sizeof(session_store));
        br_ssl_session_cache_lru_init(&sessions,session_store,sizeof(session_store));
        br_ssl_server_set_cache(&tls,&sessions.vtable);
        cache_time=uptime();
    }
    if(!br_ssl_server_reset(&tls))return 0;
    br_sslio_init(&io,&tls.eng,web_read,&fd,web_write,&fd);
    int restart=serve_https(ip);
    memset(headers,0,sizeof(headers));
    return restart;
}
