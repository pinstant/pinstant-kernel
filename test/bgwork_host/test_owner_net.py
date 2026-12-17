#!/usr/bin/env python3
"""Stage 1: network entries act for the context's owner on the worker cores
(abi.c P(), appthreads_context_owner), never for the foreground's cur."""
from common import body, run
P = 'src/kernel/appthreads_platform.c'; A = 'src/kernel/abi.c'
src = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define PIN_THREAD_MAX_WORKERS 16u
#define APPTHREADS_CONTEXTS 24u
#define PIN_PERM_NET 1
#define PIN_PERM_MULTIPLAYER 2
#define PIN_E_ACCES -13
#define NET_ANY (PIN_PERM_NET | PIN_PERM_MULTIPLAYER)
struct prog { int perms; const char *id; };
struct ctx { uint64_t x[12], sp; };
static struct native_worker { struct ctx app; struct prog *owner; } native_workers[APPTHREADS_CONTEXTS];
static struct scheduler_core { unsigned current; } schedulers[2];
static uint32_t core = 1, spin_fg_core = 1;
static uint32_t smp_core_id(void) { return core; }
static struct prog *cur, *duo;
static struct prog *duo_core_prog(void) { return duo; }
static const void *seen;
static int netabi_state(const void *o, int h) { seen = o; return h; }
static int64_t netabi_send(const void *o, int h, const void *b, uint64_t n) { (void)b; seen = o; return h + (int64_t)n; }
static int64_t netabi_recv(const void *o, int h, void *b, uint64_t n) { (void)b; seen = o; return h + (int64_t)n; }
static int netabi_close(const void *o, int h) { seen = o; return h; }
static int netabi_udp_open(const void *o, uint16_t port) { seen = o; return port; }
'''
src += body(P, 'struct prog *appthreads_context_owner(void) {') + '\n'
src += body(A, 'static inline struct prog *P(void)') + '\n'
src += body(A, '#define NEED(perm)', macro=True) + '\n'
for f in ('static int a_net_state(', 'static int64_t a_net_send(', 'static int64_t a_net_recv(',
          'static int a_net_close(', 'static int a_net_udp_open('):
    src += body(A, f, macro=True) + '\n'
src += r'''
int main(void) {
    static struct prog game = {NET_ANY, "game"}, player = {PIN_PERM_NET, "player"}, offline = {0, "off"};
    cur = &game;
    assert(a_net_state(3) == 3 && seen == &game);                     // foreground: cur
    core = 2; schedulers[0].current = 5; native_workers[4].owner = &player;
    assert(a_net_send(1, "x", 4) == 5 && seen == &player);            // core 2: the context's owner
    assert(a_net_udp_open(53) == 53 && seen == &player);
    core = 3; schedulers[1].current = 0;
    assert(a_net_close(2) == 2 && seen == &game);                     // core 3 with no context: nobody's, falls back
    duo = &player;
    assert(a_net_state(2) == 2 && seen == &player);                   // Duo copy without a worker
    schedulers[1].current = 7; native_workers[6].owner = &offline; seen = 0;
    assert(a_net_recv(1, 0, 1) == PIN_E_ACCES && !seen);              // the owner's permissions, not cur's
    duo = 0;
    spin_fg_core = 3;
    assert(a_net_state(9) == 9 && seen == &game);                     // the foreground thread on core 3: cur
    core = 0; spin_fg_core = 1; assert(a_net_state(1) == 1 && seen == &game);
    puts("owner-explicit net PASS: foreground cur, worker-core owners, owner permissions, fg on core 3");
}
'''
run('owner-net', src)
