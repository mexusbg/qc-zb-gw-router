#!/usr/bin/env bash
# Native test of the actual settings handler with simulated Ember and NVM3.
set -eu
cd "$(dirname "$0")/.."
temp=$(mktemp -d)
trap 'rm -f "$temp/pwr"; rmdir "$temp"' EXIT
{
cat <<'EOF'
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#define EMBER_SUCCESS 0
#define ECODE_NVM3_OK 0
#define nvm3_defaultHandle 0
static int8_t power = 10;
static int8_t emberGetRadioPower(void){return power;}
static int fault, writes;
static int emberSetRadioPower(int8_t p){if(fault==1)return 1;power=fault==2&&p==18?19:p;return 0;}
static void report_health(void){}
#define nvm3_writeData(h,k,d,s) (writes++,fault==3)
EOF
sed -n '/^#define SETTINGS_KEY/,/^static Settings prefs/p; /^static bool apply_power(/,/^bool emberAfPreCommandReceivedCallback(/{ /^bool emberAfPreCommandReceivedCallback(/!p; }' radio/router/app.c
cat <<'EOF'
int main(void){
 assert(prefs.power==10 && prefs.version==4);
 for(int i=0;i<=19;i++){
   assert(change_setting(0x5104,0x28,i)==0 && power==i && prefs.power==i);
 }
 for(int i=20;i<=255;i++) assert(change_setting(0x5104,0x28,i)==0x87 && power==19);
 assert(writes==20);
 for(fault=1;fault<=3;fault++) assert(change_setting(0x5104,0x28,18)!=0 && prefs.power==19 && power==19);
 fault=0;assert(change_setting(0x5104,0x28,10)==0 && power==10);
 assert(change_setting(0x5104,0x10,1)==0x87 && power==10);
 return 0;
}
EOF
} | gcc -Wall -Werror -x c - -o "$temp/pwr"
"$temp/pwr"
echo "PASS C handler: 0..19, rejected 20..255, readback mismatch, driver failure, NVM write failure and rollback"
