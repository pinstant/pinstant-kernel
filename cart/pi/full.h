/* SPDX-License-Identifier: GPL-2.0-or-later
 * PCT3: signed, full SDK static PIE. This is trusted native code, not a sandbox.
 * The kernel already mounts game and save roots for the launched title. */
#include "verify.h"
static struct pin_boot game_boot;
static struct pin_abi game_api;
static struct pin_mem_region game_heap;
static char *game_args[2];

static int game_region(uint32_t which,struct pin_mem_region *out){
    if(which!=PIN_MEM_HEAP)return pin_abi()->mem_region(which,out);
    if(!out)return -1;
    *out=game_heap;
    return 0;
}
static const struct pin_abi *game_get(uint32_t major,uint32_t size){
    return major==PIN_ABI_MAJOR && size<=game_api.size ? &game_api : NULL;
}
static uint32_t word(const uint8_t *p){
    uint32_t v;
    memcpy(&v,p,sizeof v);
    return v;
}
static int full_run(const uint8_t *p,size_t n,const struct pin_engine_launch *l){
    if(n<896 || !trusted(p,n) || word(p+4)!=n || word(p+8)!=l->game_version ||
       word(p+12)!=2 || !l->game_id || p[95] || strcmp((const char *)p+32,l->game_id))return 5;
    unsigned entry=word(p+16),file=word(p+20),mem=word(p+24),count=word(p+28);
    if(file>mem || mem>(96u<<20) || file<4 || entry%4 || entry>file-4 ||
       96ull+8ull*count+file+256!=n)return 5;
    const uint8_t *rel=p+96;
    for(unsigned i=0;i<count;i++){
        if(mem<8 || word(rel+i*8)>mem-8 || word(rel+i*8+4)>mem)return 5;
    }
    // Reserve disjoint image and heap blocks until sys_exit reclaims the slot.
    // SDK startup initializes its own allocator, so it must never see ours.
    if(pin_abi()->mem_region(PIN_MEM_HEAP,&game_heap)<0)return 6;
    void *raw=malloc(mem+4095);
    if(!raw)return 6;
    uint8_t *base=(uint8_t *)(((uintptr_t)raw+4095)&~(uintptr_t)4095);
    memcpy(base,rel+8*count,file);
    memset(base+file,0,mem-file);
    for(unsigned i=0;i<count;i++){
        uintptr_t value=(uintptr_t)base+word(rel+8*i+4);
        memcpy(base+word(rel+8*i),&value,sizeof value);
    }
    size_t bytes=game_heap.size & ~(size_t)4095;
    void *heap=NULL;
    while(bytes>=(8u<<20) && !(heap=malloc(bytes)))bytes=(bytes*7/8)&~(size_t)4095;
    if(!heap){free(raw);return 6;}
    game_heap.base=(uintptr_t)heap;
    game_heap.size=bytes;
    size_t size=pin_abi()->size;
    if(size>sizeof game_api)size=sizeof game_api;
    memcpy(&game_api,pin_abi(),size);
    game_api.size=size;
    game_api.mem_region=game_region;
    game_boot=*pin_boot_info();
    game_boot.size=sizeof game_boot;
    game_boot.get_abi=game_get;
    game_boot.app_type=PIN_APP_GAME;
    game_boot.game_id=l->game_id;
    game_boot.game_version=l->game_version;
    game_args[0]=(char *)l->game_id;
    game_boot.argv=game_args;
    game_boot.argc=1;
    game_boot.engine=NULL;
    pin_abi()->mem_icache_sync(base,mem);
    ((void (*)(const struct pin_boot *))(base+entry))(&game_boot);
    return 7; // SDK entry must terminate via sys_exit.
}
