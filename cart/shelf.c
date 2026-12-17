/* SPDX-License-Identifier: GPL-2.0-or-later
 * Local signed developer carts. Keep both banks, validate on read and launch.
 * Neither a network request nor a cart can supply a filesystem path. */
#include "shelf.h"
#include "verify.h"
#include "dual.h"
#include "graphics.h"
#include <stdio.h>
#include <stdlib.h>
#define SLOTS 8
struct bank {
    uint8_t hash[32];
    char magic[4];
    uint32_t seq,slot,len;
    uint8_t data[];
};
_Static_assert(sizeof(struct bank)==48,"bank layout");
#ifndef PIN_CART_PLAYER
static struct bank *staging;
static unsigned capacity;
#define scratch (*staging)
static void discard(void){
    free(staging);staging=NULL;capacity=0;
}
static int reserve(unsigned bytes){
    if(bytes<48||bytes>BANK_MAX)return 0;
    if(bytes<=capacity)return 1;
    discard();
    staging=malloc(bytes);
    if(!staging)return 0;
    capacity=bytes;
    return 1;
}
#endif
static struct item {
    unsigned seq,side;
    struct cart_meta meta;
} items[SLOTS];
static unsigned generation=1,frames,blocked;
static int playing=-1,pending=-1,stop;
static struct cart_slice selected;
static uint32_t canvas[240][320];
static uint32_t CART_CALL keys(void){
    unsigned k=cart_keys();
    blocked&=k;
    return stop?32:k&~blocked;
}
static void CART_CALL rect(float fx,float fy,float fw,float fh,uint32_t rgba){
    int x=fx,y=fy,r=x+(int)fw,b=y+(int)fh;
    if(x<0)x=0;
    if(y<0)y=0;
    if(r>320)r=320;
    if(b>240)b=240;
    for(int j=y;j<b;j++)for(int i=x;i<r;i++)canvas[j][i]=rgba>>8;
}
static void CART_CALL present(void);
static void *blocks[64];
static void *CART_CALL allocate(uint32_t n){
    if(!n || n>8u*1024*1024)return NULL;
    for(unsigned i=0;i<64;i++)if(!blocks[i])return blocks[i]=malloc(n);
    return NULL;
}
static void CART_CALL release_block(void *p){
    if(p)for(unsigned i=0;i<64;i++)if(blocks[i]==p){free(p);blocks[i]=NULL;return;}
}
static uint32_t CART_CALL clock_service(void){return cart_clock_us();}
#ifndef PIN_CART_PLAYER
#include "saves.h"
#define PLAYER_FEATURES (CART_CORE2|CART_SAVE)
#else
#define PLAYER_FEATURES CART_CORE2
#endif
static struct cart_engine2 engine={
#ifndef PIN_CART_PLAYER
    .save_read=save_read,.save_write=save_write,
#endif
    .pgl={{{{sizeof(struct cart_engine2),1,5,PLAYER_FEATURES,keys,rect,present},0,0},
    canvas[0],320,240,320},
    graphics_begin,graphics_texture,graphics_draw,graphics_finish},
    .clock_us=clock_service,.alloc=allocate,.release=release_block
};
#define api (engine.pgl.surface)
static unsigned last_us;
static void CART_CALL present(void){
    graphics_finish();
    cart_display(canvas[0]);frames++;
    unsigned now=cart_clock_us(),held=keys();
    api.delta_us=now-last_us;last_us=now;
    api.pressed=held&~api.held;api.released=api.held&~held;api.held=held;
}
static int field(const char *s,unsigned n){
    if(!*s||s[n-1])return 0;
    for(;*s;s++)if(*s<32||*s>126)return 0;
    return 1;
}
static cart_entry validate(uint8_t *data,unsigned n){
    const struct cart_wire *m=(const void*)data;
    if(n<672||n>PCART_MAX||(n>32768&&m->engine!=0x20000)||memcmp(m->magic,"PCT2",4)||m->size!=n||
       ((m->engine<0x10002||m->engine>0x10004)&&m->engine!=0x20000)||!m->version||m->version>0x7fffffff)return 0;
#define VALID(f) field(m->f,sizeof m->f)
    if(!VALID(id)||!VALID(title)||!VALID(creator)||!VALID(category)||
       !VALID(release)||!VALID(description))return 0;
#undef VALID
    for(const char *p=m->id;*p;p++)
        if(!(*p>='a'&&*p<='z')&&!(*p>='0'&&*p<='9')&&*p!='-'&&*p!='.')return 0;
    if(!strcmp(m->id,"com.idsoftware.quake")||
       !strncmp(m->id,"pocket.",7)||!trusted(data,n))return 0;
    uint8_t *raw=data+sizeof *m;
    cart_entry entry=cart_parse(raw,n-sizeof *m-256,&api.base,&selected);
    if(!entry)return 0;
    const struct cart_header *h=(const void*)(raw+32+api.base.bytes);
    return m->engine==(h->level==5?0x20000:0x10000+h->level)?entry:0;
}
#ifndef PIN_CART_PLAYER
static void filename(char *out,int i,int side){
    strcpy(out,"PCT00A.DAT");out[4]+=(char)i;out[5]+=(char)side;
}
#ifdef PIN_DASH_CARTS
#include "embedded.h"
#endif
static int valid_bank(void){
    if(!scratch.len)return 1;
#ifdef PIN_DASH_CARTS
    if(scratch.len>=4&&!memcmp(scratch.data,"PCE1",4))return full_valid(scratch.data,scratch.len);
#endif
    return validate(scratch.data,scratch.len)!=NULL;
}
static int read_bank(int i,int side){
    char path[12];filename(path,i,side);
    int bytes=cart_bank_size(path);
    if(bytes<48||!reserve(bytes))return 0;
    int n=bank_read(path,staging,bytes);
    if(n!=bytes)return 0;
    if(n<48||n>BANK_MAX||memcmp(scratch.magic,"PCB2",4)||!scratch.seq||
       scratch.slot!=(unsigned)i||scratch.len!=(unsigned)n-48)return 0;
    uint8_t digest[32];
    sha256(scratch.magic,n-32,digest);
    return !memcmp(digest,scratch.hash,32)&&valid_bank();
}
static void remember(int i,int side){
    struct item *it=items+i;
    it->seq=scratch.seq;it->side=side;
    memset(&it->meta,0,sizeof it->meta);
    if(!scratch.len)return;
    const struct cart_wire *w=(const void *)scratch.data;
    if(!memcmp(w->magic,"PCE1",4))memcpy(&it->meta,w,sizeof it->meta);
    else {
        memcpy(&it->meta,w,48);
        memcpy(it->meta.title,w->title,sizeof *w-48);
    }
}
void shelf_init(void){
#ifdef PIN_PROFILE_UEFI
    extern void pc_cart_audio(struct cart_engine2 *);
    pc_cart_audio(&engine);
#elif defined(PIN_PS101_AUDIO)
    extern void ps101_cart_audio(struct cart_engine2 *);
    ps101_cart_audio(&engine);
#endif
    if(!bank_open(0))return;
    memset(items,0,sizeof items);
    for(int i=0;i<SLOTS;i++)for(int side=0;side<2;side++)
        if(read_bank(i,side)&&scratch.seq>items[i].seq)remember(i,side);
    bank_close();discard();generation++;
}
unsigned shelf_generation(void){return generation;}
static int slot_at(int index){
    for(int i=0;i<SLOTS;i++)if(items[i].meta.size&&index--==0)return i;
    return -1;
}
int shelf_count(void){
    int n=0;
    for(int i=0;i<SLOTS;i++)if(items[i].meta.size)n++;
    return n;
}
const struct cart_meta *shelf_get(int index){
    int i=slot_at(index);
    return i<0?NULL:&items[i].meta;
}
int shelf_find(const char *id){
    for(int j=0;j<shelf_count();j++)if(!strcmp(id,shelf_get(j)->id))return j;
    return -1;
}
static const char *commit(int i,unsigned len){
    if(!reserve(len+48))return "NO_MEMORY";
    struct item *it=items+i;
    unsigned side=it->side^1,seq=it->seq+1;
    if(!seq||!bank_open(1))return "NO_STORAGE";
    char path[12];filename(path,i,side);
    memcpy(scratch.magic,"PCB2",4);
    scratch.slot=i;scratch.len=len;scratch.seq=seq;
    sha256(scratch.magic,len+16,scratch.hash);
    uint8_t expected[32];memcpy(expected,scratch.hash,32);
    int ok=bank_write(path,&scratch,len+48);
    bank_close();
    if(!ok||!bank_open(0))return "WRITE_FAILED";
    ok=read_bank(i,side)&&!memcmp(expected,scratch.hash,32);
    bank_close();
    if(!ok)return "READBACK_FAILED";
    remember(i,side);generation++;
    return len?"INSTALLED":"REMOVED";
}
const char *shelf_active(void){return playing<0?NULL:items[playing].meta.id;}
unsigned shelf_frames(void){return frames;}
static const char *command_inner(const void *data,unsigned len){
    static char info[32];
    if(len==5&&!memcmp(data,"limit",5)){snprintf(info,sizeof info,"%u",(unsigned)PCART_MAX);return info;}
#ifdef PIN_PROFILE_UEFI
    extern const char *pc_audio_info(unsigned);
    if(len==4&&!memcmp(data,"aud",3)&&((const char*)data)[3]>='0'&&((const char*)data)[3]<='9')
        return pc_audio_info(((const char*)data)[3]-'0');
    extern const char *pc_display_info(unsigned);
    if(len==4&&!memcmp(data,"gpu",3)&&((const char*)data)[3]>='0'&&((const char*)data)[3]<='9')
        return pc_display_info(((const char*)data)[3]-'0');
#endif
    if(len==4&&!memcmp(data,"home",4)){pending=-1;stop=1;return "HOME";}
    if(len==6&&!memcmp(data,"active",6))return shelf_active()?shelf_active():"-";
    if(len==3&&!memcmp(data,"pgl",3))return graphics_status();
    if(len==6&&!memcmp(data,"frames",6)){snprintf(info,sizeof info,"%u",frames);return info;}
    if(len==5&&!memcmp(data,"list",4)){
        const struct cart_meta *m=shelf_get(((const char*)data)[4]-'0');
        return m?m->id:"-";
    }
    if(playing>=0||pending>=0)return "BUSY";
    if(len==6&&!memcmp(data,"reload",6)){shelf_init();return "RELOADED";}
    if(len>=672&&len<=PCART_MAX){
        if(!reserve(len+48))return "NO_MEMORY";
        memcpy(scratch.data,data,len);
        if(!validate(scratch.data,len))return "BAD_CART";
        struct cart_wire *m=(void*)scratch.data;
        int i=slot_at(shelf_find(m->id));
        if(i<0)for(int j=0;j<SLOTS;j++)if(!items[j].meta.size){i=j;break;}
        if(i<0)return "FULL";
        if(items[i].meta.version>m->version)return "OLDER_VERSION";
        return commit(i,len);
    }
    if(len>1&&len<=64){
        const char *s=data;
        char id[64];memcpy(id,s+1,len-1);id[len-1]=0;
        int j=shelf_find(id);
        if(j<0)return "NOT_FOUND";
        if(*s=='+'){pending=j;return "STARTING";}
        if(*s=='-')return commit(slot_at(j),0);
    }
    return "BAD_REQUEST";
}
const char *shelf_command(const void *data,unsigned len){
    const char *result=command_inner(data,len);
    discard();
    return result;
}
int shelf_play(int index){
    int i=slot_at(index);
    if(i<0||playing>=0||!bank_open(0))return -1;
    int full=!memcmp(items[i].meta.magic,"PCE1",4);
    int ok=read_bank(i,items[i].side)&&scratch.seq==items[i].seq&&
        scratch.len==items[i].meta.size&&scratch.len&&
        !memcmp(scratch.data,&items[i].meta,full?sizeof(struct cart_meta):48);
    if(ok&&!full)ok=!memcmp(scratch.data+48,items[i].meta.title,sizeof(struct cart_wire)-48);
    bank_close();
    if(!ok){discard();return -1;}
#ifdef PIN_DASH_CARTS
    if(full){
        playing=i;frames=stop=0;
        int result=full_play(scratch.data);
        playing=-1;discard();
        return result;
    }
#endif
#else
/* Takes ownership of the complete file returned by pin_game_load. */
int cart_run(uint8_t *data,unsigned size,const char *id,unsigned version){
    int i=0;
    extern void cart_services(struct cart_engine2 *);
    cart_services(&engine);
    const struct cart_wire *m=(const void*)data;
    if(!validate(data,size)||strcmp(m->id,id)||m->version!=version){free(data);return -1;}
#endif
    /* cart_parse has authenticated extents. The x64 span includes a nested
       AArch64 slice, so use the validated extent, never the image field. */
    unsigned bytes=selected.bytes;
#ifdef PIN_PROFILE_UEFI
    uint8_t *code=cart_code_alloc(bytes);
#else
    uint8_t *allocation=malloc(bytes+4095);
    uint8_t *code=allocation?(uint8_t*)(((uintptr_t)allocation+4095)&~(uintptr_t)4095):NULL;
#endif
    uint8_t *assets=code?malloc(api.base.bytes):NULL;
    if(assets){
        memcpy(assets,api.base.assets,api.base.bytes);
        memcpy(code,selected.image,bytes);
    }
    api.base.assets=assets;
#ifdef PIN_CART_PLAYER
    free(data);
#else
    discard();
#endif
    int rc=-1;
    if(!assets)goto cleanup;
    cart_entry entry=(cart_entry)(code+selected.entry);
    cart_sync(code,bytes);
    memset(canvas,0,sizeof canvas);
    playing=i;frames=0;stop=0;blocked=cart_keys();
    api.held=api.pressed=api.released=api.delta_us=0;
    last_us=cart_clock_us();
    graphics_open(canvas[0]);
    rc=entry(&api.base.v1);
#if defined(PIN_PROFILE_UEFI) || defined(PIN_PS101_AUDIO)
    if(engine.audio_close)engine.audio_close();
#endif
    graphics_close();
    for(unsigned j=0;j<64;j++)release_block(blocks[j]);
    playing=-1;
cleanup:
    free(assets);api.base.assets=NULL;
#ifdef PIN_PROFILE_UEFI
    if(code)cart_code_free(code,bytes);
#else
    free(allocation);
#endif
    return rc;
}
#ifndef PIN_CART_PLAYER
void shelf_poll(void){
    if(pending>=0){int j=pending;pending=-1;shelf_play(j);}
}
#endif
