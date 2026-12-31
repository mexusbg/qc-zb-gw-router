/* q4 configuration. The public image is inert until provisioned.
 * Private fields are patched locally. No credentials in the public build. */
#define CFG0 0x174000u
#define CFG1 0x175000u
#define FAST_PAGE 0x7f000u
#define SETUP 0u
#define TRIAL 1u
#define NORMAL 2u
#define LEGACY 3u
typedef struct {
    char marker[16];
    uint8_t keys[64];
    char id[25], ap[25];
    uint8_t pad[2];
    uint32_t client, checksum;
} Identity;
typedef struct {
    uint32_t magic, seq, state, client;
    char ssid[36], pass[64], id[28];
    uint32_t checksum;
} Profile;
typedef char identity_size[(sizeof(Identity)==140 && sizeof(Profile)==148)?1:-1];
/* Volatile prevents the compiler from folding the unprovisioned defaults. */
static volatile Identity provision = {"QC4-SEED-v1"};
static Identity self;
static Profile active,previous;
static unsigned cfg_page;
static volatile unsigned trial_ready;
#define request_key self.keys
#define reply_key (self.keys+32)
#define DEVICE_ID self.id
static uint32_t crc32q(const void *src,unsigned n){
    uint32_t c=0xffffffff;
    const uint8_t *p=src;
    while(n--){
        c^=*p++;
        for(int i=0;i<8;i++)c=(c>>1)^((c&1)?0xedb88320u:0);
    }
    return ~c;
}
static int printable(const char *s,unsigned lo,unsigned hi){
    for(unsigned i=0;i<=hi;i++){
        if(!s[i])return i>=lo;
        if(s[i]<32 || s[i]>126)return 0;
    }
    return 0;
}
static int valid_client(unsigned ip){
    return (ip>>24)>0 && (ip>>24)<224 && (ip>>24)!=127;
}
static int identity_ok(const Identity *id){
    return !memcmp(id->marker,"QC4-SEED-v1",12) && printable(id->id,24,24) &&
        printable(id->ap,24,24) && memcmp(id->keys,id->keys+32,32) &&
        (!id->client||valid_client(id->client)) &&
        id->checksum==crc32q(id,sizeof(*id)-4);
}
static int compatible(const uint8_t *data,unsigned len){
    if(!contains(data,len,"QC-WRG1-config-v1"))return 0;
    for(unsigned i=0;i+sizeof(Identity)<=len;i+=4)
        if(!memcmp(data+i,&self,sizeof(self)))return 1;
    return 0;
}
static int profile_ok(const Profile *p){
    if(p->magic!=0x51434634 || !p->seq || memcmp(p->id,self.id,25) ||
        p->checksum!=crc32q(p,sizeof(*p)-4))return 0;
    if(p->state==SETUP)return !p->client;
    if(!valid_client(p->client))return 0;
    if(p->state==LEGACY)return self.client==p->client;
    return (p->state==TRIAL||p->state==NORMAL) &&
        printable(p->ssid,1,32) && printable(p->pass,8,63);
}
static int read_profile(unsigned page,Profile *p){
    return flash_stream_read(&spi,page,sizeof(*p),(uint8_t*)p)==1 && profile_ok(p);
}
static int save_profile(Profile p){
    unsigned page=cfg_page==CFG0?CFG1:CFG0;
    uint32_t v=read32(page);
    if(v!=0xffffffff && v!=0x51434634)return 0;
    p.magic=0x51434634;
    p.seq=active.seq+1;
    memcpy(p.id,self.id,25);
    p.checksum=crc32q(&p,sizeof(p)-4);
    if(!profile_ok(&p))return 0;
    Profile test;
    flash_erase_sector(&spi,page);
    if(flash_stream_write(&spi,page,sizeof(p),(uint8_t*)&p)!=1 ||
        !read_profile(page,&test) || memcmp(&test,&p,sizeof(p)))return 0;
    previous=active;
    active=p;
    cfg_page=page;
    return 1;
}
static int load_profile(void){
    Profile a,b;
    int x=read_profile(CFG0,&a), y=read_profile(CFG1,&b);
    memset(&previous,0,sizeof(previous));
    if(x||y){
        cfg_page=x&&(!y||a.seq>b.seq)?CFG0:CFG1;
        active=cfg_page==CFG0?a:b;
        if(x&&y)previous=cfg_page==CFG0?b:a;
        return 1;
    }
    cfg_page=0;
    memset(&active,0,sizeof(active));
    active.state=self.client?LEGACY:SETUP;
    active.client=self.client;
    return save_profile(active);
}
static void legacy_wifi(Profile *p){
    /* SDK wlan_fast_reconnect begins with 36 bytes ESSID then passphrase. */
    uint8_t data[104];
    if(flash_stream_read(&spi,FAST_PAGE,sizeof(data),data)==1 &&
        printable((char*)data,1,32) && printable((char*)data+36,8,63)){
        strcpy(p->ssid,(char*)data);
        strcpy(p->pass,(char*)data+36);
    }
}
static int stage_profile(Profile p){
    if(active.state==TRIAL)return 0;
    /* Keep a bootable fallback before invalidating the SDK cache. */
    if(active.state==LEGACY){
        Profile old=active;
        legacy_wifi(&old);
        if(!old.ssid[0])return 0;
        old.state=NORMAL;
        if(!save_profile(old))return 0;
    }
    p.id[27]=active.id[27];
    p.state=TRIAL;
    if(!save_profile(p))return 0;
    flash_erase_sector(&spi,FAST_PAGE);
    return 1;
}
static int finish_trial(int success){
    if(active.state!=TRIAL)return 0;
    Profile p=success?active:previous;
    if(success)p.state=NORMAL;
    else if(!profile_ok(&p)||p.state!=NORMAL)memset(&p,0,sizeof(p));
    if(!save_profile(p))return 0;
    if(!success)flash_erase_sector(&spi,FAST_PAGE);
    return 1;
}
static int reset_wifi(void){
    Profile p={0};
    if(!save_profile(p))return 0;
    flash_erase_sector(&spi,FAST_PAGE);
    flash_erase_sector(&spi,cfg_page==CFG0?CFG1:CFG0);
    return 1;
}
static int parse_ipv4(const char *s,unsigned *out){
    unsigned v=0;
    for(int i=0;i<4;i++){
        unsigned oct=0,n=0;
        while(*s>='0'&&*s<='9'){
            if(++n>3)return 0;
            oct=oct*10+(*s++-'0');
        }
        if(!n||oct>255||*s!=(i==3?0:'.'))return 0;
        v=(v<<8)|oct;
        s++;
    }
    *out=v;
    return valid_client(v);
}
static int parse_network(uint8_t *data,unsigned n,Profile *p){
    if(!n || n>114 || memchr(data,0,n))return 0;
    data[n]=0;
    char *ip=(char*)data,*ssid=strchr(ip,'\n');
    if(!ssid)return 0;
    *ssid++=0;
    char *pass=strchr(ssid,'\n');
    if(!pass)return 0;
    *pass++=0;
    if(!parse_ipv4(ip,&p->client)||!printable(ssid,1,32)||!printable(pass,8,63))return 0;
    strcpy(p->ssid,ssid);strcpy(p->pass,pass);
    return 1;
}
