// dash.c - runs the dashboard (src/ui, "UI2") inside the kernel until it
// ships as the shell package org.pinstant.dashboard (PLATFORM_PLAN.md 3a, v1.9c:
// no dashboard in the OS image). The old CPU-drawn dashboard is gone: when
// there is no dashboard to run, kernel.c shows the recovery screen
// (recovery.c). GPL-2.0-or-later (this project). Agent D.
#include "dash.h"
#include "logo.h"

// Busy frame for blocking storage jobs (storage_dev.c): the boot logo with a
// full bar, under the debug log.
void dash_render(long t)
{
    logo_render(t, 1000);
}

#ifndef USE_UI2
#define USE_UI2 0
#endif
#if USE_UI2
#ifndef QUAKE
#define QUAKE 1          // as kernel.c: build.sh passes -DQUAKE=0 without Quake
#endif
#include "kernel.h"
#include "kbd.h"
#include "dbg.h"
#include "hvs.h"
#include "ui.h"
#if QUAKE
#include "quake_glue.h"
#endif
void libc_heap_init(void *base, unsigned long size);
extern void (*pgl_present_override)(const void *buf, int w, int h, int pitch);

static int ui2_state;                // 0 not started, 1 GPU UI, -1 failed (recovery screen)

static void ui2_present(const void *buf, int w, int h, int pitch)
{
    hvs_present_scaled(buf, (unsigned)w, (unsigned)h, (unsigned)pitch);
}

static uint64_t ui2_clock_us(void)
{
    uint64_t c = read_cntpct(), f = read_cntfrq();
    return c / f * 1000000ULL + c % f * 1000000ULL / f;
}

#if QUAKE
static void ui2_quake(void)
{
    dbg_log("Q pressed: starting Quake");
    ui_suspend();                    // frees every pgl/GPU object
    pgl_present_override = 0;
    quake_start();                   // re-inits the heap + pgl; never returns
}
#endif

int dash2_frame(long t, unsigned int keys)
{
    if (!ui2_state) {
        libc_heap_init((void *)0x40000000UL, 0x40000000UL);
        pgl_present_override = ui2_present;
        ui_clock_us = ui2_clock_us;
#if QUAKE
        ui_quake_hook = ui2_quake;
#endif
        if (ui_init(1920, 1080) == 0) {
            ui2_state = 1;
            dbg_use_overlay(1);      // log on an HVS overlay above GPU frames
            dbg_log("ui2: GPU dashboard up");
        } else {
            ui2_state = -1;
            pgl_present_override = 0;
            hvs_present_scaled(0, 0, 0, 0);
            dbg_log("ui2: GPU init failed: recovery screen");
        }
        dbg_boot_done();
    }
    if (ui2_state < 0) return 0;     // caller shows the recovery screen
    ui_input_t in;
    memset(&in, 0, sizeof in);              // no mouse / pad fields here: all zero
    if (keys & K_UP) in.held |= UIK_UP;
    if (keys & K_DOWN) in.held |= UIK_DOWN;
    if (keys & K_LEFT) in.held |= UIK_LEFT;
    if (keys & K_RIGHT) in.held |= UIK_RIGHT;
    if (keys & (K_USE | K_FIRE)) in.held |= UIK_OK;
    if (keys & K_ESC) in.held |= UIK_BACK;
    if (keys & K_MENU) in.held |= UIK_TAB;
    if (keys & K_TAB_PREV) in.held |= UIK_TAB_PREV;
    if (keys & K_TAB_NEXT) in.held |= UIK_TAB_NEXT;
    if (keys & K_PAGE_UP) in.held |= UIK_PAGE_UP;
    if (keys & K_PAGE_DOWN) in.held |= UIK_PAGE_DOWN;
    in.hid = kbd_report();
    in.show_perf = dbg_visible();
    in.perf_extra = 0;
    ui_frame(t, &in);
    dbg_draw();                      // overlay mode: re-renders only when dirty
    return 1;
}
#endif
