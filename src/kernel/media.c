// media.c - the OS media session, see media.h and docs/media-session.md.
// Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "media.h"
#include "os_settings.h"

// Programs on the worker cores (background players, bgsched.c) and the
// foreground (the dashboard's media card, pad keys) use the session at once:
// one lock around every entry. Internal callers use the _l bodies.
// The kernel masks IRQs while it is held (media_irq_save in abi.c); the host
// tests' default does nothing.
__attribute__((weak)) uint64_t media_irq_save(void) { return 0; }
__attribute__((weak)) void media_irq_restore(uint64_t f) { (void)f; }
static uint32_t media_flag;
static uint64_t media_lock(void)
{
    uint64_t f = media_irq_save();
    while (__atomic_exchange_n(&media_flag, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&media_flag, __ATOMIC_RELAXED)) { }
    return f;
}
static void media_unlock(uint64_t f)
{
    __atomic_store_n(&media_flag, 0, __ATOMIC_RELEASE);
    media_irq_restore(f);
}
static int media_end_l(const void *owner);
static int media_send_l(const char *from_app, int trusted, uint32_t source, uint32_t cmd, int64_t arg,
                        const void *data, uint32_t len);

struct session {
    const void *owner;                  // 0 = free
    char app[72];
    uint32_t state, caps;
    char title[128], artist[64], album[64];
    uint64_t duration_ms, position_ms, at_us;   // position as of at_us
    uint32_t queue_pos, queue_len;
    uint32_t *art;                      // malloc'd
    uint32_t art_w, art_h, art_serial;
    uint64_t play_seq, upd_seq;         // when it last started playing / was updated
};

struct cmdq {
    struct pin_media_cmd c;
    uint8_t data[PIN_MEDIA_DATA_MAX];
};

struct inbox {
    const void *resident;               // pinned until this live resident exits
    char app[72];                       // "" = free
    struct cmdq q[MEDIA_QUEUE];
    int head, n;
    uint64_t used_seq;
};

static struct session S[MEDIA_SESSIONS];
static struct inbox I[MEDIA_INBOXES];
static uint64_t seq;
static uint32_t serial_ctr, art_ctr;

static void copy_str(char *d, size_t cap, const char *s)
{
    size_t n = strnlen(s, cap - 1);
    // never end inside a UTF-8 sequence
    if (n == cap - 1)                                     // s[n] is the first byte left out
        while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    memcpy(d, s, n);
    d[n] = 0;
}

// One stored level for all session owners. Mute is temporary. Keeping
// this outside struct session makes handovers and new tracks transparent.
static int media_muted;
int media_volume(void)
{
    return __atomic_load_n(&media_muted, __ATOMIC_ACQUIRE) ? 0 : os_settings_media_volume();
}

static void changed(void) { if (++serial_ctr == 0) serial_ctr = 1; }

static void media_reset_l(void)
{
    for (int i = 0; i < MEDIA_SESSIONS; i++) free(S[i].art);
    memset(S, 0, sizeof S);
    memset(I, 0, sizeof I);
    seq = 0;
    serial_ctr = art_ctr = 0;
}

static struct session *active(void)
{
    struct session *best = 0;
    for (int i = 0; i < MEDIA_SESSIONS; i++) {           // the one that started playing last ...
        struct session *s = &S[i];
        if (s->owner && s->state == PIN_MEDIA_PLAYING && (!best || s->play_seq > best->play_seq)) best = s;
    }
    if (best) return best;
    for (int i = 0; i < MEDIA_SESSIONS; i++) {           // ... else the newest
        struct session *s = &S[i];
        if (s->owner && (!best || s->upd_seq > best->upd_seq)) best = s;
    }
    return best;
}

static struct session *of_owner(const void *owner)
{
    for (int i = 0; i < MEDIA_SESSIONS; i++) if (S[i].owner == owner) return &S[i];
    return 0;
}

static struct session *of_app(const char *app)
{
    struct session *best = 0;
    for (int i = 0; i < MEDIA_SESSIONS; i++)
        if (S[i].owner && !strcmp(S[i].app, app) && (!best || S[i].upd_seq > best->upd_seq)) best = &S[i];
    return best;
}

static struct inbox *inbox_of(const char *app, int create)
{
    for (int i = 0; i < MEDIA_INBOXES; i++) if (I[i].app[0] && !strcmp(I[i].app, app)) { I[i].used_seq = ++seq; return &I[i]; }
    if (!create || !app[0]) return 0;
    struct inbox *b = 0;
    for (int i = 0; i < MEDIA_INBOXES; i++) if (!I[i].app[0]) { b = &I[i]; break; }
    if (!b) {                                             // reuse the least recently used one without a session
        for (int i = 0; i < MEDIA_INBOXES; i++)
            if (!I[i].resident && !I[i].n && !of_app(I[i].app) && (!b || I[i].used_seq < b->used_seq)) b = &I[i];
        if (!b) return 0;
    }
    memset(b, 0, sizeof *b);
    copy_str(b->app, sizeof b->app, app);
    b->used_seq = ++seq;
    return b;
}

static int media_resident_register_l(const void *owner, const char *app)
{
    if (!owner || !app || !app[0] || strlen(app) >= sizeof I[0].app) return PIN_E_INVAL;
    struct inbox *b = inbox_of(app, 1);
    if (!b) return PIN_E_NOMEM;
    if (b->resident && b->resident != owner) return PIN_E_BUSY;
    b->resident = owner;
    return 0;
}

static int push(struct inbox *b, uint32_t source, uint32_t cmd, int64_t arg, const void *data, uint32_t len)
{
    // a newer SEEK replaces a queued one; a repeated toggle is kept (two = none)
    if (cmd == PIN_MEDIA_CMD_SEEK)
        for (int k = 0; k < b->n; k++) {
            struct cmdq *q = &b->q[(b->head + k) % MEDIA_QUEUE];
            if (q->c.cmd == cmd) { q->c.arg = arg; q->c.source = source; return 0; }
        }
    if (b->n >= MEDIA_QUEUE) return PIN_E_AGAIN;
    struct cmdq *q = &b->q[(b->head + b->n) % MEDIA_QUEUE];
    memset(&q->c, 0, sizeof q->c);
    q->c.cmd = cmd;
    q->c.arg = arg;
    q->c.source = source;
    q->c.len = len;
    if (len) memcpy(q->data, data, len);
    b->n++;
    return 0;
}

static int media_update_l(const void *owner, const char *app, const struct pin_media_info *in, uint64_t now_us)
{
    if (!owner || !app || !in || in->size < sizeof *in) return PIN_E_INVAL;
    if (in->state > PIN_MEDIA_BUFFERING) return PIN_E_INVAL;
    if (in->state == PIN_MEDIA_STOPPED) { media_end_l(owner); return 0; }
    if (in->art && (!in->art_w || !in->art_h || in->art_w > PIN_MEDIA_ART_MAX || in->art_h > PIN_MEDIA_ART_MAX))
        return PIN_E_INVAL;
    struct session *s = of_owner(owner);
    if (!s) {
        for (int i = 0; i < MEDIA_SESSIONS && !s; i++) if (!S[i].owner) s = &S[i];
        if (!s) return PIN_E_NOMEM;
        memset(s, 0, sizeof *s);
        s->owner = owner;
        copy_str(s->app, sizeof s->app, app);
        inbox_of(app, 1);                                 // commands can reach it from now on
    }
    uint32_t *art = 0;
    if (in->art) {
        art = malloc((size_t)in->art_w * in->art_h * 4);
        if (!art) return PIN_E_NOMEM;
        memcpy(art, in->art, (size_t)in->art_w * in->art_h * 4);
    }
    if (in->state == PIN_MEDIA_PLAYING && s->state != PIN_MEDIA_PLAYING) {
        s->play_seq = ++seq;
        for (int i = 0; i < MEDIA_SESSIONS; i++) {        // one player at a time: the others pause
            struct session *o = &S[i];
            if (o == s || !o->owner || o->state != PIN_MEDIA_PLAYING || !strcmp(o->app, s->app)) continue;
            struct inbox *b = inbox_of(o->app, 1);
            if (b) push(b, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_PAUSE, 0, 0, 0);
        }
    }
    s->state = in->state;
    s->caps = in->caps;
    copy_str(s->title, sizeof s->title, in->title);
    copy_str(s->artist, sizeof s->artist, in->artist);
    copy_str(s->album, sizeof s->album, in->album);
    s->duration_ms = in->duration_ms;
    s->position_ms = in->position_ms;
    s->at_us = now_us;
    s->queue_pos = in->queue_pos;
    s->queue_len = in->queue_len;
    // Positions are one-based. With no published queue, trust the app's
    // Next capability (e.g. a radio stream that supports skipping).
    if (s->queue_len && s->queue_pos >= s->queue_len) s->caps &= ~PIN_MEDIA_CAN_NEXT;
    if (art) {
        free(s->art);
        s->art = art;
        s->art_w = in->art_w;
        s->art_h = in->art_h;
        s->art_serial = ++art_ctr;
    } else if (in->flags & PIN_MEDIA_F_ART_CLEAR) {
        free(s->art);
        s->art = 0;
        s->art_w = s->art_h = 0;
        s->art_serial = ++art_ctr;
    }
    s->upd_seq = ++seq;
    changed();
    return 0;
}

static int media_end_l(const void *owner)
{
    struct session *s = owner ? of_owner(owner) : 0;
    if (!s) return PIN_E_NOENT;
    free(s->art);
    memset(s, 0, sizeof *s);
    changed();
    return 0;
}

// audio_filter_ctl.c: a program with a session is a media program (never muffled).
static int media_owner_session_l(const void *owner) { return owner && of_owner(owner) != 0; }

static void media_owner_gone_l(const void *owner)
{
    media_end_l(owner);
    for (int i = 0; i < MEDIA_INBOXES; i++) if (I[i].resident == owner && owner) {
        // Commands addressed to a departed resident must not reach its successor.
        memset(&I[i], 0, sizeof I[i]);
    }
}

static int media_get_l(const char *app, struct pin_media_status *out, uint64_t now_us)
{
    if (!out || out->size < sizeof *out) return PIN_E_INVAL;
    uint32_t *art_out = out->art_out, cap = out->art_cap, size = out->size;
    struct session *s = app ? of_app(app) : active();
    memset(out, 0, sizeof *out);
    out->size = size;
    out->art_out = art_out;
    out->art_cap = cap;
    if (!s) return PIN_E_NOENT;
    out->state = s->state;
    out->caps = s->caps | PIN_MEDIA_CAN_VOLUME;
    out->serial = serial_ctr;
    copy_str(out->app_id, sizeof out->app_id, s->app);
    memcpy(out->title, s->title, sizeof out->title);
    memcpy(out->artist, s->artist, sizeof out->artist);
    memcpy(out->album, s->album, sizeof out->album);
    out->duration_ms = s->duration_ms;
    uint64_t pos = s->position_ms;
    if (s->state == PIN_MEDIA_PLAYING && now_us > s->at_us) pos += (now_us - s->at_us) / 1000;
    if (s->duration_ms && pos > s->duration_ms) pos = s->duration_ms;
    out->position_ms = pos;
    out->volume = media_volume();
    out->queue_pos = s->queue_pos;
    out->queue_len = s->queue_len;
    out->art_serial = s->art_serial;
    out->art_w = s->art_w;
    out->art_h = s->art_h;
    if (s->art && art_out && cap >= s->art_w * s->art_h) memcpy(art_out, s->art, (size_t)s->art_w * s->art_h * 4);
    return 0;
}

static int media_send_l(const char *from_app, int trusted, uint32_t source, uint32_t cmd, int64_t arg,
               const void *data, uint32_t len)
{
    if (len > PIN_MEDIA_DATA_MAX || (len && !data)) return PIN_E_INVAL;
    if (cmd == PIN_MEDIA_CMD_CUSTOM) {                    // to the sender's own app (its other instance)
        if (!from_app || !from_app[0]) return PIN_E_INVAL;
        struct inbox *b = inbox_of(from_app, 0);
        if (!b) return PIN_E_NOENT;
        return push(b, PIN_MEDIA_SRC_APP, cmd, arg, data, len);
    }
    if (cmd < PIN_MEDIA_CMD_PLAY || cmd > PIN_MEDIA_CMD_VOLUME || len) return PIN_E_INVAL;
    struct session *s = active();
    if (!s) return PIN_E_NOENT;
    int own = from_app && !strcmp(from_app, s->app);
    if (!trusted && !own) return PIN_E_ACCES;
    if (cmd == PIN_MEDIA_CMD_NEXT && !(s->caps & PIN_MEDIA_CAN_NEXT)) return PIN_E_NOENT;
    if (cmd == PIN_MEDIA_CMD_VOLUME) {
        os_settings_set_media_volume(arg < 0 ? 0 : arg > 65536 ? 65536 : (int)arg);
        __atomic_store_n(&media_muted, 0, __ATOMIC_RELEASE);
        changed();
        return 0;    // mixer control never goes to an app or depends on its inbox
    }
    if (own && !trusted) source = PIN_MEDIA_SRC_APP;
    struct inbox *b = inbox_of(s->app, 1);
    if (!b) return PIN_E_NOMEM;
    return push(b, source, cmd, arg, 0, 0);
}

static int media_step_volume_l(int32_t delta)
{
    return media_send_l(0, 1, PIN_MEDIA_SRC_KEY, PIN_MEDIA_CMD_VOLUME,
                        (int64_t)os_settings_media_volume() + delta, 0, 0);
}

static int media_owner_status_l(const void *owner, uint32_t *state, uint32_t *caps, int32_t *volume)
{
    struct session *s = owner ? of_owner(owner) : 0;
    if (!s) return PIN_E_NOENT;
    if (state) *state = s->state;
    if (caps) *caps = s->caps | PIN_MEDIA_CAN_VOLUME;
    if (volume) *volume = media_volume();
    return 0;
}

static int media_take_l(const char *app, struct pin_media_cmd *out, void *data, uint32_t cap)
{
    if (!app || !out) return PIN_E_INVAL;
    struct inbox *b = inbox_of(app, 1);
    if (!b) return PIN_E_NOMEM;
    if (!b->n) return 0;
    struct cmdq *q = &b->q[b->head];
    *out = q->c;
    uint32_t n = q->c.len < cap ? q->c.len : cap;
    if (n && data) memcpy(data, q->data, n);
    // out->len stays the whole CUSTOM size: more than cap = it was cut
    b->head = (b->head + 1) % MEDIA_QUEUE;
    b->n--;
    return 1;
}

static uint32_t media_serial_l(void) { return active() ? serial_ctr : 0; }
static const char *media_active_app_l(void) { struct session *s = active(); return s ? s->app : 0; }
static const void *media_active_owner_l(void) { struct session *s = active(); return s ? s->owner : 0; }
static int media_app_buffering_l(const char *app)
{
    struct session *s = app ? of_app(app) : 0;
    return s && s->state == PIN_MEDIA_BUFFERING;
}
static int media_waiting_l(const char *app)
{
    for (int i = 0; i < MEDIA_INBOXES; i++) if (I[i].app[0] && !strcmp(I[i].app, app)) return I[i].n;
    return 0;
}

// ---- the locked entries -------------------------------------------------
void media_reset(void)
{
    uint64_t f = media_lock();
    media_reset_l();
    media_unlock(f);
}
int media_resident_register(const void *owner, const char *app)
{
    uint64_t f = media_lock();
    __typeof__(media_resident_register_l(owner, app)) r = media_resident_register_l(owner, app);
    media_unlock(f);
    return r;
}
int media_update(const void *owner, const char *app, const struct pin_media_info *in, uint64_t now_us)
{
    uint64_t f = media_lock();
    __typeof__(media_update_l(owner, app, in, now_us)) r = media_update_l(owner, app, in, now_us);
    media_unlock(f);
    return r;
}
int media_end(const void *owner)
{
    uint64_t f = media_lock();
    __typeof__(media_end_l(owner)) r = media_end_l(owner);
    media_unlock(f);
    return r;
}
int media_owner_session(const void *owner)
{
    uint64_t f = media_lock();
    __typeof__(media_owner_session_l(owner)) r = media_owner_session_l(owner);
    media_unlock(f);
    return r;
}
void media_owner_gone(const void *owner)
{
    uint64_t f = media_lock();
    media_owner_gone_l(owner);
    media_unlock(f);
}
int media_get(const char *app, struct pin_media_status *out, uint64_t now_us)
{
    uint64_t f = media_lock();
    __typeof__(media_get_l(app, out, now_us)) r = media_get_l(app, out, now_us);
    media_unlock(f);
    return r;
}
int media_send(const char *from_app, int trusted, uint32_t source, uint32_t cmd, int64_t arg,
               const void *data, uint32_t len)
{
    uint64_t f = media_lock();
    __typeof__(media_send_l(from_app, trusted, source, cmd, arg, data, len)) r = media_send_l(from_app, trusted, source, cmd, arg, data, len);
    media_unlock(f);
    return r;
}
int media_step_volume(int32_t delta)
{
    uint64_t f = media_lock();
    __typeof__(media_step_volume_l(delta)) r = media_step_volume_l(delta);
    media_unlock(f);
    return r;
}
int media_owner_status(const void *owner, uint32_t *state, uint32_t *caps, int32_t *volume)
{
    uint64_t f = media_lock();
    __typeof__(media_owner_status_l(owner, state, caps, volume)) r = media_owner_status_l(owner, state, caps, volume);
    media_unlock(f);
    return r;
}
void media_set_level(int gain, int muted)
{
    uint64_t f = media_lock();
    os_settings_set_media_volume(gain);
    __atomic_store_n(&media_muted, !!muted, __ATOMIC_RELEASE);
    changed();
    media_unlock(f);
}
int media_is_muted(void) { return __atomic_load_n(&media_muted, __ATOMIC_ACQUIRE); }
int media_take(const char *app, struct pin_media_cmd *out, void *data, uint32_t cap)
{
    uint64_t f = media_lock();
    __typeof__(media_take_l(app, out, data, cap)) r = media_take_l(app, out, data, cap);
    media_unlock(f);
    return r;
}
uint32_t media_serial(void)
{
    uint64_t f = media_lock();
    __typeof__(media_serial_l()) r = media_serial_l();
    media_unlock(f);
    return r;
}
const char *media_active_app(void)
{
    uint64_t f = media_lock();
    __typeof__(media_active_app_l()) r = media_active_app_l();
    media_unlock(f);
    return r;
}
const void *media_active_owner(void)
{
    uint64_t f = media_lock();
    const void *r = media_active_owner_l();
    media_unlock(f);
    return r;
}
int media_app_buffering(const char *app)
{
    uint64_t f = media_lock();
    __typeof__(media_app_buffering_l(app)) r = media_app_buffering_l(app);
    media_unlock(f);
    return r;
}
int media_waiting(const char *app)
{
    uint64_t f = media_lock();
    __typeof__(media_waiting_l(app)) r = media_waiting_l(app);
    media_unlock(f);
    return r;
}
