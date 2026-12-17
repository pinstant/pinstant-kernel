#include "profile.h"
#include "board.h"
#include "services.h"
#include "provider.h"
#include <setjmp.h>
static jmp_buf back;
static int game_up;
static unsigned dash_frames,dash_tick,dash_fps;
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
void libc_heap_init(void *,unsigned long);
void quake_main(void);
static int emu;
static unsigned frames;
static double seconds;
static unsigned prev;
static int live;
static int in_dash;
static unsigned frame_tick,fps10;
unsigned remote_fps10(void){return in_dash?dash_fps:fps10;}
unsigned remote_frames(void){return in_dash?dash_frames:frames;}
int remote_in_dash(void){return in_dash;}
static struct ps101_services api;
extern const struct mali_ops *mali_start(void);
extern void mali_report(void),mali_stop(void),return_u01(void);
static int force_cpu;
extern int ps101_survey;
extern unsigned held_buttons(void);
void cpu_init(void);
int load_pak(void);
void input_init(int emu,int attached);
void input_frame(unsigned frame);
void debug_line(const char *);
void debug_control(unsigned cmd){
    if(!live)return;
    if(cmd=='U'&&in_dash){mali_stop();return_u01();}
    if(cmd<=1&&in_dash)force_cpu=!cmd;
    if(cmd=='P'&&!ps101_survey){
        static const char digits[]="0123456789abcdef";
        const unsigned short *fb=(const unsigned short *)PS101_FB;
        for(unsigned y=0;y<480;y+=4){
            for(unsigned x=0;x<640;x+=40){
                char buf[42];buf[0]='@';
                for(int i=0;i<10;i++){
                    unsigned pixel=fb[y*640+x+i*4];
                    for(int k=0;k<4;k++)buf[1+4*i+k]=digits[(pixel>>(12-4*k))&15];
                }
                buf[41]=0;debug_line(buf);
            }
            feed();
        }
        debug_line("END PIXELS");
    }
}
static void trace(const char *s) {
    if(emu) while(*s) REG(0x09000000)=*s++;
    else if(live && !frames) debug_line(s);
    feed();
}
void plat_print(const char *s){trace(s);}
void plat_error(const char *s){
    if(emu){trace("ERROR ");trace(s);}
    else {line(1,"ERROR");line(2,s);if(live)debug_line(s);}
    heartbeat();
}
void plat_quit(void){plat_error("QUIT");}
int plat_render_size(int *w,int *h){*w=PS101_WIDTH;*h=PS101_HEIGHT;return 0;}
const char *plat_cmdline(void){return "-nosound +map e1m1";}
int plat_mouse(int *x,int *y){*x=*y=0;return 0;}
double plat_time(void){
    if(!emu){
        unsigned now=REG(0x10008028);
        seconds+=(double)(now-prev)/PS101_TICKS;
        prev=now;
    }
    return seconds;
}
void plat_frame(void){
    feed();
    if(emu) seconds+=1.0/30;
    input_frame(frames);
    if(game_up && (held_buttons()&0x300)==0x300)longjmp(back,1);
}
void report_game(void){
    char buf[60];
    if(in_dash){
        snprintf(buf,sizeof buf,"DASH %u FPS %u.%u",dash_frames,dash_fps/10,dash_fps%10);
        debug_line(buf);
        return;
    }
    snprintf(buf,sizeof buf,"FRAME %u FPS %u.%u",frames,fps10/10,fps10%10);
    debug_line(buf);
    if(!emu)mali_report();
    if(api.player)api.player(debug_line);
}
void pgl_soft_present(const uint32_t *p,int w,int h){
    if(in_dash){
#ifdef PIN_DASH_CARTS
        extern int cart_fullscreen;
        if(cart_fullscreen){
            memset((void*)PS101_FB,0,60*PS101_PITCH);
            memset((void*)(PS101_FB+420*PS101_PITCH),0,60*PS101_PITCH);
            cart_fullscreen=0;
        }
#endif
        if(!emu && !(++dash_frames%10)){
            unsigned now=REG(0x10008028),diff=now-dash_tick;
            if(diff)dash_fps=100u*PS101_TICKS/diff;
            dash_tick=now;
        }
        if(w!=640||h!=360)plat_error("ERROR DASH SIZE");
        unsigned short *dst=(unsigned short *)(PS101_FB+60*PS101_PITCH);
        for(int i=0;i<w*h;i++){
            unsigned c=p[i];
            dst[i]=((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
        }
        __asm__ volatile("dsb sy":::"memory");
        return;
    }
    ++frames;
    if(emu && frames%10==0) {
        trace("FRAME\n");
        if(api.player)api.player(trace);
    }
    if(!emu && !(frames%10)) {
        unsigned now=REG(0x10008028),elapsed=now-frame_tick;
        if(elapsed)fps10=100u*PS101_TICKS/elapsed;
        frame_tick=now;
        if(frames==40){report_game();debug_line("PLAYING");}
    }
    for(int y=0;y<h;y++) {
        unsigned *dst=(unsigned *)(PS101_FB+2*y*PS101_PITCH);
        for(int x=0;x<w;x++) {
            unsigned c=*p++;
            unsigned rgb=((c&248)<<8)|((c>>5)&0x7e0)|((c>>19)&31);
            dst[x]=dst[x+PS101_PITCH/4]=rgb|(rgb<<16);
        }
    }
    __asm__ volatile("dsb sy":::"memory");
}
static int assets_ready;
static int prepare_assets(void){
    if(assets_ready)return 1;
    if(!emu&&!live&&!load_pak())return 0;
    line(1,"CHECKING PAK");
    unsigned sum=~0u;
    for(unsigned i=0;i<PS101_PAK_BYTES;i++){
        if(!(i&65535))feed();
        sum^=((unsigned char *)PS101_PAK)[i];
        for(int j=0;j<8;j++) sum=(sum>>1)^((0u-(sum&1))&0xedb88320u);
    }
    if(~sum!=0x74e3b084u){line(2,"ERROR PAK CRC");return 0;}
    sum=~0u;
    for(unsigned i=0;i<ENGINE_SIZE;i++){
        if(!(i&65535))feed();
        sum^=((unsigned char *)ENGINE_BASE)[i];
        for(int j=0;j<8;j++) sum=(sum>>1)^((0u-(sum&1))&0xedb88320u);
    }
    if(~sum!=ENGINE_CRC){line(2,"ERROR PROVIDER CRC");return 0;}
    memcpy((void*)0x8b000000,(void*)ENGINE_BASE,ENGINE_SIZE);
    assets_ready=1;
    return 1;
}
void run(unsigned platform,unsigned crc,unsigned bytes,void (*log)(const char *)){
    emu=platform==QEMU_ID || !bytes;
    if(!emu && REG(PS101_PAK-4)==0x50414b31 && (unsigned)log==0x800091a4)log("PS101 ENTRY");
    cpu_init();
    display(emu,"PINSTANT / PS101");
    memset((void*)PS101_MENU_FB,0,PS101_PITCH*480);
    if(!emu){
        REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
        live=REG(PS101_PAK-4)==0x50414b31 && (unsigned)log>=0x80008000 && (unsigned)log<0x80010000;
        REG(PS101_PAK-4)=0;
    }
    if(emu||live)input_init(emu,live);
    if(live)debug_line("CPU READY");
    if((emu||live)&&!prepare_assets())plat_error("ERROR ASSET CRC");
    if(!emu&&!live)input_init(emu,live);
    line(1,"DASHBOARD");
    trace("PINSTANT PS101\n");
    libc_console_hook=trace;
    libc_heap_init((void*)PS101_HEAP,PS101_HEAP_SIZE);

    extern void dashboard(int,int);
    memset((void*)PS101_FB,0,PS101_PITCH*480);
    in_dash=1;
    dashboard(emu,live||emu);
}
static void game_exit(const char *s){
    trace(s);
    longjmp(back,1);
}
/* Virtual board consumes PCM without touching the physical codec. */
static int emu_open(unsigned rate){return rate==22050?0:-1;}
static int emu_pcm(const int16_t *p,unsigned count){
    static int reported,started;
    if(!started){trace("EMU PCM START\n");started=1;}
    if(!reported)for(unsigned i=0;i<count*2;i++)if(p[i]){
        trace("EMU PCM NONZERO\n");reported=1;break;
    }
    return count;
}
static int emu_queued(void){return 0;}
static void emu_close(void){}
void start_quake(void){
    if(!prepare_assets()){
        debug_line("SD LOAD STOPPED");
        unsigned start=REG(0x10008028);
        while(REG(0x10008028)-start<2*PS101_TICKS){feed();input_frame(0);}
        memset((void*)PS101_FB,0,PS101_PITCH*480);
        return;
    }
    if(!emu)plat_time();
    if(setjmp(back)){
        if(api.stream_close)api.stream_close();
        if(!emu)mali_stop();
        game_up=0;in_dash=1;frames=0;api.player=0;
        memset((void*)PS101_FB,0,PS101_PITCH*480);
        trace("RETURN DASH\n");
        return;
    }
    memcpy((void*)ENGINE_BASE,(void*)0x8b000000,ENGINE_SIZE);
    for(unsigned addr=ENGINE_BASE;addr<ENGINE_BASE+ENGINE_SIZE;addr+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c11,1"::"r"(addr):"memory");
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
    game_up=1;
    in_dash=0;
    trace("LAUNCH QUAKE\n");
    api=(struct ps101_services){3,plat_time,plat_frame,held_buttons,pgl_soft_present,trace,game_exit,0,(void*)PS101_PAK,PS101_PAK_BYTES,emu};
#ifdef PIN_PS101_AUDIO
    extern void ps101_stream_services(struct ps101_services *);
    if(!emu)ps101_stream_services(&api);
#endif
    if(emu){
        api.stream_open=emu_open;api.stream_write=emu_pcm;
        api.stream_queued=emu_queued;api.stream_close=emu_close;
    }
    if(!emu&&!force_cpu)api.gpu=mali_start();
    trace(api.gpu?"PGL MALI-450\n":"PGL CPU\n");
    ((void (*)(struct ps101_services*))ENGINE_BASE)(&api);
}
