/* ARM32 SDK bindings for the separate GLQuake provider. */
#include <pinstant/pin.h>
#include <pinstant/pin_engine.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "services.h"
extern int pin_main(int,char **);
extern void player_trace(void (*)(const char *));
extern void libc_heap_init(void*,unsigned long);
static struct ps101_services *host;
const struct mali_ops *mali;
const char *ps101_renderer(void){return mali?"PGL Mali-450":"PGL ARM32";}
#include <pinstant/pin_audio.h>
static int stream_live;
static int64_t stream_write(pin_voice_t v,const void *data,uint32_t bytes){
    if(!stream_live||v!=1||!data||(bytes&3))return PIN_E_INVAL;
    int n=host->stream_write(data,bytes/4);
    return n<0?PIN_E_NOSYS:4*n;
}
static int64_t stream_queued(pin_voice_t v){
    if(!stream_live||v!=1)return PIN_E_INVAL;
    int n=host->stream_queued();
    return n<0?PIN_E_NOSYS:4*n;
}
static int voice_ctl(pin_voice_t v,uint32_t op,int32_t value,uint32_t ramp){
    return PIN_E_NOSYS;
}
static const struct pin_abi stream_abi={
    .size=offsetof(struct pin_abi,audio_voice_ctl)+sizeof(stream_abi.audio_voice_ctl),
    .audio_stream_write=stream_write,.audio_stream_queued=stream_queued,.audio_voice_ctl=voice_ctl
};
const struct pin_abi *__pin_abi=&stream_abi;
pin_voice_t pin_stream_create(const struct pin_audio_fmt *fmt,uint32_t ms,uint32_t low,uint32_t flags){
    if(stream_live||!fmt||fmt->format!=PIN_AUDIO_S16||fmt->channels!=2||
       host->version<3||!host->stream_open||!host->stream_write||!host->stream_queued||
       !host->stream_close||host->stream_open(fmt->rate)<0)return PIN_E_NOSYS;
    return stream_live=1;
}
int pin_voice_destroy(pin_voice_t v){
    if(v!=1||!stream_live)return PIN_E_INVAL;
    host->stream_close();stream_live=0;return 0;
}
static const char *const content[]={"id1/pak0.pak"};
static const struct pin_engine_launch cart={
    .size=sizeof cart,.format_api=1,.format="quake-pak",.game_id="com.idsoftware.quake",
    .game_version=8,.content_count=1,.content=content
};
const struct pin_engine_launch *pin_engine_launch(void){return &cart;}
const struct pin_boot *pin_boot_info(void){return NULL;}
const char *pin_game_id(void){return cart.game_id;}
uint64_t pin_time_us(void){return (uint64_t)(host->time()*1000000);}
void pin_yield(void){host->yield();}
void pin_log_str(int level,const char *s){
    host->log(s);
    if(host->emu)host->log("\n");
}
void pin_log(const char *fmt,...){
    char buf[120];va_list a;va_start(a,fmt);vsnprintf(buf,sizeof buf,fmt,a);va_end(a);pin_log_str(0,buf);
}
void pin_logl(int level,const char *fmt,...){
    char buf[120];va_list a;va_start(a,fmt);vsnprintf(buf,sizeof buf,fmt,a);va_end(a);pin_log_str(level,buf);
}
void pin_exit(int code){host->error(code?"ERROR ENGINE":"QUIT");for(;;){}}
void pin_panic(const char *fmt,...){host->error(fmt);for(;;){}}
int pin_input_poll(struct pin_event *e){
    static const unsigned char hid[]={82,81,80,79,224,44,40,41,4,7,56,30,31,32,33,34,35,36,37,225,43,28,17};
    static unsigned sent;
    unsigned changes=(host->input()^sent)&((1u<<sizeof hid)-1);
    if(!changes)return 0;
    unsigned i=__builtin_ctz(changes);
    sent^=1u<<i;
    memset(e,0,sizeof *e);
    e->type=sent&(1u<<i)?PIN_EV_KEY_DOWN:PIN_EV_KEY_UP;
    e->code=hid[i];
    if(host->emu)host->log(sent&(1u<<i)?"INPUT DOWN\n":"INPUT UP\n");
    return 1;
}
void pgl_soft_present(const uint32_t *p,int w,int h){host->present(p,w,h);}
int pgl_render_size(int w,int h){return -1;}
__attribute__((section(".entry"))) void engine_start(struct ps101_services *api){
    extern unsigned char bss_start[],bss_end[];
    memset(bss_start,0,bss_end-bss_start);
    host=api;
    mali=host->version>=2?host->gpu:0;
    host->player=player_trace;
    libc_heap_init((void*)0x94000000,0x0a000000);
    ramfs_add(content[0],host->pak,host->pak_size);
    char *argv[]={"glquake",NULL};
    pin_main(1,argv);
    pin_exit(0);
}

int mkdir(const char *path,int mode){return -1;}
