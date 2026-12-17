// media.h - the OS media session ("Now Playing", docs/media-session.md).
// An app registers what it plays; the mini-dash shows the active session's
// card and sends it commands (play, pause, next, seek...), as do media keys.
// Commands wait in a per-app inbox, so an app's background instance (no
// events) takes them in its tick, and the app's UI instance can send its own
// background instance a CUSTOM command ("play this queue").
// No program pointers are dereferenced here: host-testable (test/media).
// Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#ifndef MEDIA_H
#define MEDIA_H

#include <stdint.h>
#include "pin_abi.h"

#define MEDIA_SESSIONS 4
#define MEDIA_INBOXES  10             // up to 8 resident background instances pin theirs, plus 2 for the rest
#define MEDIA_QUEUE    16

void media_reset(void);
// Internal scheduler lifecycle: pin own-app inbox before a resident is ready.
// Released by media_owner_gone; registration failure prevents false readiness.
int media_resident_register(const void *owner, const char *app);

// A program's session (owner = its struct prog, app = its app id).
// -> 0, PIN_E_INVAL (bad size / state / art), PIN_E_NOMEM (no free session or art memory).
int  media_update(const void *owner, const char *app, const struct pin_media_info *in, uint64_t now_us);
int  media_end(const void *owner);                   // 0, PIN_E_NOENT
void media_owner_gone(const void *owner);            // program exit: its session ends
int  media_owner_session(const void *owner);         // 1 = owner has a session now

// The active session (app NULL) or app's own: 0, PIN_E_NOENT (none).
int  media_get(const char *app, struct pin_media_status *out, uint64_t now_us);

// Send a command. from_app: the sending program's app id (NULL = the OS:
// mini-dash, keys). trusted: a shell or the OS. CUSTOM goes to from_app's own
// inbox; the others go to the active session's app.
// -> 0, PIN_E_NOENT (no session / no inbox), PIN_E_ACCES, PIN_E_INVAL, PIN_E_AGAIN (inbox full).
int  media_send(const char *from_app, int trusted, uint32_t source, uint32_t cmd, int64_t arg,
                const void *data, uint32_t len);
// The app's next command: 1 (data copied, up to cap; out->len = the whole data size,
// so len > cap says it was cut), 0 none, PIN_E_NOMEM if all inboxes are retained.
// Also makes the app's inbox exist (so CUSTOM can reach it before it plays anything).
int  media_take(const char *app, struct pin_media_cmd *out, void *data, uint32_t cap);

// For event delivery (abi.c's pump) and the mini-dash:
uint32_t    media_serial(void);                      // 0 = no session; changes on any change
const char *media_active_app(void);                  // NULL = none
const void *media_active_owner(void);                // its program (NULL = none)
int         media_waiting(const char *app);          // commands queued for app
// All registered players share one OS mixer gain (0..65536). Mute is
// temporary. A session only reports metadata, never a volume setting.
int         media_volume(void);
int         media_is_muted(void);
void        media_set_level(int gain, int muted);
int         media_step_volume(int32_t delta);
int         media_owner_status(const void *owner, uint32_t *state, uint32_t *caps, int32_t *volume);
int         media_app_buffering(const char *app);    // resident must keep polling HTTP before its first voice exists

#endif
