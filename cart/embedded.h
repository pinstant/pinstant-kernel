/* SPDX-License-Identifier: GPL-2.0-or-later
 * PCE1 companion to a full SDK game. Checked at discovery and again on play.
 * Shared FAT data is addressed by digest, never by a package-supplied path. */
#include "full.h"
#undef SAVE_CAP
#undef SAVE_PREFIX
#define SAVE_CAP 262144
#define SAVE_PREFIX "L"
#define save_record full_record
#define saves full_saves
#define save_valid full_save_valid
#define save_io full_save_io
#define save_read full_read
#define save_write full_write
#include "saves.h"
#undef save_record
#undef saves
#undef save_valid
#undef save_io
#undef save_read
#undef save_write

struct embedded {
    struct cart_meta meta;
    uint32_t size,count,arm,pc;
    uint8_t hash[32];
    struct full_file files[];
};
_Static_assert(sizeof(struct embedded)==464 && sizeof(struct full_file)==96,"embedded directory");
struct program { uint32_t target,entry,file,memory,count; };
static unsigned number(const uint8_t *p){
    uint32_t n;
    memcpy(&n,p,4);
    return n;
}
static int program_valid(const uint8_t *p,unsigned bytes,unsigned target){
    struct program s;
    if(bytes<sizeof s)return 0;
    memcpy(&s,p,sizeof s);
    unsigned width=target==1?4:8;
    if(s.target!=target||s.memory>(64u<<20)||s.file>s.memory||s.file<8||
       s.entry>=s.file||(target==1&&(s.entry&3))||
       sizeof s+8ull*s.count+s.file!=bytes)return 0;
    p+=sizeof s;
    for(unsigned i=0;i<s.count;i++,p+=8)
        if(number(p)>s.memory-width||number(p+4)>s.memory)return 0;
    return 1;
}
static int full_valid(const uint8_t *p,unsigned n){
    if(n<sizeof(struct embedded)+256||n>PCART_MAX||!trusted(p,n))return 0;
    const struct embedded *e=(const void *)p;
    const struct cart_meta *m=&e->meta;
    if(memcmp(m->magic,"PCE1",4)||m->size!=n||m->engine!=4||!m->version||
       m->version>0x7fffffff||!field(m->id,64)||strlen(m->id)>32||!strcmp(m->id,"com.idsoftware.quake")||
       !strncmp(m->id,"pocket.",7)||!m->title[0]||m->title[63]||m->creator[47]||
       m->release[23]||m->category[23]||m->description[175])return 0;
    for(const char *s=m->id;*s;s++)
        if(!(*s>='a'&&*s<='z')&&!(*s>='0'&&*s<='9')&&*s!='.'&&*s!='-')return 0;
    if(!e->size||e->size>(64u<<20)||!e->count||e->count>32||
       sizeof *e+96ull*e->count+e->arm+e->pc+256!=n)return 0;
    unsigned pos=0;
    for(unsigned i=0;i<e->count;i++){
        const struct full_file *f=e->files+i;
        if(!field(f->name,88)||f->pos!=pos||f->size>e->size-pos)return 0;
        pos+=f->size;
    }
    p=(const uint8_t *)(e->files+e->count);
    return pos==e->size&&program_valid(p,e->arm,1)&&program_valid(p+e->arm,e->pc,3);
}
extern unsigned full_keys(void);
extern void full_display(const unsigned *,unsigned,unsigned,unsigned);
extern void *full_alloc(unsigned);
extern void full_free(void *,unsigned);
extern int full_assets(const char *,void *,unsigned);
static unsigned full_input(void){return stop?0x300:full_keys();}
static void full_show(const unsigned *p,unsigned w,unsigned h,unsigned stride){
    if(w&&h&&w<=4096&&h<=4096&&stride>=w)full_display(p,w,h,stride);
    frames++;
}
static int full_play(const void *data){
    const struct embedded *e=data;
    const uint8_t *p=(const uint8_t *)(e->files+e->count);
    if(CART_TARGET==3)p+=e->arm;
    struct program s;
    memcpy(&s,p,sizeof s);
    p+=sizeof s;
    unsigned image=(s.memory+4095)&~4095u,assets=(e->size+4095)&~4095u;
    unsigned heap=80u<<20,bytes=image+assets+heap;
    uint8_t *base=full_alloc(bytes);
    if(!base)return -1;
    int result=-1;
    char path[]="F0000000.DAT";
    for(unsigned i=0;i<7;i++)path[i+1]="0123456789ABCDEF"[(e->hash[i/2]>>(i%2?0:4))&15];
    if(!full_assets(path,base+image,e->size))goto done;
    uint8_t hash[32];
    sha256(base+image,e->size,hash);
    if(memcmp(hash,e->hash,32))goto done;
    memcpy(base,p+8*s.count,s.file);
    memset(base+s.file,0,s.memory-s.file);
    for(unsigned i=0;i<s.count;i++,p+=8){
        uintptr_t value=(uintptr_t)base+number(p+4);
        memcpy(base+number(p),&value,sizeof value);
    }
    cart_sync(base,s.memory);
    struct full_host host={e->files,base+image,e->count,base+image+assets,heap,
        cart_clock_us,full_input,full_show,full_read,full_write,
        engine.audio_open,engine.audio_write,engine.audio_close};
    result=((full_entry)(base+s.entry))(&host);
    if(engine.audio_close)engine.audio_close();
done:
    full_free(base,bytes);
    return result;
}
