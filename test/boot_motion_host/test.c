/* Production timeline/renderer, deterministic clock; GPL-2.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/boot_motion.h"
#include "../../src/kernel/fb.h"
unsigned width=1920, height=1080, pitch=1920*4;
unsigned char *fb;
static uint64_t clock_ms=100000;
void sysboot_mark_at(const char *s,uint64_t t) { (void)s;(void)t; }
static int presents, services, start_logs, end_logs, app_logs, recovery_logs;
void dbg_log(const char *s) { if(strstr(s,"boot-motion start"))start_logs++;if(strstr(s,"boot-motion end"))end_logs++;if(strstr(s,"app-release"))app_logs++;if(strstr(s,"recovery-cancel"))recovery_logs++; }
#if USE_AUDIO
static int cue_starts, cue_stops, cue_ready=1, cue_result;
int audio_boot_cue_ready(void) { return cue_ready; }
int audio_boot_cue_start(void) { assert(clock_ms==100000);cue_starts++;return cue_result; }
void audio_boot_cue_stop(void) { cue_stops++; }
#endif
uint64_t boot_motion_host_ms(void) { return clock_ms; }
void fb_begin_frame(void) { }
void fb_present(void) { presents++; }
/* logo.c's old progress bar dependencies; unused by the motion renderer. */
void clearScreen(unsigned color) { (void)color; }
void fillRoundRect(int x,int y,int w,int h,int r,unsigned c) { (void)x;(void)y;(void)w;(void)h;(void)r;(void)c; }
void fillRect(int x,int y,int w,int h,unsigned c) { (void)x;(void)y;(void)w;(void)h;(void)c; }
unsigned mixColor(unsigned d,unsigned s,int a) { (void)d;(void)a; return s; }
static void chores(void *ctx) {
    assert(ctx==(void*)1); services++;
    /* Nested display commit cannot steal the boot surface. */
    assert(!boot_motion_before_app(chores,ctx));
    clock_ms+=17;
}
static void snapshot(const char *dir,unsigned t) {
    char name[512]; snprintf(name,sizeof name,"%s/render-%04u.ppm",dir,t);
    FILE *f=fopen(name,"wb"); assert(f);
    fprintf(f,"P6\n%u %u\n255\n",width,height);
    for(unsigned y=0;y<height;y++) for(unsigned x=0;x<width;x++) {
        unsigned p=((unsigned*)(fb+y*pitch))[x];
        unsigned char rgb[3]={(unsigned char)(p>>16),(unsigned char)(p>>8),(unsigned char)p};
        assert(fwrite(rgb,1,3,f)==3);
    }
    fclose(f);
}
int main(int argc,char **argv) {
    assert(argc>=2); const char *mode=argv[1];
#if USE_AUDIO
    if(!strcmp(mode,"audiofail")) cue_result=-1;
    if(!strcmp(mode,"audionotready")) cue_ready=0;
#endif
    if(!strcmp(mode,"wide")) { width=800;height=600;pitch=width*4; }
    fb=calloc(height,pitch); assert(fb);
    if(!strcmp(mode,"nofb")) { free(fb);fb=0; boot_motion_prepare();boot_motion_start();assert(!boot_motion_io_active());clock_ms+=3000;boot_motion_poll();assert(boot_motion_test_done());assert(!presents);boot_motion_cancel();puts("nofb passed");return 0; }
    boot_motion_prepare(); assert(!presents&&boot_motion_owns_display());
    if(!strcmp(mode,"recovery")) {
        boot_motion_start();assert(presents==1&&boot_motion_io_active());
        boot_motion_cancel();int p=presents;clock_ms+=8000;boot_motion_poll();boot_motion_start();
        assert(presents==p&&!boot_motion_owns_display()&&!boot_motion_pending()&&!boot_motion_io_active());
        assert(recovery_logs==1);
#if USE_AUDIO
        assert(cue_starts==1&&cue_stops==1);
#endif
        free(fb);puts("recovery after active boot: released scratch and permanently gated renderer");return 0;
    }
    for(unsigned x=0;x<width;x++)assert(((unsigned*)fb)[x]==0); // dark pre-init, not prolonged white still
    if(!strcmp(mode,"cancel")) {
        boot_motion_cancel();boot_motion_start();clock_ms+=10000;boot_motion_poll();assert(!presents);assert(!boot_motion_io_active());
    } else {
        boot_motion_start();assert(boot_motion_io_active());clock_ms+=90;boot_motion_start(); // cannot reset clock
        if(!strcmp(mode,"preview")) {
            assert(argc>=3);
            for(unsigned i=0;i<90;i++) { clock_ms=100000+i*1000/30;boot_motion_poll();snapshot(argv[2],i); }
            clock_ms=103000;boot_motion_poll();
        } else if(!strcmp(mode,"gate")) {
            assert(boot_motion_before_app(chores,(void*)1));
            assert(services>=171&&services<=174);assert(clock_ms>=103000&&clock_ms<103034);
            assert(boot_motion_test_frame()==29&&boot_motion_test_alpha()==1000);
        } else {
            assert(argc>=3); snapshot(argv[2],0);
            const unsigned ts[]={100,1000,2000,2250,2500,2750,2999,3000,9000};
            for(unsigned i=0;i<sizeof ts/sizeof ts[0];i++) {
                clock_ms=100000+ts[i];boot_motion_poll();
                assert(boot_motion_test_frame()==(ts[i]>=3000?29:ts[i]/100));
                assert(boot_motion_test_done()==(ts[i]>=3000));
                if(ts[i]!=9000) snapshot(argv[2],ts[i]);
            }
            int p=presents;clock_ms+=10000;boot_motion_poll();assert(presents==p); // final frame held
            assert(boot_motion_before_app(chores,(void*)1));assert(!services);
        }
        assert(boot_motion_pending()); // gate alone never relinquishes before final plane validation
        boot_motion_release_app();
        assert(!boot_motion_owns_display());
        assert(start_logs==1&&end_logs==1&&app_logs==1&&!recovery_logs);
        int p=presents; clock_ms+=100000; boot_motion_poll(); boot_motion_start();
        assert(presents==p&&!boot_motion_io_active()); // no boot draw after main frame
    }
#if USE_AUDIO
    if(!strcmp(mode,"cancel")) { assert(!cue_starts&&!cue_stops); }
    else if(!strcmp(mode,"audiofail")) { assert(cue_starts==1&&!cue_stops); }
    else if(!strcmp(mode,"audionotready")) { assert(!cue_starts&&!cue_stops); }
    else { assert(cue_starts==1&&cue_stops==1); }
#endif
    free(fb);puts("production boot timeline/ownership passed");return 0;
}
