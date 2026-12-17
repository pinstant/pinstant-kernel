// GPL-2.0-or-later
#ifndef APPTHREADS_H
#define APPTHREADS_H
#include <stdint.h>
#include "pin_threads.h"
#include "pin_loading_job.h"
struct prog;
#define APPTHREADS_OWNERS 6          // programs with a worker set at once (game, shell, saver, apps)
#define APPTHREADS_PER_PROGRAM 12    // of the PIN_THREAD_MAX_WORKERS contexts, one program's most
#define APPTHREADS_BG 8              // background programs' loops (bgsched.c), contexts after the workers
#define APPTHREADS_BG_FIRST (PIN_THREAD_MAX_WORKERS + 1)
#define APPTHREADS_CONTEXTS (PIN_THREAD_MAX_WORKERS + APPTHREADS_BG)
struct ctx;
int appthreads_bg_launch(unsigned slot, struct prog *owner, const struct ctx *start);
unsigned appthreads_bg_self(void);                  // the caller's background slot + 1, or 0
void appthreads_bg_class(unsigned slot, unsigned klass);   // 0 = with the front program's workers .. 2 = the rest
void appthreads_bg_sleep_until(uint64_t deadline_us);
void appthreads_bg_wake(unsigned slot);
void appthreads_bg_end(int code) __attribute__((noreturn));
int appthreads_bg_ended(unsigned slot, int *code);
void appthreads_bg_stop(unsigned slot);
uint64_t appthreads_bg_cpu_us(unsigned slot);
struct pin_v3d_submit_cl;
struct pin_v3d_submit_csd;
int64_t abi_gpu_submit_worker(struct prog *,const struct pin_v3d_submit_cl *);
int64_t abi_gpu_submit_csd_worker(struct prog *,const struct pin_v3d_submit_csd *);
int abi_gpu_poll_worker(struct prog *,int64_t);
void appthreads_gpu_notify(void); // after releasing L_GPU; no app pointers retained
const struct pin_threads_api *appthreads_table(uint32_t size);
int appthreads_owned(const struct prog *p);      // p has workers, a main call, a loading job, main TLS or a core request
int appthreads_live_workers(const struct prog *p);   // p's workers not yet ended
int appthreads_paused(const struct prog *p);
int appthreads_suspendable(const struct prog *p);    // no live worker set, or it asked to be quiesced
int appthreads_quiesced(const struct prog *p);       // no worker, main call or loading job left
void appthreads_pause(struct prog *p);
void appthreads_resume(struct prog *p);
void appthreads_stop(struct prog *p);
void appthreads_boot_probe(void);

// Platform boundary, also used by the host contract fixture.
int appthreads_available(void);
unsigned appthreads_context(void); // main=0, logical workers=1..max
struct prog *appthreads_foreground(void); // the program in front (game, shell, saver, microapp), on its main context, else NULL
int appthreads_range(const void *p, uint64_t n, int executable);
struct prog *appthreads_context_owner(void); // on core 2/3 inside a context: its program, else NULL (abi.c P())
struct prog *appthreads_caller(void);     // the program of the calling context (main: the front one), else NULL
int appthreads_checkpoint(void);          // a worker's lifecycle checkpoint (yield): pause parks, cancel exits
int appthreads_launch(unsigned index, struct prog *owner, void *stack, uint64_t size);
uint32_t appthreads_worker_cores(const struct prog *p);   // 1, or 2 once the owner asked for the shared core
uint32_t appthreads_default_cores(const struct prog *p);  // platform: worker cores before any request (a game 1, the system side 2)
void appthreads_finish(void) __attribute__((noreturn));
uint64_t appthreads_clock(void);
int appthreads_timer_irq(uint64_t *frame);    // PPI 26 on core 2/3: preempt the context in its own code
uint64_t appthreads_preemptions(unsigned cpu);
void appthreads_watch(void);                   // core 0 chore: logs a worker that has not yielded for 1 s
uint64_t appthreads_longest_run_us(void);       // the longest stretch a worker ran without yielding
uint64_t appthreads_run_ticks(unsigned cpu);   // cpu 0/1 = cores 2/3: CNTPCT ticks spent in app worker threads
void appthreads_relax(void);
int appthreads_lifecycle_pending(void);   // a pause/stop waits for the caller's program
void appthreads_wait_begin(unsigned index, uint64_t start, uint64_t timeout);
void appthreads_wake(unsigned index);
uint64_t appthreads_irq_save(void);
void appthreads_irq_restore(uint64_t flags);
void appthreads_fault(void);
void appthreads_poll(void);
int appthreads_main_call_active(const struct prog *);
void appthreads_dispatch(void); // main only, serialized and nonreentrant
void appthreads_fatal(void) __attribute__((noreturn));
void appthreads_worker(unsigned index);
void appthreads_retired(unsigned index);
const struct pin_loading_api *appthreads_loading_table(uint32_t size);
int appthreads_loading_snapshot(const struct prog *,struct pin_loading_status *);
int appthreads_loading_input(const struct prog *,uint32_t type,uint32_t code,int value);
#endif
