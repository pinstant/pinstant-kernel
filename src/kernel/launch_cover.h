// GPL-2.0-or-later. Kernel-owned launch artwork, retained until the first frame.
#ifndef LAUNCH_COVER_H
#define LAUNCH_COVER_H
#include <stdint.h>
struct prog;
void launch_cover_begin(struct prog *,const char *id);
// Agent D: the game is resuming (from memory or the card). Its last frame
// (liveview.h) is the cover when there is one, else the artwork as above.
void launch_cover_resume(struct prog *,const char *id);
void launch_cover_presented(struct prog *,uint64_t before_latch);
int launch_cover_pending(const struct prog *); // its first frame has not latched yet
void launch_cover_abort(struct prog *);
int launch_cover_showing(void); // artwork owns the screen (the performance overlay stays off it)
#endif
