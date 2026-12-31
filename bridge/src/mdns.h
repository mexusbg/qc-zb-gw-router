/* Single A record for one gateway per LAN. Never relay LAN queries. */
static int mdns_open(void){
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0)return -2;
    struct sockaddr_in local={0};
    local.sin_family=AF_INET;
    local.sin_port=htons(5353);
    struct ip_mreq group;
    group.imr_multiaddr.s_addr=htonl(0xe00000fb);
    group.imr_interface.s_addr=xnetif[0].ip_addr.addr;
    if(bind(fd,(struct sockaddr*)&local,sizeof(local)) ||
       setsockopt(fd,IPPROTO_IP,IP_ADD_MEMBERSHIP,&group,sizeof(group))){
        close(fd);return -2;
    }
    uint8_t ttl=255;
    setsockopt(fd,IPPROTO_IP,IP_MULTICAST_TTL,&ttl,sizeof(ttl));
    return fd;
}
static void mdns_answer(int fd){
    static const char name[]="\015zigbee-router\005local";
    static unsigned last;
    uint8_t q[512],r[80]={0,0,0x84,0,0,0,0,1};
    struct sockaddr_in addr;
    socklen_t sl=sizeof(addr);
    int len=recvfrom(fd,q,sizeof(q),0,(struct sockaddr*)&addr,&sl);
    uint32_t local=xnetif[0].ip_addr.addr,mask=xnetif[0].netmask.addr;
    if(len<12 || (q[2]&0xf8) || q[4] || !q[5] || !mask ||
       ((local^addr.sin_addr.s_addr)&mask) || uptime()==last)return;
    unsigned off=12+sizeof(name);
    if(len<(int)off+4 || memcmp(q+12,name,sizeof(name)) ||
       q[off] || (q[off+1]!=1&&q[off+1]!=255) ||
       (q[off+2]&127) || q[off+3]!=1)return;
    last=uptime();
    memcpy(r+12,name,sizeof(name));
    if(addr.sin_port!=htons(5353)){
        memcpy(r,q,2);r[5]=1;memcpy(r+off,q+off,4);
        off+=4;r[off++]=0xc0;r[off++]=12;
    }else if(!(q[off+2]&128))addr.sin_addr.s_addr=htonl(0xe00000fb);
    static const uint8_t a[]={0,1,0,1,0,0,0,10,0,4};
    memcpy(r+off,a,sizeof(a));off+=sizeof(a);
    memcpy(r+off,&local,4);
    sendto(fd,r,off+4,0,(struct sockaddr*)&addr,sl);
}
