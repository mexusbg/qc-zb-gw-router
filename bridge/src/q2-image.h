/* Same bounds and image rules in the bridge and host tests. */
#include <stdint.h>
#include <string.h>
#define SLOT_A 0xb000u
#define SLOT_B 0x177000u
#define IMAGE_MAX (0x7f000u-SLOT_A)
#define VALID 0x35393138u
#define RETIRED 0x35393130u
#define SUFFIX 0x31313738u
#define RADIO_LIMIT 0x77000u

static unsigned word(const uint8_t *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (unsigned)p[3]<<24;
}

static int contains(const uint8_t *p, unsigned n, const char *s)
{
    unsigned k = strlen(s);
    for (; n>=k; ++p, --n) if (*p == *s && !memcmp(p,s,k)) return 1;
    return 0;
}

static int bridge_image(const uint8_t *p, unsigned n)
{
    if(n < 64 || n > IMAGE_MAX+4 || (n&3) || word(p+4)!=0x10006000 ||
       word(p+8)!=0xffffffff || word(p+12)!=0xffffffff || word(p)>n-36) return 0;
    unsigned off = word(p)+16;
    if(word(p+off+4)!=0x30000000 || word(p+off)!=n-off-20) return 0;
    unsigned sum=0;
    for(unsigned i=0;i<n-4;i++) sum+=p[i];
    return word(p+n-4)==sum && contains(p,n,"QC-WRG1-managed-v1");
}

/* Admit only our plain, single program-record, app-only Gecko file.
 * No erase, compressed, bootloader, arbitrary-address or NVM3 records. */
static int radio_image(const uint8_t *p, unsigned n)
{
    if(n<100 || n>RADIO_LIMIT+76 || word(p)!=0x03a617eb || word(p+4)!=8 ||
       word(p+16)!=0xf40a0af4 || word(p+20)!=28 || word(p+52)!=0xfd0303fd ||
       word(p+56)!=n-72 || word(p+60)!=0 ||
       word(p+n-12)!=0xfc0404fc || word(p+n-8)!=4) return 0;
    uint32_t crc=0xffffffff;
    for(unsigned i=0;i<n;i++){
        crc^=p[i];
        for(int b=0;b<8;b++) crc=(crc>>1)^((crc&1)?0xedb88320u:0);
    }
    return crc==0xdebb20e3 && contains(p,n,"TYZS3-router") && contains(p,n,"QCR3 joined=");
}

static uint16_t xcrc(const uint8_t *p)
{
    uint16_t crc=0;
    for(unsigned i=0;i<128;i++){
        crc^=(uint16_t)p[i]<<8;
        for(int j=0;j<8;j++) crc=(crc<<1)^((crc&0x8000)?0x1021:0);
    }
    return crc;
}
