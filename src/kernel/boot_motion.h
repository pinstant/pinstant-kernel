/* Boot-only display ownership; GPL-2.0-or-later. */
#ifndef BOOT_MOTION_H
#define BOOT_MOTION_H
#include <stdint.h>
/* prepare draws frame zero directly before HVS; start is after SMP handover. */
void boot_motion_prepare(void);
void boot_motion_start(void);
void boot_motion_poll(void);
int boot_motion_pending(void);
int boot_motion_owns_display(void);
/* Pure renderer only, no NET/input/storage. Foreground SD safe points only. */
int boot_motion_io_active(void);
/* Gate a validated main frame, pumping chores outside driver locks. A
 * reentrant presentation returns 0 and must not flip. After final validation,
 * release_app immediately before the app flip to release ownership permanently. */
int boot_motion_before_app(void (*service)(void *), void *ctx);
void boot_motion_release_app(void);
void boot_motion_cancel(void); /* recovery takes ownership immediately */
/* Before claiming core 2 or 3 for long-lived work (app worker schedulers,
 * the foreground's hop to core 3): the boot animation stops using it
 * within one frame (bounded wait). Any core, any time; idempotent. */
void boot_motion_yield_core(unsigned core);
#ifdef BOOT_MOTION_HOST
uint64_t boot_motion_host_ms(void);
unsigned boot_motion_test_frame(void);
unsigned boot_motion_test_alpha(void);
int boot_motion_test_done(void);
unsigned boot_motion_test_fade(void);
int boot_motion_test_anim(void);
unsigned boot_motion_test_idle_paints(void);
/* Host stand-in for smp_run_on: run fn on another thread, 0 = posted. */
int boot_motion_host_run_on(unsigned core, void (*fn)(void));
#endif
#endif
