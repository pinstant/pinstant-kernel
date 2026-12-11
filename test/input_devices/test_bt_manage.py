"""Run production management queue, status, pairing and player LEDs with device stubs."""
from pathlib import Path
import os,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
src=(root/'src/kernel/bt_chip.c').read_text();code=src[src.index('// ---- Devices overlay management:'):]
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "inputdev.h"
#include "bt_manage.h"
#include "bt/bt_host.h"
#include "bt/bt_store.h"
#include "bt/bt_pads.h"
#include "bt/bt_hid.h"
#define NET_GUARD ((void)0)
#define USE_BT 1
#define B_UP 1
static struct {int st;} B={1};static struct bt_host HOST;static struct bts STORE;static struct hci HCI;
static struct {int slot,kind;} hp[BT_MAX_DEV];static struct bt_hid standard_hid[BT_MAX_DEV];
static int host_on=1,scans,connects,disconnects,saves,send_fail,sends,last_op;static uint64_t tm=1000;static uint8_t last_addr[6],sent[96],sw_counter;
static uint64_t now_us(void){return tm;}
int bt_host_connect_le(struct bt_host*b,const uint8_t a[6],uint8_t at){(void)at;return bt_host_connect(b,a);}
static int store_save(void){saves++;return 0;}
static void store_forget_backup(void){}
void bt_host_tick(struct bt_host*b,uint64_t now){assert(b==&HOST&&now==tm);}
void bt_host_scan(struct bt_host*b,int seconds){assert(seconds==10);b->pairing=1;b->scanning=1;scans++;}
int bt_host_connect(struct bt_host*b,const uint8_t a[6]){connects++;memcpy(last_addr,a,6);for(int i=0;i<BT_MAX_DEV;i++)if(b->dev[i].state==BD_FREE){memcpy(b->dev[i].addr,a,6);b->dev[i].state=BD_CONNECTING;return i;}return -1;}
void bt_host_disconnect(struct bt_host*b,int dev){disconnects++;b->dev[dev].state=BD_FREE;}
int bt_host_hid_send(struct bt_host*b,int dev,int intr,const uint8_t*p,size_t n){(void)b;(void)dev;assert(intr==1&&n<=sizeof sent);sends++;memcpy(sent,p,n);return send_fail?-1:0;}
int hci_cmd(struct hci*h,uint16_t op,const void*p,uint8_t n,hci_done_fn fn,void*ctx){(void)h;(void)p;(void)n;(void)fn;(void)ctx;last_op=op;return 0;}
'''
tests=r'''
int main(void){
 for(int i=0;i<BT_MAX_DEV;i++)hp[i].slot=-1;
 uint8_t address[6]={1,2,3,4,5,6},secret[16];memset(secret,0xaa,sizeof secret);bts_init(&STORE);bts_remember(&STORE,address,secret,4);bts_set_info(&STORE,address,"Saved keyboard","keyboard",0);
 struct bt_device_info rows[32];int n=bt_devices(rows,32);assert(n==1&&rows[0].paired&&rows[0].supported);for(size_t p=0;p+16<=sizeof rows[0];p++)assert(memcmp((char*)rows+p,secret,16));
 assert(!bt_devices_scan()&&scans==1&&!HOST.pairing);bt_manage_found(address,0x2540,"Nearby keyboard");assert(bt_manage_class(address)==0x2540&&!strcmp(bt_manage_name(address),"Nearby keyboard"));
 assert(!bt_device_action(address,BT_DEVICE_CONNECT)&&!connects);uint8_t saved[6];memcpy(saved,address,6);address[0]=99;bt_manage_tick();assert(connects==1&&!memcmp(last_addr,saved,6)&&HOST.targeted_pairing&&!memcmp(HOST.pairing_addr,saved,6));
 char prompt[96];bt_manage_passkey(saved,123456);assert(bt_pair_prompt(prompt,sizeof prompt)&&strstr(prompt,"123456"));tm+=40000000;bt_manage_tick();assert(disconnects==1&&!bt_pair_prompt(prompt,sizeof prompt));assert(bt_devices_notice(prompt,sizeof prompt)&&strstr(prompt,"Couldn't connect"));
 // The Devices list's states: scanning, found order, and attempts that failed.
 assert(HOST.scanning&&!bt_devices_scanning());   // 40 s on: a scan whose end was never reported has stopped spinning
 n=bt_devices(rows,32);assert(n==1&&rows[0].failed&&rows[0].fail_stage==BT_FAIL_TIMEOUT&&!rows[0].fail_code&&rows[0].paired&&rows[0].found_order==1);
 uint8_t second[6]={9,9,9,9,9,9},third[6]={7,7,7,7,7,7};bt_manage_found(second,0x2508,"Pro Controller");bt_manage_found(third,0x2508,"");bt_manage_found(second,0x2508,"Pro Controller");
 n=bt_devices(rows,32);assert(n==3&&!rows[1].paired&&!rows[1].failed&&rows[1].found_order==2&&rows[2].found_order==3&&!strcmp(rows[1].name,"Pro Controller")&&!strcmp(rows[2].name,"Bluetooth device"));
 // the stack says why: page timeout while connecting
 assert(!bt_device_action(second,BT_DEVICE_CONNECT));bt_manage_tick();assert(connects==2);n=bt_devices(rows,32);assert(rows[1].state==BD_CONNECTING&&!rows[1].failed);
 memcpy(HOST.fail.addr,second,6);HOST.fail.code=0x04;HOST.fail.stage=BT_FAIL_CONNECT;HOST.fail_serial++;
 for(int i=0;i<BT_MAX_DEV;i++)if(!memcmp(HOST.dev[i].addr,second,6))HOST.dev[i].state=BD_FREE;
 bt_manage_tick();n=bt_devices(rows,32);assert(n==3&&rows[1].failed&&rows[1].fail_stage==BT_FAIL_CONNECT&&rows[1].fail_code==0x04&&!rows[1].state&&!rows[1].paired);
 // a failure the stack reported for someone else is not pinned on this device
 assert(!bt_device_action(third,BT_DEVICE_CONNECT));bt_manage_tick();for(int i=0;i<BT_MAX_DEV;i++)if(!memcmp(HOST.dev[i].addr,third,6))HOST.dev[i].state=BD_FREE;
 bt_manage_tick();n=bt_devices(rows,32);assert(rows[2].failed&&rows[2].fail_stage==BT_FAIL_CONNECT&&!rows[2].fail_code);
 // trying again clears it at once; a connection keeps it clear
 assert(!bt_device_action(second,BT_DEVICE_CONNECT));bt_manage_tick();n=bt_devices(rows,32);assert(!rows[1].failed&&rows[1].state==BD_CONNECTING);
 for(int i=0;i<BT_MAX_DEV;i++)if(!memcmp(HOST.dev[i].addr,second,6))HOST.dev[i].state=BD_UP;
 bt_manage_tick();n=bt_devices(rows,32);assert(!rows[1].failed&&rows[1].connected);
 for(int i=0;i<BT_MAX_DEV;i++)if(!memcmp(HOST.dev[i].addr,second,6))HOST.dev[i].state=BD_FREE;
 // a failed device survives a new scan (its name too), and Forget removes it although it was never paired
 assert(!bt_devices_scan());n=bt_devices(rows,32);assert(n==2&&rows[1].failed&&!rows[1].found_order&&!memcmp(rows[1].addr,third,6));
 assert(bt_devices_scanning());HOST.scanning=0;assert(!bt_devices_scanning());HOST.scanning=1;tm+=16000000;assert(!bt_devices_scanning());HOST.scanning=0;
 assert(!bt_device_action(third,BT_DEVICE_FORGET));bt_manage_tick();n=bt_devices(rows,32);assert(n==1&&rows[0].failed);
 // nine failures: the table holds eight, the oldest goes, nothing overflows
 for(int i=0;i<9;i++){uint8_t a[6]={50,(uint8_t)i,0,0,0,1};fail_set(a,BT_FAIL_AUTH,5);}
 n=bt_devices(rows,32);assert(n==9);for(int i=0;i<9;i++){uint8_t a[6]={50,(uint8_t)i,0,0,0,1};fail_clear(a);}
 memcpy(address,saved,6);assert(!bt_device_action(address,BT_DEVICE_FORGET));bt_manage_tick();assert(STORE.n==0&&saves==1&&last_op==0x0c12);
 for(int i=0;i<8;i++)assert(!bt_device_action(address,BT_DEVICE_DISCONNECT));
 assert(bt_device_action(address,BT_DEVICE_DISCONNECT)<0);for(int i=0;i<8;i++)bt_manage_tick();
 // Production DS4 report packet follows assigned player, including retries.
 inputdev_pad_bind(0,"bt:pad",IDEV_BT,0x54c,0x9cc,"DS4");hp[0].slot=0;hp[0].kind=BTPAD_DS4;HOST.dev[0].state=BD_UP;bt_manage_pad_attached(0);
 for(int player=1;player<=8;player++){assert(!inputdev_assign(inputdev_pad_id(0),player));uint8_t rgb[3];inputdev_player_colour(player,rgb);int before=sends;bt_manage_tick();assert(sends==before+1&&sent[0]==0xa2&&sent[1]==0x11&&!memcmp(sent+9,rgb,3));}
 bt_manage_pad_attached(0);send_fail=1;bt_manage_tick();int before=sends;send_fail=0;bt_manage_tick();assert(sends==before+1);
 puts("production BT management: secret-free metadata, targeted scan/pair, queued ownership, timeout/PIN expiry, scan state, found order, failure reasons and their clearing, forget, queue bound and8-player DS4 packet/retry passed");
}
'''
with tempfile.TemporaryDirectory(prefix='bt-manage-') as temp:
    c=Path(temp)/'manage.c';exe=Path(temp)/'manage';c.write_text(preamble+code+tests)
    subprocess.run([os.environ.get('CC','gcc'),'-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(c),str(root/'src/kernel/inputdev.c'),str(root/'src/kernel/bt/bt_store.c'),str(root/'src/kernel/bt/bt_pads.c'),str(root/'src/lib/json.c'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
