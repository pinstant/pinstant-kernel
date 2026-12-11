// GPL-2.0-or-later
#ifndef APPTHREADS_H
#define APPTHREADS_H
#include <stdint.h>
#include "pin_threads.h"
#include "pin_loading_job.h"
struct prog;
struct pin_v3d_submit_cl;
struct pin_v3d_submit_csd;
int64_t abi_gpu_submit_worker(struct prog *,const struct pin_v3d_submit_cl *);
int64_t abi_gpu_submit_csd_worker(struct prog *,const struct pin_v3d_submit_csd *);
int abi_gpu_poll_worker(struct prog *,int64_t);
void appthreads_gpu_notify(void); // after releasing L_GPU; no app pointers retained
const struct pin_threads_api *appthreads_table(uint32_t size);
int appthreads_owned(const struct prog *p);
void appthreads_pause(struct prog *p);
void appthreads_resume(struct prog *p);
void appthreads_stop(struct prog *p);
void appthreads_boot_probe(void);

// Platform boundary, also used by the host contract fixture.
int appthreads_available(void);
unsigned appthreads_context(void); // main=0, logical workers=1..max
struct prog *appthreads_foreground(void); // only a foreground game, else NULL
int appthreads_range(const void *p, uint64_t n, int executable);
int appthreads_launch(unsigned index, void *stack, uint64_t size);
void appthreads_finish(void) __attribute__((noreturn));
uint64_t appthreads_clock(void);
uint64_t appthreads_run_ticks(unsigned cpu);   // cpu 0/1 = cores 2/3: CNTPCT ticks spent in app worker threads
void appthreads_relax(void);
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
