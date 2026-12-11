/* Exact supplied GIF on a monotonic, boot-only timeline. GPL-2.0-or-later.
 * Foreground-only state: core0/IRQs must never render or enter the gate.
 * One bounded 1080p decoded frame; independent zstd frames mean late
 * ticks skip directly, never extend the clip or decode an unbounded backlog.
 */
#include "boot_motion.h"
#include "boot_motion_asset.h"
#include "fb.h"
#include "logo.h"
#include "../lib/zstd.h"
#ifndef BOOT_MOTION_HOST
#include "kernel.h"
#include "spin.h"
#endif
#if USE_AUDIO
#include "boot_audio.h"
#endif
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "dbg.h"
#ifndef BOOT_MOTION_HOST
#include "sysboot.h"
#else
void sysboot_mark_at(const char *what, uint64_t ticks);
#endif

// CPU-only scratch is needed for just this boot; keep it off the fixed
// below-288MiB image budget (the full Quake/UI build also needs that RAM).
static unsigned *pixels;
static uint64_t started_at, last_paint;
static unsigned frame, alpha, paints, skipped, decoded_frames, max_render_ms;
static int end_logged;
static unsigned display_owned;
static int prepared, started, released, decoded = -1, drawing, waiting, done, cue;
static uint64_t now_ms(void)
{
#ifdef BOOT_MOTION_HOST
    return boot_motion_host_ms();
#else
    uint64_t t = read_cntpct(), f = read_cntfrq();
    return t / f * 1000 + t % f * 1000 / f;
#endif
}
static int foreground(void)
{
#ifndef BOOT_MOTION_HOST
    if (spin_live && smp_core_id() != 1) return 0;
#endif
    return 1;
}
static void stop_cue(void)
{
#if USE_AUDIO
    if (cue) audio_boot_cue_stop();
#endif
    cue = 0;
}
static void report(const char *event, uint64_t elapsed, int ready)
{
    char line[96];
    if (event[0] == 's')
        snprintf(line, sizeof line, "boot-motion start ready=%d cue=%d", ready, cue);
    else if (event[0] == 'c')
        snprintf(line, sizeof line, "boot-motion end ms=%llu paint=%u decode=%u skip=%u max=%ums",
            (unsigned long long)elapsed, paints, decoded_frames, skipped, max_render_ms);
    else
        snprintf(line, sizeof line, "boot-motion %s ms=%llu", event, (unsigned long long)elapsed);
    dbg_log(line);
    /* Timeline marks are RAM-only; the shell persists them later. Never
     * perform filesystem writes from the SD renderer safe point. */
    sysboot_mark_at(event[0] == 's' ? "motion-start" : event[0] == 'c' ? "motion-end" :
        event[0] == 'a' ? "motion-app" : "motion-recovery", 0);
}
static void report_end(uint64_t elapsed)
{
    if (done && !end_logged) { end_logged = 1; report("complete", elapsed, 0); }
}
static int render(void)
{
    if (!pixels || !fb || !width || !height || pitch < width * 4u) return 0;
    if (decoded != (int)frame) {
        size_t n = ZSTD_decompress(pixels, BOOT_MOTION_FRAME_BYTES,
            boot_motion_zstd + boot_motion_offsets[frame],
            boot_motion_offsets[frame + 1] - boot_motion_offsets[frame]);
        if (ZSTD_isError(n) || n != BOOT_MOTION_FRAME_BYTES) return 0;
        // The offline predictor stores per-channel modular horizontal deltas.
        // Restore packed 6-bit B/G/R with independent byte lanes, then expand
        // to full 8-bit color. Row boundary resets make frames independent.
        for (unsigned y=0; y<BOOT_MOTION_HEIGHT; y++) {
            unsigned a=0;
            unsigned *r=pixels+(size_t)y*BOOT_MOTION_WIDTH;
            for (unsigned x=0; x<BOOT_MOTION_WIDTH; x++) {
                unsigned d=r[x];
                a=(((a&0x00ff00ffu)+(d&0x00ff00ffu))&0x00ff00ffu) |
                  (((a&0x0000ff00u)+(d&0x0000ff00u))&0x0000ff00u);
                r[x]=((a&0x003f3f3fu)<<2)|((a>>4)&0x00030303u);
            }
        }
        decoded = (int)frame;
        decoded_frames++;
    }
    unsigned w=width,h=(unsigned)((uint64_t)w*BOOT_MOTION_HEIGHT/BOOT_MOTION_WIDTH);
    if (h>height) { h=height;w=(unsigned)((uint64_t)h*BOOT_MOTION_WIDTH/BOOT_MOTION_HEIGHT); }
    if (!w || !h) return 0;
    unsigned x0=(width-w)/2,y0=(height-h)/2;
    if (w==BOOT_MOTION_WIDTH && h==BOOT_MOTION_HEIGHT && x0==0 && y0==0) {
        // Normal TV mode: the offline 1080p derivative needs no runtime scaling.
        for (unsigned y=0;y<h;y++) memcpy(fb+(size_t)y*pitch,pixels+(size_t)y*w,(size_t)w*4);
    } else {
        unsigned edge[BOOT_MOTION_WIDTH+1];
        for (unsigned i=0;i<=BOOT_MOTION_WIDTH;i++) edge[i]=(unsigned)(((uint64_t)i*w+BOOT_MOTION_WIDTH-1)/BOOT_MOTION_WIDTH);
        for (unsigned y=0;y<height;y++) {
            unsigned *row=(unsigned *)(fb+(size_t)y*pitch);
            if (y<y0 || y>=y0+h) { for(unsigned x=0;x<width;x++)row[x]=0;continue; }
            const unsigned *src=pixels+(uint64_t)(y-y0)*BOOT_MOTION_HEIGHT/h*BOOT_MOTION_WIDTH;
            for(unsigned x=0;x<x0;x++)row[x]=0;
            for(unsigned sx=0;sx<BOOT_MOTION_WIDTH;sx++) for(unsigned x=edge[sx];x<edge[sx+1];x++)row[x0+x]=src[sx];
            for(unsigned x=x0+w;x<width;x++)row[x]=0;
        }
    }
    logo_motion_lockup((int)x0, (int)y0, (int)w, (int)h, (int)alpha);
    paints++;
    return 1;
}
void boot_motion_prepare(void)
{
    if (prepared || released) return;
    prepared = 1;
    __atomic_store_n(&display_owned, 1, __ATOMIC_RELEASE);
    // Frame zero is bright white. Keep pre-audio/USB setup dark rather than
    // holding the white flash for an arbitrary hardware initialization time.
    if (fb && width && height && pitch>=width*4u)
        for (unsigned y=0;y<height;y++) memset(fb+(size_t)y*pitch,0,(size_t)width*4);
}
void boot_motion_start(void)
{
    if (started || released || !foreground()) return;
    boot_motion_prepare();
    started = 1;
    if (fb && width && height && pitch>=width*4u) {
        pixels=malloc(BOOT_MOTION_FRAME_BYTES);
        if (!pixels) dbg_log("boot-motion: frame scratch unavailable; staying dark");
        else {
            drawing=1;fb_begin_frame();uint64_t begin=now_ms();int ok=render();
            max_render_ms=(unsigned)(now_ms()-begin);
            if(ok)fb_present();
            drawing=0;
        }
    }
    started_at = now_ms();
    last_paint = started_at;
    int ready = 0;
#if USE_AUDIO
    ready = audio_boot_cue_ready();
    cue = decoded == 0 && ready && audio_boot_cue_start() == 0;
#endif
    report("start", 0, ready);
    /* No hardware/audio wait: missing HDMI or failed cue stays silent. */
}
int boot_motion_owns_display(void) { return __atomic_load_n(&display_owned, __ATOMIC_ACQUIRE) != 0; }
int boot_motion_pending(void) { return started && !released; }
int boot_motion_io_active(void)
{
    return started && !released && !done && foreground() && pixels && fb && width && height;
}
void boot_motion_poll(void)
{
    if (!started || released || drawing || !foreground()) return;
    uint64_t now = now_ms(), elapsed = now >= started_at ? now - started_at : 0;
    unsigned next = elapsed >= 3000 ? 29 : (unsigned)(elapsed / 100);
    unsigned a = elapsed <= 2000 ? 0 : elapsed >= 3000 ? 1000 : (unsigned)(elapsed - 2000);
    if (elapsed >= 3000 && !done) { done = 1; stop_cue(); }
    if (next == frame && a == alpha) { report_end(elapsed); return; }
    if (!done && now - last_paint < 33) return;
    if (next > frame + 1) skipped += next - frame - 1;
    frame = next; alpha = a; last_paint = now;
    if (!pixels || !fb || !width || !height || pitch < width * 4u) { report_end(elapsed); return; }
    drawing = 1;
    uint64_t begin = now_ms();
    fb_begin_frame(); int ok=render();
    uint64_t cost = now_ms() - begin;
    if (cost > max_render_ms) max_render_ms = cost > 0xffffffffu ? 0xffffffffu : (unsigned)cost;
    if(ok)fb_present();
    drawing = 0;
    report_end(elapsed);
}
static void release(const char *reason)
{
    if (released) return;
    released = 1; /* before audio cleanup or any possible nested callback */
    __atomic_store_n(&display_owned, 0, __ATOMIC_RELEASE);
    stop_cue();
    free(pixels); pixels=0;
    uint64_t now = now_ms();
    report(reason, started && now >= started_at ? now - started_at : 0, 0);
}
void boot_motion_release_app(void) { release("app-release"); }
void boot_motion_cancel(void) { release("recovery-cancel"); }
int boot_motion_before_app(void (*service)(void *), void *ctx)
{
    if (released || !started) return 1;
    if (waiting || drawing || !foreground()) return 0;
    waiting = 1;
    while (!done && !released) {
        boot_motion_poll();
        if (service) service(ctx);
    }
    waiting = 0;
    return 1;
}
#ifdef BOOT_MOTION_HOST
unsigned boot_motion_test_frame(void) { return frame; }
unsigned boot_motion_test_alpha(void) { return alpha; }
int boot_motion_test_done(void) { return done; }
#endif
