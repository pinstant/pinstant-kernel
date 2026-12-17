/* Polling, single outstanding command over the internal BTIF.
 * STP mandatory framing for ROM, sequenced framing after negotiation. */
typedef unsigned char byte;
static unsigned full,seq,ack;
static byte reply[1024] __attribute__((aligned(4)));
static unsigned crc16(const byte *p,unsigned n){
    unsigned v=0;
    while(n--){
        v^=*p++;
        for(int i=0;i<8;i++)v=(v>>1)^(v&1?0xa001:0);
    }
    return v;
}
static int tx(const byte *p,unsigned n){
    while(n--){
        if(!wait_ack(BT(0x14),32,32))return 0;
        wr(BT(0),*p++);
    }
    return 1;
}
static int rx(byte *p,unsigned n){
    while(n--){
        unsigned k=0;
        while(!(LSR&1))if(++k==1500000)return 0;
        *p++=REG(BT(0));
    }
    return 1;
}
static int wmt(const byte *p,unsigned n,unsigned want){
    unsigned crc=full?crc16(p,n):0;
    byte h[4]={full?128+seq*8+ack:128,64+(n>>8),n,0},tail[2]={crc,crc>>8};
    if(full)h[3]=h[0]+h[1]+h[2];
    feed();
    if(!tx(h,4)||!tx(p,n)||!tx(tail,2))return 0;
    for(unsigned k=0;k<4;k++){
        if(!rx(h,4)){line(4,"RX TIMEOUT");return 0;}
        unsigned size=(h[1]&15)*256+h[2];
        if(full && ((h[0]+h[1]+h[2])&255)!=h[3]){value(4,"BAD HDR",h[0]);return 0;}
        if(!size)continue;
        if(size>sizeof reply||(h[1]&240)!=64||!(h[0]&128)){value(4,"STP HDR",h[1]*65536+size);return 0;}
        if(!rx(reply,size)||!rx(tail,2))return 0;
        if(full){
            unsigned s=(h[0]>>3)&7;
            if(crc16(reply,size)!=(unsigned)(tail[0]+256*tail[1])||
               s!=((ack+1)&7)||(h[0]&7)!=seq){value(4,"STP ERROR",h[0]);return 0;}
            ack=s;
            seq=(seq+1)&7;
            byte a[]={128+ack,0,0,128+ack};
            if(!tx(a,4))return 0;
        }
        if(size!=want||size<5||reply[0]!=2||reply[1]!=p[1]||
           reply[2]+256u*reply[3]!=size-4||reply[4]!=0){
            value(6,"WMT OP",reply[1]);value(7,"WMT STATUS",reply[4]);return 0;
        }
        return 1;
    }
    return 0;
}
#ifdef WMT_PATCH_TEST
/* Two known-good on-device files only. The low byte carries the count
 * and load order. The remaining bits are the MCU's aligned destination. */
static int load_patch(unsigned base,unsigned n,unsigned header){
    if(REG(base+24)!=header)return 0;
    byte set[]={1,8,16,0,1,1,0,1,0x3c,2,9,2,0,0,0,0,255,255,255,255};
    if(!wmt(set,sizeof set,8))return 0;
    set[8]=0xc4;set[9]=4;
    for(unsigned i=1;i<4;i++)set[12+i]=header>>(8*i);
    if(!wmt(set,sizeof set,8))return 0;
    byte data[1005];
    for(unsigned off=28;off<n;){
        unsigned len=n-off>1000?1000:n-off;
        data[0]=data[1]=1;data[2]=len+1;data[3]=(len+1)>>8;
        data[4]=off+len==n?3:off==28?1:2;
        memcpy(data+5,(const void*)(base+off),len);
        if(!wmt(data,len+5,5)){value(6,"PATCH ERR",off);return 0;}
        off+=len;
    }
    const byte reset[]={1,7,1,0,4};
    if(!wmt(reset,5,5))return 0;
    delay(4000000);
    value(5,"PATCH OK",header);
    return 1;
}
#endif
#ifdef WLAN_TEST
#include "wlan.h"
#endif
static void btif_id(void){
    const byte id[]={1,8,16,0,2,1,0,1,8,0,0,128,0,0,0,0,255,255,255,255};
    const byte get[]={1,4,1,0,4},set[]={1,4,5,0,3,223,14,104,1};
    full=seq=0;ack=7;
    if(!wmt(id,sizeof id,16)||memcmp(reply+8,id+8,4)||REG(reply+12)!=0x6592)return;
    value(3,"WMT ID",REG(reply+12));
    if(!wmt(get,sizeof get,10)||reply[6]!=17)return;
    if(!wmt(set,sizeof set,6))return;
    full=1;
    delay(4000000);
    if(!wmt(get,sizeof get,10)||memcmp(reply+6,set+5,4))return;
    line(4,"STP FULL OK");
#ifdef WMT_PATCH_TEST
    byte dlm[]={1,8,16,0,1,1,0,1,0x60,0,0x10,0x80,0,0,0,0,0,15,0,0};
    if(!wmt(dlm,sizeof dlm,8))return;
    dlm[16]=0xf0;dlm[17]=0;
    if(!wmt(dlm,sizeof dlm,8))return;
    dlm[16]=8;
    if(!wmt(dlm,sizeof dlm,8))return;
    if(!load_patch(0x82080000,0x6010,0xf00e0021)||
       !load_patch(0x82000000,0x13b88,0x00060022))return;
    if(!wmt(id,sizeof id,16)||REG(reply+12)!=0x6592){
        value(3,"MCU PC",REG(0x18070160));value(4,"PC",REG(0x18070160));return;
    }
    const byte osc[]={1,10,2,0,8,3};
#ifdef WLAN_TEST
    if(!calibrate()){line(4,"CAL FAILED");return;}
    line(4,"RF CAL OK");
#endif
    if(!wmt(osc,sizeof osc,5))return;
    line(4,"WMT READY");
#ifdef WLAN_TEST
    wlan_rom();
#endif
#endif
}
