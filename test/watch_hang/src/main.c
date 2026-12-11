// Hang Test - kernel test app for the app watcher (src/kernel/watch.c).
// GPL-2.0-or-later (this project). Agent A.
//   1  busy loop in the app (no ABI calls): the watcher must ask after ~5 s
//   2  stuck inside a kernel call (needs EXTRA_CFLAGS=-DWATCH_SELFTEST): asked after ~10 s
//   3  pin_loading(12000), then 8 s without frames: must NOT be flagged
//   4  ignore QUIT_REQUEST (keeps presenting): force-closed after the grace
// Logs "hangtest: ..." lines with time stamps for measuring.
#include <pinstant/pin.h>

static volatile unsigned long spin;

static void busy_ms(uint64_t ms)
{
    uint64_t end = pin_time_us() + ms * 1000;
    while (pin_time_us() < end) spin++;          // time_us is not a pause point
}

int pin_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct pin_fb fb;
    if (pin_fb_init(&fb, 640, 360) < 0) pin_panic("hangtest: no framebuffer");
    int ignore_quit = 0, frame = 0;
    const char *msg = "1 busy loop   2 stuck in kernel   3 loading 12 s   4 ignore quit";
    for (;;) {
        pin_input_update();
        if (pin_quit_requested() && !ignore_quit) break;
        if (pin_key_pressed(PIN_KEY_1)) {
            pin_log("hangtest: busy loop in the app from %llu ms", (unsigned long long)(pin_time_us() / 1000));
            for (;;) spin++;
        }
        if (pin_key_pressed(PIN_KEY_2)) {
            pin_log("hangtest: stuck in a kernel call from %llu ms", (unsigned long long)(pin_time_us() / 1000));
            pin_log("watch-test: spin in kernel");
            msg = "kernel call returned: not a WATCH_SELFTEST kernel";
        }
        if (pin_key_pressed(PIN_KEY_3)) {
            int g = pin_loading(12000);
            pin_log("hangtest: loading hint granted %d ms; 8 s without frames", g);
            busy_ms(8000);
            pin_loading(0);
            pin_log("hangtest: survived the 8 s load");
            msg = "survived 8 s of loading";
        }
        if (pin_key_pressed(PIN_KEY_4)) { ignore_quit = 1; msg = "ignoring quit requests now: quit from Home"; }
        pin_fb_clear(&fb, PIN_RGB(40, 10, 10));
        pin_fb_text(&fb, 16, 16, 3, PIN_RGB(255, 255, 255), "Hang Test");
        pin_fb_text(&fb, 16, 120, 1, PIN_RGB(255, 220, 160), msg);
        pin_fb_rect(&fb, (frame++ * 4) % 620, 200, 20, 20, PIN_RGB(255, 255, 255));   // shows it is alive
        pin_fb_present(&fb);
    }
    pin_fb_free(&fb);
    return 0;
}
