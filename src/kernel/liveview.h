// liveview.h - a game's last picture, kept by the kernel: the full-size
// frame of the game frozen in memory (the dashboard's morph shows it as a
// display plane, hvs.c) and the 960x540 still stored beside every snapshot
// (still.h), which the shell reads to show where a suspended game will
// resume. docs/live-view.md. GPL-2.0-or-later. Agent D.
//
// Who calls what:
//   loader.c    liveview_capture()        at every freeze, the game's planes still on screen
//   suspend.c   liveview_still_write()    a snapshot reached the card
//               liveview_still_delete()   a snapshot goes (quit, ended, damaged, replaced)
//   launch_cover.c liveview_cover()       resume: the last picture until the first new frame
//   abi.c       the PLV1 side table (pin_live_view.h)
#ifndef LIVEVIEW_H
#define LIVEVIEW_H
#include <stdint.h>
#include <stddef.h>
#include "pin_live_view.h"

#define LIVEVIEW_FRAME_W 1920
#define LIVEVIEW_FRAME_H 1080

// The game `key` (suspend_key()) has just frozen. owns_display: its own
// planes are what the screen shows (not its launch cover, not nothing).
// Copies them to the kernel's frame and makes the still. Without a picture
// of its own (video-only planes, or frozen behind its launch cover) what is
// held of the same game stays; another game's is dropped.
void liveview_capture(const char *key, int owns_display);
// The same for a game that ran under the dashboard (liverun.c): its planes
// were never the main planes, so they are given (as appplane_build() laid
// them out for the whole screen). count 0 = it showed nothing of its own:
// no picture is held then (the one from before it went under the dashboard
// is an older moment).
struct app_plane_hw;
void liveview_capture_planes(const char *key, const struct app_plane_hw *planes, int count);

// Write the still taken at the last freeze of `key` beside its snapshot
// (temporary file, then rename: a power cut leaves the old one or none).
// 0 written; -1 none to write or the write failed (any older still of the
// game is removed then: a stale picture would lie about where it resumes).
int  liveview_still_write(const char *key);

// The snapshot of `key` is gone: remove its still (and what is held in memory).
void liveview_still_delete(const char *key);

// 1 if a still of `key` can be read (memory or card).
int  liveview_still_exists(const char *key);

// PLV1 still_info / still_read: 0, PIN_E_NOENT, PIN_E_NOSPC (out says what
// is needed), PIN_E_IO (damaged: the file is removed). xrgb may be 0 with
// cap 0 to ask for the size only.
int  liveview_still_read(const char *key, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out);

// The screenshot kept as card art for `key` (artcache.h), as still_read.
int  liveview_art_read(const char *key, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out);

// What to show full screen while `key` resumes: the frame in memory if it
// is that game's, else its still from the card (loaded now). 1 and the
// buffer (XRGB8888, w * 4 bytes per row, below 1 GB, cleaned to DRAM), or 0.
int  liveview_cover(const char *key, const void **px, unsigned *w, unsigned *h);

// The full-size frame of `key` if it is the one held (the view plane's
// source), else 0.
const void *liveview_frame(const char *key, unsigned *w, unsigned *h);

// The key whose frame is held, or "" (PLV1 info).
const char *liveview_key(void);
#endif
