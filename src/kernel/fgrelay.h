// fgrelay.h - kernel calls that only the foreground thread may make, from a
// program running on a worker core (a background program's loop, a worker).
// GPL-2.0-or-later.
//
// Most entries a background program uses are owner-safe and run where they
// are called (abi.c P(): network, the mixer, the media session, Social's
// state). The rest touch foreground-only state (the toast queue, badges,
// the shell's screensaver, virtual input, the loader): fgrelay_call posts
// them, and the foreground thread runs them at its next present with cur set
// to the caller's program, exactly as a background tick on the foreground
// did. The caller's context sleeps meanwhile (cooperatively), parks for a
// pause, and the call is withdrawn if its program is paused or stopped
// before it ran, so no call outlives its program and no app pointer is used
// after it is gone.
#ifndef FGRELAY_H
#define FGRELAY_H
#include <stdint.h>
struct prog;
typedef int64_t (*fgrelay_fn)(uint64_t a, uint64_t b, uint64_t c, uint64_t d);
#define FGRELAY_SLOTS 32
// owner NULL (the caller is the foreground thread): fn runs at once.
int64_t fgrelay_call(struct prog *owner, fgrelay_fn fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
// Foreground thread, at presents and overlay frames: run what is posted.
void fgrelay_run(void);
// p is going (appthreads_stop): its posted calls complete with PIN_E_ACCES.
void fgrelay_owner_gone(struct prog *p);
void fgrelay_owner_dropped(struct prog *p);   // its context was dropped: free what it posted
unsigned fgrelay_pending(void);
// Platform (fgrelay.c in the kernel, the host test's fakes): run fn as owner.
int64_t fgrelay_as(struct prog *owner, fgrelay_fn fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
#endif
