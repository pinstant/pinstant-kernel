#include "subsystem_guard.h"
// vinput.c - virtual input devices (docs/virtual-input.md). GPL-2.0-or-later.
//
// A privileged program (permission "input.inject") or the remote tools create
// a virtual keyboard, mouse or gamepad and push events into it. They enter the
// input stack where USB devices do:
//   keyboards -> the merged boot report in usbhid.c (usbhid_inject),
//   pads      -> a slot in gamepad.c (gamepad_attach_virtual / _set_state),
//   mice      -> the front program's event queue (PIN_EV_MOUSE_*),
// so evq, held keys, Home / Guide, button hints and the screensaver treat them
// like real devices. Key codes are never logged.
//
// The top half is pure (test/vinput_host); the kernel half is below.

#include "vinput.h"
#include <string.h>

#ifndef VINPUT_HOST
static void kernel_registry(struct vin_dev *d);
#define VIN_NOTIFY(d) kernel_registry(d)
#else
#define VIN_NOTIFY(d) ((void)0)
#endif
static int abs32(int v) { return v < 0 ? -v : v; }

void vin_init(struct vin *v, const struct vin_sink *s)
{
    memset(v, 0, sizeof *v);
    v->sink = *s;
}

int vin_count(const struct vin *v)
{
    int n = 0;
    for (int i = 0; i < VIN_MAX; i++) n += v->dev[i].used;
    return n;
}

static struct vin_dev *dev_of(struct vin *v, uintptr_t owner, int h)
{
    int i = (h & 0xFF) - 1;
    if (h <= 0 || i < 0 || i >= VIN_MAX) return 0;
    struct vin_dev *d = &v->dev[i];
    if (!d->used || d->gen != (uint16_t)(h >> 8) || d->owner != owner) return 0;
    return d;
}

void vin_kbd_merge(const struct vin *v, uint8_t out[8])
{
    memset(out, 0, 8);
    int n = 2;
    for (int i = 0; i < VIN_MAX; i++) {
        const struct vin_dev *d = &v->dev[i];
        if (!d->used || d->type != VIN_KEYBOARD) continue;
        out[0] |= d->rep[0];
        for (int k = 2; k < 8; k++) {
            uint8_t u = d->rep[k];
            if (!u) continue;
            int dup = 0;
            for (int j = 2; j < n; j++) if (out[j] == u) dup = 1;
            if (!dup && n < 8) out[n++] = u;
        }
    }
}

static void kbd_out(struct vin *v)
{
    uint8_t r[8];
    vin_kbd_merge(v, r);
    if (v->sink.kbd_report) v->sink.kbd_report(r);
}

int vin_create(struct vin *v, uintptr_t owner, int type, int pad_kind, int player, const char *name, uint64_t now_us)
{
    if (type < VIN_KEYBOARD || type > VIN_PAD || !owner) return -1;
    for (int i = 0; i < VIN_MAX; i++) if (v->revoked[i] == owner) return -3;
    int mine = 0, free_i = -1;
    for (int i = 0; i < VIN_MAX; i++) {
        if (v->dev[i].used) mine += v->dev[i].owner == owner;
        else if (free_i < 0) free_i = i;
    }
    if (mine >= VIN_PER_OWNER || free_i < 0) return -2;
    int slot = -1;
    if (type == VIN_PAD) {
        if (player < -1 || player > 7) return -1;
        slot = v->sink.pad_attach ? v->sink.pad_attach(pad_kind, player) : -1;
        if (slot < 0) return -2;
    }
    struct vin_dev *d = &v->dev[free_i];
    uint16_t gen = (uint16_t)(d->gen + 1);
    if (!gen) gen = 1;
    memset(d, 0, sizeof *d);
    d->used = 1;
    d->gen = gen;
    d->owner = owner;
    d->type = type;
    d->pad_kind = pad_kind;
    d->slot = slot;
    d->tokens_x1000 = VIN_BURST * 1000u;
    d->last_refill_us = d->last_event_us = now_us;
    for (int i = 0; name && name[i] && i < VIN_NAME - 1; i++) d->name[i] = name[i];
    VIN_NOTIFY(d);
    return (int)((uint32_t)gen << 8 | (uint32_t)(free_i + 1));
}

// Token bucket: may one more event go through?
static int take_token(struct vin_dev *d, uint64_t now_us)
{
    if (now_us > d->last_refill_us) {
        uint64_t add = (now_us - d->last_refill_us) * VIN_RATE / 1000;   // milli-events
        uint64_t t = d->tokens_x1000 + add;
        d->tokens_x1000 = t > VIN_BURST * 1000u ? VIN_BURST * 1000u : (uint32_t)t;
        d->last_refill_us = now_us;
    }
    if (d->tokens_x1000 < 1000) return 0;
    d->tokens_x1000 -= 1000;
    return 1;
}

static void kbd_key(struct vin_dev *d, int usage, int down)
{
    if (usage >= 0xE0 && usage <= 0xE7) {
        uint8_t bit = (uint8_t)(1u << (usage - 0xE0));
        if (down) d->rep[0] |= bit; else d->rep[0] &= (uint8_t)~bit;
        return;
    }
    if (usage < 4 || usage > 0xFF) return;
    int have = -1, free_k = -1;
    for (int k = 2; k < 8; k++) { if (d->rep[k] == usage) have = k; if (!d->rep[k] && free_k < 0) free_k = k; }
    if (down && have < 0 && free_k >= 0) d->rep[free_k] = (uint8_t)usage;   // 6-key rollover: a 7th is dropped
    if (!down && have >= 0) d->rep[have] = 0;
}

static int held_of(const struct vin_dev *d)
{
    if (d->type == VIN_KEYBOARD) { for (int k = 0; k < 8; k++) if (d->rep[k]) return 1; return 0; }
    if (d->type == VIN_PAD) {
        if (d->buttons) return 1;
        for (int a = 0; a < VIN_PAD_AXES; a++) if (d->axis[a]) return 1;
    }
    return d->held;                               // mice: buttons
}

int vin_push(struct vin *v, uintptr_t owner, int h, const struct vin_ev *ev, int n, uint64_t now_us)
{
    struct vin_dev *d = dev_of(v, owner, h);
    if (!d || n < 0 || (n && !ev)) return -1;
    int applied = 0, kchanged = 0, pchanged = 0, used = 0;
    uint32_t ob = d->buttons;
    int16_t oax[VIN_PAD_AXES];
    memcpy(oax, d->axis, sizeof oax);
    for (int i = 0; i < n; i++) {
        const struct vin_ev *e = &ev[i];
        if (!take_token(d, now_us)) { d->drops++; v->drops_total++; continue; }
        applied++;
        switch (e->type) {
        case VEV_KEY:
            if (d->type != VIN_KEYBOARD) break;
            kbd_key(d, e->code, e->value != 0);
            kchanged = 1;
            if (e->value) used = 1;
            break;
        case VEV_MOUSE_MOVE: case VEV_MOUSE_BUTTON: case VEV_MOUSE_WHEEL:
            if (d->type != VIN_MOUSE) break;
            if (e->type == VEV_MOUSE_BUTTON) {
                if (e->code > 7) break;
                if (e->value) d->held |= 1 << e->code; else d->held &= ~(1 << e->code);
            }
            if(e->type==VEV_MOUSE_MOVE){d->mouse_x+=e->value;d->mouse_y+=e->value2;}
            if(e->type==VEV_MOUSE_WHEEL)d->mouse_wheel+=e->value;
            if (v->sink.mouse) v->sink.mouse(e->type, e->code, e->value, e->value2);
            break;
        case VEV_PAD_BUTTON:
            if (d->type != VIN_PAD || e->code >= 32) break;
            if (e->value) d->buttons |= 1u << e->code; else d->buttons &= ~(1u << e->code);
            pchanged = 1;
            break;
        case VEV_PAD_AXIS: {
            if (d->type != VIN_PAD || e->code >= VIN_PAD_AXES) break;
            int val = e->value;
            int lo = e->code >= 4 ? 0 : -32768;         // triggers 0..32767
            if (val < lo) val = lo;
            if (val > 32767) val = 32767;
            d->axis[e->code] = (int16_t)val;
            pchanged = 1;
            break;
        }
        default: break;
        }
        VIN_NOTIFY(d);
    }
    if (applied) d->last_event_us = now_us;
    if (kchanged) kbd_out(v);
    if (pchanged) {
        if (d->buttons & ~ob) used = 1;
        for (int a = 0; a < VIN_PAD_AXES; a++)
            if (abs32(d->axis[a]) > 16000 && abs32(oax[a]) <= 16000) used = 1;   // past the deadzone, like usbhid.c
        if (v->sink.pad_set) v->sink.pad_set(d->slot, d->buttons, d->axis);
    }
    if (used && v->sink.note_used) v->sink.note_used(d->type == VIN_PAD, d->type == VIN_PAD ? d->pad_kind : 0);
    d->held = d->type == VIN_MOUSE ? d->held : held_of(d);
    VIN_NOTIFY(d);
    return applied;
}

static void release_dev(struct vin *v, struct vin_dev *d)
{
    if (d->type == VIN_KEYBOARD) {
        int any = 0;
        for (int k = 0; k < 8; k++) any |= d->rep[k];
        memset(d->rep, 0, sizeof d->rep);
        if (any) kbd_out(v);
    } else if (d->type == VIN_PAD) {
        int any = d->buttons != 0;
        for (int a = 0; a < VIN_PAD_AXES; a++) any |= d->axis[a] != 0;
        d->buttons = 0;
        memset(d->axis, 0, sizeof d->axis);
        if (any && v->sink.pad_set) v->sink.pad_set(d->slot, 0, d->axis);
    } else if (d->type == VIN_MOUSE) {
        for (int b = 0; b < 8; b++)
            if (d->held & (1 << b) && v->sink.mouse) v->sink.mouse(VEV_MOUSE_BUTTON, b, 0, 0);
    }
    d->held = 0;
    VIN_NOTIFY(d);
}

static void destroy_dev(struct vin *v, struct vin_dev *d)
{
    release_dev(v, d);
    if (d->type == VIN_PAD && v->sink.pad_detach) v->sink.pad_detach(d->slot);
    uint16_t gen = d->gen;
    d->used=0;VIN_NOTIFY(d);
    memset(d, 0, sizeof *d);
    d->gen = gen;                                   // handles of the old device stay invalid
}

int vin_release(struct vin *v, uintptr_t owner, int h)
{
    struct vin_dev *d = dev_of(v, owner, h);
    if (!d) return -1;
    release_dev(v, d);
    return 0;
}

int vin_destroy(struct vin *v, uintptr_t owner, int h)
{
    struct vin_dev *d = dev_of(v, owner, h);
    if (!d) return -1;
    destroy_dev(v, d);
    return 0;
}

void vin_owner_gone(struct vin *v, uintptr_t owner)
{
    for (int i = 0; i < VIN_MAX; i++)
        if (v->dev[i].used && v->dev[i].owner == owner) destroy_dev(v, &v->dev[i]);
    for (int i = 0; i < VIN_MAX; i++) if (v->revoked[i] == owner) v->revoked[i] = 0;
}

int vin_revoke_all(struct vin *v)
{
    int n = 0;
    for (int i = 0; i < VIN_MAX; i++) {
        struct vin_dev *d = &v->dev[i];
        if (!d->used) continue;
        uintptr_t o = d->owner;
        int known = 0, free_r = -1;
        for (int r = 0; r < VIN_MAX; r++) { if (v->revoked[r] == o) known = 1; if (!v->revoked[r] && free_r < 0) free_r = r; }
        if (!known && free_r >= 0) v->revoked[free_r] = o;
        destroy_dev(v, d);
        n++;
    }
    return n;
}

#define REMOTE_RELEASE_US (15ull * 1000000)
#define REMOTE_DESTROY_US (60ull * 1000000)

void vin_idle(struct vin *v, uint64_t now_us)
{
    for (int i = 0; i < VIN_MAX; i++) {
        struct vin_dev *d = &v->dev[i];
        if (!d->used || d->owner != VIN_OWNER_REMOTE || now_us < d->last_event_us) continue;
        uint64_t idle = now_us - d->last_event_us;
        if (idle >= REMOTE_DESTROY_US) destroy_dev(v, d);
        else if (idle >= REMOTE_RELEASE_US && d->held) release_dev(v, d);
    }
}

// ============================================================ kernel ===
#ifndef VINPUT_HOST
#include "loader.h"
#include "loader_int.h"
extern void osk_ov_tick(const void *front) __attribute__((weak));          // osk_ov.c, the OS keyboard
extern int  osk_ov_mouse_button(int code, int down) __attribute__((weak));
#include "kernel.h"
#include "usbhid.h"
#include "gamepad.h"
#include "pin_abi.h"
#include "storage_int.h"
#include "pointer.h"
#include "inputdev.h"
#include <stdio.h>

#ifndef PIN_PERM_INPUT_INJECT
#define PIN_PERM_INPUT_INJECT (1ull << 5)     /* "input.inject" (docs/virtual-input-abi.patch) */
#endif
#ifndef PIN_EV_MOUSE_WHEEL
#define PIN_EV_MOUSE_WHEEL 7
#endif

static uint64_t time_us(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
void input_note_used(int dev, int pad_kind);                 // usbhid.c (flagged hook, agent F)
void abi_event_push_ex(struct prog *p, int type, int code, int value, int value2, int device);   // abi.c (flagged hook, agent F)

static struct vin V;
static int ready;
static uint32_t virtual_id[VIN_MAX];
static int64_t virtual_motion[VIN_MAX][3];
static void kernel_registry(struct vin_dev *d)
{
    int slot=(int)(d-V.dev);if(slot<0||slot>=VIN_MAX)return;
    char stable_key[64];snprintf(stable_key,sizeof stable_key,"virtual:%d:%u",slot,d->gen);
    virtual_id[slot]=inputdev_lookup(stable_key);
    if(!d->used){inputdev_disconnect(virtual_id[slot]);virtual_id[slot]=0;memset(virtual_motion[slot],0,sizeof virtual_motion[slot]);return;}
    if(!virtual_id[slot]){
        char key[64],name[64];snprintf(key,sizeof key,"virtual:%d:%u",slot,d->gen);
        snprintf(name,sizeof name,"%s (%s)",d->name[0]?d->name:"Virtual input",d->owner==VIN_OWNER_REMOTE?"remote tools":((struct prog *)d->owner)->id);
        if(d->type==VIN_PAD)virtual_id[slot]=inputdev_pad_bind(d->slot,key,IDEV_VIRTUAL,0,0,name);
        else virtual_id[slot]=inputdev_connect(key,d->type,IDEV_VIRTUAL,slot,0,0,name,1);
    }
    if(d->type==VIN_PAD)inputdev_pad(d->slot,d->buttons,d->axis,d->pad_kind,IDEV_VIRTUAL);
    else if(d->type==VIN_KEYBOARD)inputdev_keyboard(virtual_id[slot],d->rep);
    else if(d->type==VIN_MOUSE){inputdev_mouse(virtual_id[slot],d->mouse_x-virtual_motion[slot][0],d->mouse_y-virtual_motion[slot][1],d->mouse_wheel-virtual_motion[slot][2],(uint32_t)d->held);
        virtual_motion[slot][0]=d->mouse_x;virtual_motion[slot][1]=d->mouse_y;virtual_motion[slot][2]=d->mouse_wheel;}
}
int vinput_device_disconnect(uint32_t id)
{
    USB_GUARD;for(int i=0;i<VIN_MAX;i++)if(V.dev[i].used){char key[64];snprintf(key,sizeof key,"virtual:%d:%u",i,V.dev[i].gen);if(inputdev_lookup(key)==id){destroy_dev(&V,V.dev+i);return 0;}}return -1;
}


// Mouse events wait here for the front program's next pause point.
#define MQ 64
static struct { uint16_t type, code; int32_t value, value2; } mq[MQ];
static int mq_n;

static void k_kbd(const uint8_t rep[8]) { usbhid_inject(rep); }
#if USE_PADS
static int k_pad_attach(int kind, int want) { return gamepad_attach_virtual(kind, want); }
static int k_pad_set(int slot, uint32_t b, const int16_t ax[VIN_PAD_AXES]) { return gamepad_set_state(slot, b, ax); }
static void k_pad_detach(int slot) { gamepad_detach(slot); }
#else
static int k_pad_attach(int kind, int want) { (void)kind; (void)want; return -1; }
static int k_pad_set(int slot, uint32_t b, const int16_t ax[VIN_PAD_AXES]) { (void)slot; (void)b; (void)ax; return -1; }
static void k_pad_detach(int slot) { (void)slot; }
#endif
static void k_mouse(int type, int code, int value, int value2)
{
    pointer_mouse(type, code, value, value2);       // the OS pointer follows every mouse
    if (type == VEV_MOUSE_MOVE && mq_n && mq[mq_n - 1].type == VEV_MOUSE_MOVE) {   // coalesce moves
        mq[mq_n - 1].value += value; mq[mq_n - 1].value2 += value2;
        return;
    }
    if (mq_n >= MQ) return;
    mq[mq_n].type = (uint16_t)type; mq[mq_n].code = (uint16_t)code;
    mq[mq_n].value = value; mq[mq_n].value2 = value2;
    mq_n++;
}
static void k_note(int dev, int kind) { input_note_used(dev, kind); }

void vinput_init(void)
{
    USB_GUARD;
    static const struct vin_sink s = { k_kbd, k_pad_attach, k_pad_set, k_pad_detach, k_mouse, k_note };
    vin_init(&V, &s);
    ready = 1;
}

static void ensure(void) { if (!ready) vinput_init(); }

// Real mice (usbhid.c): same queue and delivery as virtual mice. Agent G hook.
void vinput_hw_mouse(int type, int code, int value, int value2) {
    USB_GUARD; ensure(); k_mouse(type, code, value, value2); }

void vinput_frame(struct prog *front)
{
    USB_GUARD;
    if (!ready) return;
    static uint64_t last_idle, last_drop_log;
    static uint32_t drops_logged;
    uint64_t now = time_us();
    if (now - last_idle > 250000) { last_idle = now; vin_idle(&V, now); }
    pointer_tick(front);
    if (osk_ov_tick) osk_ov_tick(front);                    // the OS keyboard: input, painting
    if (V.drops_total != drops_logged && now - last_drop_log > 1000000) {
        st_log("vinput: rate limit dropped %u events", (unsigned)(V.drops_total - drops_logged));
        drops_logged = V.drops_total;
        last_drop_log = now;
    }
    if (!mq_n) return;
    for (int i = 0; i < mq_n; i++)                          // clicks on the OS keyboard are its own
        if (mq[i].type == VEV_MOUSE_BUTTON && osk_ov_mouse_button && osk_ov_mouse_button(mq[i].code, mq[i].value)) mq[i].type = 0;
    if (front && front->app_type == PIN_APP_SHELL && !loader_overlay_active()) {
        // Games consume the assigned-P1 registry route; shell/pointer stays global.
        static const int ty[] = { 0, 0, PIN_EV_MOUSE_MOVE, PIN_EV_MOUSE_BUTTON, PIN_EV_MOUSE_WHEEL };
        for (int i = 0; i < mq_n; i++)
            if (mq[i].type) abi_event_push_ex(front, ty[mq[i].type], mq[i].code, mq[i].value, mq[i].value2, 0x80);
    }
    mq_n = 0;
}

void vinput_owner_gone(struct prog *p)
{
    USB_GUARD;
    if (!ready || !p) return;
    int had = 0;
    for (int i = 0; i < VIN_MAX; i++) had += V.dev[i].used && V.dev[i].owner == (uintptr_t)p;
    vin_owner_gone(&V, (uintptr_t)p);
    if (had) st_log("vinput: %s ended, %d virtual device(s) released and removed", p->id, had);
}

// ---- remote tools ----
static int remote_kbd = 0, remote_pad = 0, remote_pad_kind = 0, remote_mouse = 0;

static int find_remote(int h) { return dev_of(&V, VIN_OWNER_REMOTE, h) != 0; }

int vinput_remote_kbd(const uint8_t rep[8])
{
    USB_GUARD;
    ensure();
    if (!find_remote(remote_kbd)) {
        int z = 1;
        for (int k = 0; k < 8; k++) if (rep[k]) z = 0;
        if (z) return 0;                                    // nothing to hold, nothing to create
        remote_kbd = vin_create(&V, VIN_OWNER_REMOTE, VIN_KEYBOARD, 0, -1, "pinctl keyboard", time_us());
        if (remote_kbd < 0) { remote_kbd = 0; return -1; }
        st_log("vinput: remote keyboard created");
    }
    // Whole report: express it as key events so the rules stay in one place.
    struct vin_dev *d = dev_of(&V, VIN_OWNER_REMOTE, remote_kbd);
    struct vin_ev ev[16];
    int n = 0;
    for (int b = 0; b < 8; b++) {
        int was = (d->rep[0] >> b) & 1, now = (rep[0] >> b) & 1;
        if (was != now) ev[n++] = (struct vin_ev){ VEV_KEY, (uint16_t)(0xE0 + b), now, 0 };
    }
    for (int k = 2; k < 8; k++) {                         // ups first, then downs
        uint8_t u = d->rep[k];
        if (!u) continue;
        int still = 0;
        for (int j = 2; j < 8; j++) if (rep[j] == u) still = 1;
        if (!still && n < 16) ev[n++] = (struct vin_ev){ VEV_KEY, u, 0, 0 };
    }
    for (int k = 2; k < 8; k++) {
        uint8_t u = rep[k];
        if (!u) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (d->rep[j] == u) was = 1;
        if (!was && n < 16) ev[n++] = (struct vin_ev){ VEV_KEY, u, 1, 0 };
    }
    return vin_push(&V, VIN_OWNER_REMOTE, remote_kbd, ev, n, time_us()) < 0 ? -1 : 0;
}

int vinput_remote_pad(int kind, uint32_t buttons, uint32_t mask, int axis, int axis_value)
{
    USB_GUARD;
    ensure();
    if (find_remote(remote_pad) && kind && kind != remote_pad_kind) {   // a different controller: replug
        vin_destroy(&V, VIN_OWNER_REMOTE, remote_pad);
        remote_pad = 0;
    }
    if (!find_remote(remote_pad)) {
        if (!kind) kind = PAD_KIND_XBOXONE;
        remote_pad = vin_create(&V, VIN_OWNER_REMOTE, VIN_PAD, kind, -1, "pinctl pad", time_us());
        if (remote_pad < 0) { remote_pad = 0; return -1; }
        remote_pad_kind = kind;
        st_log("vinput: remote pad created (kind %d)", kind);
    }
    struct vin_dev *d = dev_of(&V, VIN_OWNER_REMOTE, remote_pad);
    struct vin_ev ev[PAD_NBUTTONS + 1];
    int n = 0;
    for (int b = 0; b < PAD_NBUTTONS; b++) {
        if (!(mask & (1u << b))) continue;
        int now = (buttons >> b) & 1;
        if (((d->buttons >> b) & 1) != (uint32_t)now) ev[n++] = (struct vin_ev){ VEV_PAD_BUTTON, (uint16_t)b, now, 0 };
    }
    if (axis >= 0 && axis < VIN_PAD_AXES) ev[n++] = (struct vin_ev){ VEV_PAD_AXIS, (uint16_t)axis, axis_value, 0 };
    if (!n) { d->last_event_us = time_us(); return 0; }
    return vin_push(&V, VIN_OWNER_REMOTE, remote_pad, ev, n, time_us()) < 0 ? -1 : 0;
}

int vinput_remote_mouse(int type, int code, int value, int value2)
{
    USB_GUARD;
    ensure();
    if (type < VEV_MOUSE_MOVE || type > VEV_MOUSE_WHEEL) return -1;
    if (!find_remote(remote_mouse)) {
        remote_mouse = vin_create(&V, VIN_OWNER_REMOTE, VIN_MOUSE, 0, -1, "pinctl mouse", time_us());
        if (remote_mouse < 0) { remote_mouse = 0; return -1; }
        st_log("vinput: remote mouse created");
    }
    struct vin_ev e = { (uint16_t)type, (uint16_t)code, value, value2 };
    return vin_push(&V, VIN_OWNER_REMOTE, remote_mouse, &e, 1, time_us()) < 0 ? -1 : 0;
}

int vinput_remote_release(void)
{
    USB_GUARD;
    ensure();
    vin_owner_gone(&V, VIN_OWNER_REMOTE);
    remote_kbd = remote_pad = remote_mouse = 0;
    uint8_t z[8] = { 0 };
    usbhid_inject(z);
    return 0;
}

int vinput_active(char (*names)[48], int max)
{
    USB_GUARD;
    int n = 0;
    for (int i = 0; i < VIN_MAX && ready; i++) {
        struct vin_dev *d = &V.dev[i];
        if (!d->used) continue;
        if (n < max && names) {
            const char *who = d->owner == VIN_OWNER_REMOTE ? "remote" : ((struct prog *)d->owner)->id;
            size_t a = strlen(d->name), b = strlen(who);
            if (a > 30) a = 30;
            if (b > 14) b = 14;
            memcpy(names[n], d->name, a);
            names[n][a] = ' '; names[n][a + 1] = '(';
            memcpy(names[n] + a + 2, who, b);
            names[n][a + 2 + b] = ')'; names[n][a + 3 + b] = 0;
        }
        n++;
    }
    return n;
}

int vinput_revoke_all(void)
{
    USB_GUARD;
    ensure();
    int n = vin_revoke_all(&V);
    remote_kbd = remote_pad = remote_mouse = 0;
    if (n) st_log("vinput: the player revoked %d virtual device(s)", n);
    return n;
}

// ---- ABI (proposal) ----
struct pin_vdev_desc_ { uint32_t size, type, pad_kind; int32_t player; const char *name; };

// Games never inject, whatever their manifest says (docs/virtual-input.md).
static int allowed(void) { return cur && cur->slot != SLOT_GAME && (cur->perms & PIN_PERM_INPUT_INJECT); }

int vinput_abi_create(const void *desc)
{
    USB_GUARD;
    ensure();
    if (!allowed()) return PIN_E_ACCES;
    const struct pin_vdev_desc_ *d = desc;
    if (!d || d->size < sizeof *d) return PIN_E_INVAL;
    char name[VIN_NAME] = "";
    if (d->name) { size_t i = 0; while (i < VIN_NAME - 1 && d->name[i]) { name[i] = d->name[i]; i++; } name[i] = 0; }
    int h = vin_create(&V, (uintptr_t)cur, (int)d->type, d->pad_kind ? (int)d->pad_kind : PAD_KIND_XBOXONE,
                       d->player, name, time_us());
    if (h == -1) return PIN_E_INVAL;
    if (h < 0) return h == -3 ? PIN_E_ACCES : PIN_E_BUSY;
    st_log("vinput: %s created a virtual device (type %u)", cur->id, (unsigned)d->type);
    return h;
}

int vinput_abi_push(int h, const void *ev, uint32_t n)
{
    USB_GUARD;
    if (!ready || !allowed()) return PIN_E_ACCES;
    if (n > 1024) n = 1024;
    int r = vin_push(&V, (uintptr_t)cur, h, ev, (int)n, time_us());
    return r < 0 ? PIN_E_INVAL : r;
}

int vinput_abi_release(int h)
{
    USB_GUARD;
    if (!ready || !allowed()) return PIN_E_ACCES;
    return vin_release(&V, (uintptr_t)cur, h) < 0 ? PIN_E_INVAL : 0;
}

int vinput_abi_destroy(int h)
{
    USB_GUARD;
    if (!ready || !allowed()) return PIN_E_ACCES;
    return vin_destroy(&V, (uintptr_t)cur, h) < 0 ? PIN_E_INVAL : 0;
}
#endif
