#include "subsystem_guard.h"
// usbmsc_hc.inc - xHCI side of the USB mass-storage driver.
//
// #included by usbhid.c (needs its static xHCI helpers: rings, commands,
// contexts, control transfers, ev_poll) so usbhid.c itself only carries
// three one-line hooks: probe after SET_CONFIGURATION, transfer events, and
// unplug. The bulk-only transport and SCSI live in usbmsc.c.
//
// Written from the xHCI 1.2 spec (4.6.6 Configure Endpoint, 4.6.8 Reset
// Endpoint, 4.6.10 Set TR Dequeue Pointer, 6.2.3 endpoint context) and the
// USB Mass Storage Class Bulk-Only Transport 1.0 spec. GPL-2.0-or-later.

#include "usbmsc.h"

static struct msc_hc {
    int used;                    // device attached
    u32 slot;
    dev_t *dv;
    u32 ifn;
    u32 in_ep, out_ep;           // endpoint addresses (0x81, 0x02 ...)
    u32 in_dci, out_dci;
    u32 in_mps, out_mps, in_burst, out_burst;
    ring_t rin, rout;
    u32 gen;
    // completion of the transfer being waited for
    volatile u32 done, cc, left;
    u64 wait_trb;
    u32 last_cc;                 // completion code of the last bulk transfer (0 = timeout)
    char desc[16];               // "vvvv:pppp"
} mscs[USBMSC_MAX];
static u32 msc_gen;

// Transfer event hook (from ev_process). Returns 1 if it was ours.
static int msc_ev(u32 slot, u32 ep, trb_t *e)
{
    for (int i = 0; i < USBMSC_MAX; i++) {
        struct msc_hc *m = &mscs[i];
        if (!m->used || m->slot != slot || (ep != m->in_dci && ep != m->out_dci)) continue;
        u64 p = (u64)e->d[0] | ((u64)e->d[1] << 32);
        if (p == m->wait_trb) {
            m->cc = e->d[2] >> 24;
            m->left = e->d[2] & 0xffffff;
            m->done = 1;
        }
        return 1;
    }
    return 0;
}

static void msc_ep_ctx(dev_t *dv, u32 dci, int in, u32 mps, u32 burst, ring_t *r)
{
    volatile u32 *e = iep(dv, dci);
    e[0] = 0;
    e[1] = (3u << 1) | ((in ? 6u : 2u) << 3) | ((burst & 0xff) << 8) | ((mps & 0xffff) << 16);
    u64 tr = dma_addr(r->t) | 1;
    e[2] = (u32)tr; e[3] = (u32)(tr >> 32);
    e[4] = 3072;                                     // average TRB length (bulk)
}

// (Re)configure both bulk endpoints with fresh rings (data toggles = 0).
// drop = 1 when they are already configured (reset recovery).
static int msc_cfg_eps(struct msc_hc *m, int drop)
{
    dev_t *dv = m->dv;
    if (ring_init(&m->rin) || ring_init(&m->rout)) return -1;
    clear_in(dv);
    if (drop) ictl(dv)[0] = (1u << m->in_dci) | (1u << m->out_dci);
    ictl(dv)[1] = 1u | (1u << m->in_dci) | (1u << m->out_dci);
    for (int i = 0; i < 4; i++) islot(dv)[i] = oslot(dv)[i];
    u32 ent = (oslot(dv)[0] >> 27) & 0x1f;
    if (m->in_dci > ent) ent = m->in_dci;
    if (m->out_dci > ent) ent = m->out_dci;
    islot(dv)[0] = (islot(dv)[0] & ~(0x1fu << 27)) | (ent << 27);
    islot(dv)[3] = 0;
    msc_ep_ctx(dv, m->in_dci, 1, m->in_mps, m->in_burst, &m->rin);
    msc_ep_ctx(dv, m->out_dci, 0, m->out_mps, m->out_burst, &m->rout);
    return cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
               (TRB_CONFIG_EP << 10) | (dv->slot << 24), 500);
}

// Called by enumerate() after SET_CONFIGURATION with the configuration
// descriptor: set up the first SCSI / bulk-only interface (alt setting 0).
static void msc_probe(dev_t *dv, const u8 *cfg, u32 total, u32 vid, u32 pid)
{
    for (u32 i = 0; i + 2 <= total && cfg[i] >= 2; i += cfg[i]) {
        if (cfg[i + 1] != 4 || cfg[i] < 9 || cfg[i + 3] != 0) continue;
        if (cfg[i + 5] != 8 || cfg[i + 6] != 6 || cfg[i + 7] != 0x50) continue;
        const u8 *ein = 0, *eout = 0;
        u32 bin = 0, bout = 0;
        for (u32 j = i + cfg[i]; j + 2 <= total && cfg[j] >= 2 && cfg[j + 1] != 4; j += cfg[j]) {
            if (cfg[j + 1] == 5 && cfg[j] >= 7 && (cfg[j + 3] & 3) == 2) {
                const u8 *ep = &cfg[j];
                u32 burst = 0;
                u32 k = j + cfg[j];                                     // SS endpoint companion
                if (k + 3 <= total && cfg[k] >= 6 && cfg[k + 1] == 0x30) burst = cfg[k + 2];
                if (ep[2] & 0x80) { if (!ein) { ein = ep; bin = burst; } }
                else if (!eout) { eout = ep; bout = burst; }
            }
        }
        if (!ein || !eout) { dbg_log("msc: interface without bulk in/out"); return; }
        int u = -1;
        for (int k = 0; k < USBMSC_MAX; k++) if (!mscs[k].used) { u = k; break; }
        if (u < 0) { dbg_log("msc: too many mass-storage devices"); return; }
        struct msc_hc *m = &mscs[u];
        m->dv = dv; m->slot = dv->slot; m->ifn = cfg[i + 2];
        m->in_ep = ein[2]; m->out_ep = eout[2];
        m->in_dci = (ein[2] & 0xf) * 2 + 1; m->out_dci = (eout[2] & 0xf) * 2;
        m->in_mps = ein[4] | (ein[5] << 8); m->out_mps = eout[4] | (eout[5] << 8);
        m->in_burst = bin; m->out_burst = bout;
        int r = msc_cfg_eps(m, 0);
        if (r) { dbg_logdec("msc: configure endpoints failed ", r); return; }
        put_hex(m->desc, vid, 4); m->desc[4] = ':'; put_hex(m->desc + 5, pid, 4); m->desc[9] = 0;
        m->gen = ++msc_gen;
        m->used = 1;
        char msg[64] = "msc: unit x slot xx vvvv:pppp in xx out xx mps xxxx";
        msg[10] = (char)('0' + u);
        put_hex(msg + 17, dv->slot, 2);
        for (int k = 0; k < 9; k++) msg[20 + k] = m->desc[k];
        put_hex(msg + 33, m->in_ep, 2); put_hex(msg + 40, m->out_ep, 2);
        put_hex(msg + 47, m->in_mps, 4);
        dbg_log(msg);
        return;                                                         // one interface per device
    }
}

// Unplug (dev_remove): forget units on this slot.
static void __attribute__((unused)) msc_detach(u32 slot)
{
    for (int i = 0; i < USBMSC_MAX; i++)
        if (mscs[i].used && mscs[i].slot == slot) {
            mscs[i].used = 0;
            msc_gen++;
            dbg_log("msc: unit removed");
        }
}

int usbmsc_hc_present(int u, uint32_t *gen)
{
    USB_GUARD;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return 0;
    if (gen) *gen = mscs[u].gen;
    return 1;
}

void usbmsc_hc_desc(int u, char *out, int n)
{
    USB_GUARD;
    if (n <= 0) return;
    const char *s = (u >= 0 && u < USBMSC_MAX && mscs[u].used) ? mscs[u].desc : "-";
    int i = 0;
    for (; s[i] && i < n - 1; i++) out[i] = s[i];
    out[i] = 0;
}

// Host side of a halted / stopped endpoint: Reset Endpoint (if halted) and
// move the dequeue pointer to the next free TRB.
static void msc_ep_recover(struct msc_hc *m, u32 dci, ring_t *r, int halted)
{
    u32 slot = m->slot;
    if (halted) cmd(0, 0, 0, (14u << 10) | (dci << 16) | (slot << 24), 200);        // RESET_EP
    else cmd(0, 0, 0, (15u << 10) | (dci << 16) | (slot << 24), 200);               // STOP_EP
    u64 deq = dma_addr(&r->t[r->enq]) | r->pcs;
    cmd((u32)deq, (u32)(deq >> 32), 0, (16u << 10) | (dci << 16) | (slot << 24), 200);   // SET_TR_DEQ
}

// Split bulk transfer: submit, then check without blocking (one transfer
// per unit at a time). usbmsc_hc_bulk is submit + check until done.
static int hc_pend_in[USBMSC_MAX];
static u32 hc_pend_len[USBMSC_MAX];

int usbmsc_hc_submit(int u, int in, void *buf, uint32_t len)
{
    USB_GUARD;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return -4;
    struct msc_hc *m = &mscs[u];
    if (!len || len > 65536) return -3;
    ring_t *r = in ? &m->rin : &m->rout;
    u32 dci = in ? m->in_dci : m->out_dci;
    u64 b = dma_addr(buf);
    m->done = 0;
    trb_t *t = ring_push(r, (u32)b, (u32)(b >> 32), len & 0x1ffff,
                         (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));       // IOC, ISP
    m->wait_trb = dma_addr(t);
    hc_pend_in[u] = in;
    hc_pend_len[u] = len;
    doorbell(m->slot, dci);
    return 0;
}

int usbmsc_hc_check(int u, uint32_t *actual)
{
    USB_GUARD;
    if (actual) *actual = 0;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return -4;
    struct msc_hc *m = &mscs[u];
    if (!m->done) {
        ev_poll();
        if (!m->used) return -4;
        if (!m->done) return 1;
    }
    int in = hc_pend_in[u];
    u32 len = hc_pend_len[u];
    ring_t *r = in ? &m->rin : &m->rout;
    u32 dci = in ? m->in_dci : m->out_dci;
    m->wait_trb = 0;
    u32 cc = m->cc;
    m->last_cc = cc;
    if (cc == 1 || cc == 13) {
        if (actual) *actual = m->left <= len ? len - m->left : 0;
        return 0;
    }
    if (cc == 6) {                                                   // STALL
        msc_ep_recover(m, dci, r, 1);
        control(m->dv, 0x02, 1, 0, (u16)(in ? m->in_ep : m->out_ep), 0, 0);   // CLEAR_FEATURE(HALT)
        return -2;
    }
    {
        char msg[40] = "msc: bulk xx cc xx";
        put_hex(msg + 10, in ? m->in_ep : m->out_ep, 2); put_hex(msg + 16, cc, 2);
        dbg_log(msg);
    }
    msc_ep_recover(m, dci, r, 1);                                    // babble/xact errors halt the ep
    return -3;
}

// Give up on the submitted transfer (timeout): stop the endpoint and skip
// the TRB. The caller does BOT reset recovery.
void usbmsc_hc_abort(int u)
{
    USB_GUARD;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return;
    struct msc_hc *m = &mscs[u];
    int in = hc_pend_in[u];
    m->last_cc = 0;
    msc_ep_recover(m, in ? m->in_dci : m->out_dci, in ? &m->rin : &m->rout, 0);
    ev_poll();
    m->wait_trb = 0;
}

int usbmsc_hc_bulk(int u, int in, void *buf, uint32_t len, uint32_t *actual, uint32_t timeout_ms)
{
    if (actual) *actual = 0;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return -4;
    if (!len) return 0;
    int r = usbmsc_hc_submit(u, in, buf, len);
    if (r) return r;
    uint64_t d = deadline_ms(timeout_ms);
    while ((r = usbmsc_hc_check(u, actual)) == 1) {
        if (expired(d)) {
            usbmsc_hc_abort(u);
            return -1;
        }
    }
    return r;
}

int usbmsc_hc_reset(int u)
{
    USB_GUARD;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return -4;
    struct msc_hc *m = &mscs[u];
    int r = control(m->dv, 0x21, 0xFF, 0, (u16)m->ifn, 0, 0);        // Bulk-Only Mass Storage Reset
    mdelay(10);
    control(m->dv, 0x02, 1, 0, (u16)m->in_ep, 0, 0);
    control(m->dv, 0x02, 1, 0, (u16)m->out_ep, 0, 0);
    // fresh host endpoints (toggles 0, empty rings)
    int c = msc_cfg_eps(m, 1);
    if (c) dbg_logdec("msc: reset: reconfigure failed ", c);
    return r || c ? -1 : 0;
}

uint32_t usbmsc_hc_last_cc(int u) {
    USB_GUARD; return (u >= 0 && u < USBMSC_MAX) ? mscs[u].last_cc : 0; }

int usbmsc_hc_max_lun(int u)
{
    USB_GUARD;
    if (u < 0 || u >= USBMSC_MAX || !mscs[u].used) return 0;
    if (control(mscs[u].dv, 0xA1, 0xFE, 0, (u16)mscs[u].ifn, 1, ctl_buf)) return 0;
    return ctl_buf[0] & 0xf;
}
