/* Production timeline/renderer, deterministic clock; GPL-2.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/boot_motion.h"
#include "../../src/kernel/fb.h"
#include "../../src/kernel/boot_anim.h"
#include <time.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif
unsigned width=1920, height=1080, pitch=1920*4;
unsigned char *fb;
static volatile uint64_t clock_ms=100000;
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
/* Core 2 stand-in: a thread (only in the modes that enable it). */
static int host_cores;
static volatile long anim_presents, last_anim_frame=-1, last_anim_fade=-1;
static DWORD main_thread;
static DWORD WINAPI host_thread(LPVOID fn) { ((void (*)(void))fn)(); return 0; }
int boot_motion_host_run_on(unsigned core, void (*fn)(void)) {
    if (!host_cores || core != 2) return -1;
    HANDLE h=CreateThread(0,0,host_thread,(LPVOID)fn,0,0); if(!h) return -1; CloseHandle(h); return 0;
}
/* Wait until core 2 has flipped frame f (fade d); bounded. */
static void wait_anim(long f, long d) {
    for (int i=0;i<4000000 && !(last_anim_frame==f && last_anim_fade==d);i++) Sleep(0);
    assert(last_anim_frame==f && last_anim_fade==d);
}
void fb_begin_frame(void) { }
void fb_present(void) {
    if (GetCurrentThreadId()==main_thread) presents++;
    else { last_anim_frame=(long)boot_motion_test_frame(); last_anim_fade=(long)boot_motion_test_fade(); InterlockedIncrement(&anim_presents); }
}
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
    /* core 2 keeps pace with the clock (it would on hardware: 60 fps) */
    long want=(long)((clock_ms-100000)*60/1000);
    for (int i=0;i<4000000 && host_cores && boot_motion_test_anim() && last_anim_frame<want;i++) Sleep(0);
}
/* Video: the gate's chores advance one 60 fps frame, wait for core 2 to
 * flip it and emit it. */
static unsigned vframe;
static void video_chores(void *ctx) {
    (void)ctx;
    if (!boot_motion_test_anim()) return;
    vframe++; clock_ms=100000+((uint64_t)vframe*1000+59)/60;
    for (int i=0;i<4000000 && last_anim_frame!=(long)vframe && boot_motion_test_anim();i++) Sleep(0);
    fwrite(fb,1,(size_t)pitch*height,stdout);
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
    main_thread=GetCurrentThreadId();
    host_cores=!strcmp(mode,"anim")||!strcmp(mode,"yield")||!strcmp(mode,"video");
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
        boot_motion_start();assert(boot_motion_io_active()==!host_cores);clock_ms+=90;boot_motion_start(); // cannot reset clock
        if(!strcmp(mode,"video")) {
            /* core 2 renders every 60 fps frame; raw BGRX on stdout. The app's
             * first frame is ready at argv[3] ms (default 7400). */
#ifdef _WIN32
            _setmode(_fileno(stdout),_O_BINARY);
#endif
            unsigned ready=argc>=4?(unsigned)atoi(argv[3]):7400;
            fwrite(fb,1,(size_t)pitch*height,stdout);   /* frame 0, drawn by start */
            for(vframe=1;vframe*1000/60<ready;vframe++) {
                clock_ms=100000+((uint64_t)vframe*1000+59)/60;boot_motion_poll();wait_anim((long)vframe,0);
                assert(!boot_motion_io_active());
                fwrite(fb,1,(size_t)pitch*height,stdout);
            }
            vframe--;assert(boot_motion_before_app(video_chores,0));
            for(unsigned i=0;i<30;i++) fwrite(fb,1,(size_t)pitch*height,stdout); /* the dark hand-over frame, held */
            fflush(stdout);
            assert(presents==1); /* the foreground drew frame 0 only */
        } else if(!strcmp(mode,"bench")) {
            /* cost of render (procedural frame + 2x upscale + wordmark) per frame */
            double worst=0,total=0;unsigned worst_i=0;
            for(unsigned i=1;i<=BOOT_ANIM_FRAMES;i++) {
                clock_t c0=clock();clock_ms=100000+(i*1000+59)/60;boot_motion_poll();
                double ms=(double)(clock()-c0)*1000.0/CLOCKS_PER_SEC;total+=ms;if(ms>worst){worst=ms;worst_i=i;}
            }
            fprintf(stderr,"bench: mean %.2f ms/frame, worst %.2f ms (frame %u)\n",total/BOOT_ANIM_FRAMES,worst,worst_i);
        } else if(!strcmp(mode,"anim")||!strcmp(mode,"yield")) {
            /* the whole clip on core 2; the foreground never paints and its SD
             * reads stay full size (io_active 0) */
            assert(boot_motion_test_anim()&&presents==1);
            unsigned end=!strcmp(mode,"yield")?300:444;
            for(unsigned i=1;i<=end;i++) {
                clock_ms=100000+((uint64_t)i*1000+59)/60;boot_motion_poll();wait_anim((long)i,0);
                assert(!boot_motion_io_active()&&presents==1);
                if(!strcmp(mode,"anim")&&(i==179||i==180||i==181||i==420)) snapshot(argv[2],i*1000/60);
            }
            assert(boot_motion_test_done()&&boot_motion_test_idle_paints()>=end-180);
            if(!strcmp(mode,"yield")) {
                boot_motion_yield_core(2);assert(!boot_motion_test_anim());
                long n=anim_presents;clock_ms+=1000;boot_motion_poll();assert(presents==1&&anim_presents==n); /* held */
            }
            assert(boot_motion_before_app(chores,(void*)1));assert(boot_motion_test_fade()==256);
            assert(!boot_motion_test_anim());
            if(!strcmp(mode,"yield")) assert(presents>1); else assert(presents==1); /* who drew the fade */
            assert(services>=17&&services<=60);
        } else if(!strcmp(mode,"gate")) {
            assert(boot_motion_before_app(chores,(void*)1));
            /* plays to 3 s, then fades out (300 ms) in motion before the app flips */
            assert(services>=188&&services<=196);assert(clock_ms>=103300&&clock_ms<103400);
            assert(boot_motion_test_frame()>=BOOT_ANIM_FRAMES&&boot_motion_test_alpha()==1000&&boot_motion_test_fade()==256);
        } else {
            assert(argc>=3); snapshot(argv[2],0);
            const unsigned ts[]={100,1000,2000,2250,2500,2750,2999,3000,9000};
            for(unsigned i=0;i<sizeof ts/sizeof ts[0];i++) {
                clock_ms=100000+ts[i];boot_motion_poll();
                assert(boot_motion_test_frame()==(ts[i]>=3000?BOOT_ANIM_FRAMES:ts[i]*60/1000));
                assert(boot_motion_test_done()==(ts[i]>=3000));
                snapshot(argv[2],ts[i]);
            }
            int p=presents;clock_ms+=10000;boot_motion_poll();assert(presents==p); // no core 2: held
            assert(boot_motion_test_fade()==0);
            assert(boot_motion_before_app(chores,(void*)1));assert(services>=17&&services<=20);
            assert(boot_motion_test_fade()==256);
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
    free(fb);fputs("production boot timeline/ownership passed\n",stderr);return 0;
}
