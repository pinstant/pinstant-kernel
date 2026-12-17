#!/usr/bin/env python3
"""Run the production display commit body at direct and dispatched boundaries."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/abi.c').read_text();start=s.index('static int a_display_commit(');end=s.index('\nstatic int a_display_wait_vsync',start)
source=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
// (agent D) a game running on under the dashboard (liverun.c) is not part of this test: never one
#define liverun_is(p) 0
#define liverun_can(p) 0
#define liverun_wanted(p) 0
#define liverun_game() 0
#define liverun_poll(p) 0
#define liverun_present(p, pl, n, nowait) 0
#define liverun_quit(g, ms) 0
#define liverun_to_front(p) (&(p)->ctx)
#define liverun_request(p) ((void)(p))
#define liverun_enter(p) ((void)(p))
#define liverun_drop(p) ((void)(p))
#define liverun_pump(p) ((void)(p))
#define liverun_yield(p) ((void)(p))
#define liverun_gpu_gate(p) ((void)(p))
#define liverun_gpu_done(p) ((void)(p))
#define liverun_wait_flip(p) ((void)(p))
#define liverun_sleep_until(p, t) ((void)(p))
#define liverun_front_built() ((void)0)
#define liverun_front_wait() ((void)0)
static unsigned vblanks;
#define APP_PLANES_MAX 4
#define PIN_E_INVAL -22
#define PIN_E_AGAIN -11
#define PIN_COMMIT_WAIT 1u
#define PIN_COMMIT_NOWAIT 2u
#define PIN_COMMIT_POLL 4u
#define USE_VDEC 0
struct pin_plane {int bo_handle;};
struct prog {struct pin_plane planes[4];uint32_t n_planes;int slot;};
// (agent D) the hand-over timing log: no hand-over in this test
#define SLOT_GAME 0
static uint64_t handover_t0_us,liverun_front_us;
static uint64_t us_now(void){return 0;}
static void st_log(const char*f,...){(void)f;}
struct app_plane_set {int yuv;};
static struct prog app,*display_owner=&app;
static int callback,pumped,shown,framed,invalid,covered,sliced;
static struct prog *P(void){return &app;}
static int plane_set(struct prog*p,const struct pin_plane*x,uint32_t n,struct app_plane_set*s){(void)p;(void)x;(void)n;(void)s;return invalid;}
static int scrsave_covers(struct prog*p){(void)p;return covered;}
static void scrsave_slice_done(struct prog*p){(void)p;sliced++;}
static int queued_shows,flip_queued;
static int show_planes_mode(struct prog*p,int nowait){(void)p;shown++;queued_shows+=nowait;return 0;}
static int hvs_flip_queued(void){return flip_queued;}
struct prog_bo {uint32_t scanned;};
static struct prog_bo bo1,bo2;
static struct prog_bo *bo_get(struct prog*p,int h){(void)p;return h==1?&bo1:h==2?&bo2:0;}
static void sysboot_shell_frame(void){framed++;}
static void pump(struct prog*p){(void)p;pumped++;}
static int appthreads_main_call_active(const struct prog*p){assert(p==&app);return callback;}
'''+s[start:end]+r'''
int main(void){
 struct pin_plane plane={1};
 assert(!a_display_commit(&plane,1,0));assert(pumped==1&&shown==1&&framed==1);
 callback=1;assert(!a_display_commit(&plane,1,0));assert(pumped==1&&shown==2&&framed==2);
 assert(!a_display_commit(0,0,0));assert(!app.n_planes&&pumped==1&&shown==3);
 invalid=-22;assert(a_display_commit(&plane,1,0)==-22);assert(shown==3&&pumped==1);
 invalid=0;covered=1;assert(!a_display_commit(&plane,1,0));assert(sliced==1&&shown==3&&pumped==1);
 callback=0;assert(!a_display_commit(&plane,1,0));assert(sliced==2&&pumped==2);
 // PIN_COMMIT_NOWAIT queues; while one is queued the next changes nothing.
 covered=0;int before=shown,pumps=pumped;struct pin_plane next={2};
 assert(bo1.scanned && !bo2.scanned);                       // every committed BO is remembered as shown
 assert(!a_display_commit(&plane,1,PIN_COMMIT_NOWAIT));assert(shown==before+1&&queued_shows==1&&pumped==pumps+1);
 assert(!a_display_commit(0,0,PIN_COMMIT_POLL));assert(shown==before+1&&pumped==pumps+1); // poll changes nothing
 flip_queued=1;
 assert(a_display_commit(0,0,PIN_COMMIT_POLL)==PIN_E_AGAIN);
 assert(a_display_commit(&next,1,PIN_COMMIT_NOWAIT)==PIN_E_AGAIN);
 assert(shown==before+1&&app.planes[0].bo_handle==1&&!bo2.scanned&&pumped==pumps+1);
 // Waiting commits are never refused, with or without the v1 flag.
 assert(!a_display_commit(&next,1,PIN_COMMIT_WAIT|PIN_COMMIT_NOWAIT));assert(shown==before+2&&queued_shows==1&&bo2.scanned);
 assert(!a_display_commit(&plane,1,0));assert(shown==before+3&&queued_shows==1);
 flip_queued=0;
 assert(!a_display_commit(0,0,PIN_COMMIT_NOWAIT));assert(queued_shows==1&&!app.n_planes); // an empty set always waits
 puts("Display callback PASS: real latch preserved, nested lifecycle pump deferred, direct commits still pump, validation and saver paths, queued commit and poll");
}
'''
with tempfile.TemporaryDirectory() as tmp:
 path=Path(tmp)/'display.c';path.write_text(source);exe=path.with_suffix('')
 subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(path),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
