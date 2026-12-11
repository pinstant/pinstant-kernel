// view.h - the browser remote viewer (agent H): GET /view is the page,
// GET /v1/view a WebSocket carrying JPEG frames of the composited screen
// out and keyboard / mouse / pad input in. remote.c owns the connection
// (auth, WebSocket framing, TCP); this file does capture, encoding, the
// CPU budget and the input messages. GPL-2.0-or-later.
#ifndef VIEW_H
#define VIEW_H
#include <stdint.h>

// The page (static, no secrets: the token is typed or pasted into it).
const char *view_page(uint32_t *len);

int  view_open(void);                    // 0 = ok, -1 = another viewer is on
void view_close(void);                   // connection gone: release its input
// One text message from the authenticated client (see view.c "Protocol").
void view_msg(const char *m, uint32_t n);
// From remote_poll: collects core 3's frame, and is the fallback worker
// (a token bucket) when nobody presents with spare time. 1 = work to do.
int  view_work(void);
// Foreground idle/ABI pause point: bounded capture fallback, never under FS/NET.
void view_foreground(void);
// Explicit stale diagnostic snapshot of owned RGB (<=1280x720x4); caller frees.
int view_snapshot_copy(uint8_t **out, unsigned *w, unsigned *h, uint32_t *age_ms);
// From bgsched_present, before the front program's flip: `headroom_us` to
// the next vblank (0 = unknown). Works on the frame until 2 ms before it.
void view_present(uint32_t headroom_us);
// A finished JPEG to send: 1 and the bytes, else 0. view_sent() once its
// bytes are queued to TCP (the buffer is reused after that).
int  view_frame(const uint8_t **p, uint32_t *n);
void view_sent(void);
int  view_busy(void);                    // remote_busy: work pending now
// "ok <w> <h> ..." greeting after auth (the screen and stream sizes)
int  view_hello(char *out, int cap);

// remote.c, for the viewer's input (the same queues as /v1/input)
void remote_view_key(int usage, int mods, int down);
void remote_view_release(void);

void view_input_reset(void); // foreground-only virtual-pad cache reset
#endif
