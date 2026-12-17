// Native SDK subset for embedded and card-loaded games.
#include <pinstant/pin.h>
#include <pinstant/pin_shell.h>
#include "snd.h"
#include "pocket.h"
#include "snake_media.h"
void input_reset(void);
static unsigned prev,frame;
static int poll(struct pin_event *out,uint32_t max){
    static const unsigned key[]={KEY_A,KEY_B,START,UP,DOWN,LEFT,RIGHT};
    static const unsigned code[]={PIN_PAD_A,PIN_PAD_B,PIN_PAD_START,PIN_PAD_UP,PIN_PAD_DOWN,PIN_PAD_LEFT,PIN_PAD_RIGHT};
    unsigned k=buttons(),n=0;frame++;
#ifdef BENCH
    k=frame==4?KEY_A:frame==8?UP:frame>=14?FN:0;
#endif
    if(!max)return 0;
    if(k&FN||(k&(L1|R1))==(L1|R1)){
        *out=(struct pin_event){.type=PIN_EV_QUIT_REQUEST};
        return 1;
    }
    for(unsigned i=0;i<sizeof key/sizeof key[0]&&n<max;i++)if((k^prev)&key[i]){
        out[n++]=(struct pin_event){.type=PIN_EV_PAD_BUTTON,.device=1,.code=code[i],.value=!!(k&key[i]),.time_us=pin_time_us()};
        prev^=key[i];
    }
    REPORT[85]+=n;
    return n;
}
static const struct pin_abi api={.size=offsetof(struct pin_abi,event_poll)+sizeof api.event_poll,.event_poll=poll};
const struct pin_abi *__pin_abi=&api;
void pin_yield(void){}
void pin_log(const char *s,...){}
void snd_init(void){}
void snd_shutdown(void){}
void snd_play(int id){}
void snd_event(const struct pin_event *e){}
void snd_update(void){}
static unsigned char save[512];
static size_t size;
static int snake_save;
int pin_save_write(const char *name,const void *data,size_t n){
    if(!snake_save||n>sizeof save||strcmp(name,"snake.sav"))return -1;
    memcpy(save,data,n);size=n;REPORT[86]=n;return 0;
}
int64_t pin_save_read(const char *name,void *data,size_t n){
    if(!snake_save||!size||size>n||strcmp(name,"snake.sav"))return -1;
    memcpy(data,save,size);return size;
}
int game_run(int (*entry)(int,char**),int sdk_snake){
    snake_save=sdk_snake;
    release(KEY_A|START);
    prev=frame=0;input_reset();
    const struct pin_abi *caller=__pin_abi;
    __pin_abi=&api;
    unsigned t=ticks();int rc=entry(0,NULL);
    __pin_abi=caller;
    pin_input_event_hook=NULL;
    REPORT[83]=frame;REPORT[84]=ticks()-t;
    release(FN|L1|R1);return rc;
}
extern unsigned char *stbi_load_from_memory(const unsigned char*,int,int*,int*,int*,int);
struct pin_image snake_art(int k){
    static const unsigned char *png[]={png0,png1,png2,png3,png4};
    static const int bytes[]={sizeof png0,sizeof png1,sizeof png2,sizeof png3,sizeof png4};
    static struct pin_image cache[5];
    if((unsigned)k>=5)return (struct pin_image){0};
    if(!cache[k].pixels){
        int w,h,n;
        unsigned *p=(unsigned*)stbi_load_from_memory(png[k],bytes[k],&w,&h,&n,4);
        if(p){
            for(int i=0;i<w*h;i++)p[i]=(p[i]&0xff00ff00)|((p[i]&255)<<16)|((p[i]>>16)&255);
            cache[k]=(struct pin_image){p,w,h};
        }
    }
    return cache[k];
}

int snake(void){
    int i=module_find("snake");
    if(i>=0){
        int rc=module_launch(i);
        if(rc!=-4)return rc;
    }
    return game_run(pin_main,1);
}
