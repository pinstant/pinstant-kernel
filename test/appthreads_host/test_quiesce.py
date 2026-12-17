#!/usr/bin/env python3
"""Quiesce, then freeze: the real prog_pause_point suspend path with a program
that has workers (docs/app-threads.md "Suspend: quiesce, then freeze")."""
from pathlib import Path
import os, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[2]
def body(signature):
    s = (ROOT/'src/kernel/loader.c').read_text(); start = s.index(signature); end = s.index('{', start)+1; depth = 1
    while depth: depth += (s[end] == '{')-(s[end] == '}'); end += 1
    return s[start:end]
source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define USE_AUDIO 0
#define PROG_EVQ 16
#define SUSPEND_GRACE_MS 1000
enum { PROG_FREE, PROG_RUNNING, PROG_SUSPENDED };
enum { PIN_EV_SUSPENDING_DRAFT = 36, PIN_EV_RESUMED_DRAFT = 37 };
struct ctx { int unused; };
struct ev { int type; };
struct prog {
    int state, kill_req, suspend_req, susp_phase, susp_evidx, evt, evh, resumed_value;
    uint64_t quit_deadline, susp_deadline, susp_vbl, susp_start, t_frozen_us, last_input_ms;
    struct ev evq[PROG_EVQ]; struct ctx ctx, *ret; char id[8];
};
static struct prog *cur;
static uint64_t now_ms, vbl;
static int quiet = 1, suspendable = 1, stops, freezes, logged_refusal;
static uint64_t st_ms(void) { return now_ms; }
static void st_log(const char *fmt, ...) { if (strstr(fmt, "did not stop its workers")) logged_refusal++; }
static void watch_pause_point(struct prog *p) { (void)p; }
static void safestop_pause_point(struct prog *p) { (void)p; }
static void prog_exit(struct prog *p, int c) { (void)p; (void)c; assert(0); }
static int liverun_is(const struct prog *p) { (void)p; return 0; }
static int liverun_wanted(const struct prog *p) { (void)p; return 0; }
static void liverun_enter(struct prog *p) { (void)p; }
static int appthreads_suspendable(const struct prog *p) { (void)p; return suspendable; }
static int appthreads_quiesced(const struct prog *p) { (void)p; return quiet; }
static void appthreads_stop(struct prog *p) { (void)p; assert(quiet); stops++; }
static uint64_t abi_vblanks(void) { return vbl; }
static uint64_t abi_prog_time_us(struct prog *p) { (void)p; return 0; }
static void abi_display_restore(struct prog *p) { (void)p; }
static void abi_event_push(struct prog *p, int type, int a, int b) {
    (void)a; (void)b; p->evq[p->evt].type = type; p->evt = (p->evt + 1) % PROG_EVQ;
}
static void ctx_switch(struct ctx *save, const struct ctx *load) {
    (void)save; (void)load; assert(cur->state == PROG_SUSPENDED && stops == freezes + 1); freezes++;
}
static int last_event(struct prog *p) { return p->evq[(p->evt - 1 + PROG_EVQ) % PROG_EVQ].type; }
static void take_events(struct prog *p) { p->evh = p->evt; }
'''
source += '\n' + body('static int ev_pending(') + '\n' + body('void prog_pause_point(')
source += r'''
int main(void) {
    static struct prog p; struct ctx parent; p.ret = &parent; p.state = PROG_RUNNING; cur = &p;
    // 1. Opted in, workers alive: SUSPENDING goes out with two seconds' grace.
    quiet = 0; p.suspend_req = 1;
    prog_pause_point(&p);
    assert(p.susp_phase == 1 && last_event(&p) == PIN_EV_SUSPENDING_DRAFT && p.susp_deadline == 2000);
    take_events(&p); prog_pause_point(&p); assert(p.susp_phase == 2);
    // frames go by while it joins its workers: no freeze yet
    for (int i = 0; i < 5; i++) { vbl++; now_ms += 100; prog_pause_point(&p); assert(!freezes && !stops && p.susp_phase == 2); }
    // joined: frozen after its next frame, the idle set dropped first
    quiet = 1; vbl++; prog_pause_point(&p);
    assert(freezes == 1 && stops == 1 && p.state == PROG_RUNNING && last_event(&p) == PIN_EV_RESUMED_DRAFT);
    // 2. Workers still alive at the deadline: called off, RESUMED at once, never frozen.
    take_events(&p); now_ms = 0; quiet = 0; p.suspend_req = 1;
    prog_pause_point(&p); take_events(&p); prog_pause_point(&p);
    now_ms = 2001; vbl++; prog_pause_point(&p);
    assert(freezes == 1 && stops == 1 && !p.susp_phase && logged_refusal == 1);
    assert(last_event(&p) == PIN_EV_RESUMED_DRAFT && p.state == PROG_RUNNING);
    // 3. Not opted in, workers alive: the request is dropped, nothing sent.
    take_events(&p); suspendable = 0; p.suspend_req = 1; int before = p.evt;
    prog_pause_point(&p); assert(!p.suspend_req && !p.susp_phase && p.evt == before);
    // 4. No workers at all: the plain grace, frozen after the next frame.
    suspendable = 1; quiet = 1; now_ms = 0; p.suspend_req = 1;
    prog_pause_point(&p); assert(p.susp_deadline == 1000);
    take_events(&p); prog_pause_point(&p); vbl++; prog_pause_point(&p);
    assert(freezes == 2 && stops == 2);
    puts("Quiesce/freeze PASS: waits for joins, freezes after the next frame, refuses at the deadline with RESUMED, drops non-opted-in requests");
}
'''
with tempfile.TemporaryDirectory(prefix='quiesce-') as tmp:
    p = Path(tmp)/'test.c'; p.write_text(source); exe = p.with_suffix('')
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-fsanitize=address,undefined', str(p), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
