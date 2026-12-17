#include "mb.h"
#include "kernel.h"
#include "spin.h"                  // agent F hook (SMP stage 2)

// The buffer must be 16-byte aligned: only the upper 28 bits of the address
// can be passed through the mailbox, the low 4 bits carry the channel.
volatile unsigned int __attribute__((aligned(16), section(".dma"))) mbox_bufs[4][64];   // per core (agent F, SMP stage 2); 64: room for a 128-byte EDID block (hvs.c)

// #define (not enum) so the 64-bit peripheral base isn't truncated to int.
#define VIDEOCORE_MBOX (PERIPHERAL_BASE + 0x0000B880)
#define MBOX_READ      (VIDEOCORE_MBOX + 0x0)
#define MBOX_POLL      (VIDEOCORE_MBOX + 0x10)
#define MBOX_SENDER    (VIDEOCORE_MBOX + 0x14)
#define MBOX_STATUS    (VIDEOCORE_MBOX + 0x18)
#define MBOX_CONFIG    (VIDEOCORE_MBOX + 0x1C)
#define MBOX_WRITE     (VIDEOCORE_MBOX + 0x20)
#define MBOX_RESPONSE  0x80000000
#define MBOX_FULL      0x80000000
#define MBOX_EMPTY     0x40000000

static unsigned int mbox_call_locked(unsigned char ch);
unsigned int mbox_call(unsigned char ch)
{
    uint64_t daif = spin_lock_irqsave(L_MBOX);   // agent F hook (SMP stage 2): one exchange at a time,
    unsigned int ok = mbox_call_locked(ch);      // IRQs masked (an IRQ-run tick may reach it); each core has its own buffer (mb.h)
    spin_unlock_irqrestore(L_MBOX, daif);
    return ok;
}

static unsigned int mbox_call_locked(unsigned char ch)
{
    // 28-bit address (MSB) and 4-bit channel value (LSB)
    unsigned int r = ((unsigned int)((long)&mbox) &~ 0xF) | (ch & 0xF);

    // Every wait is bounded: a wedged VideoCore must not hang boot.
    uint64_t d = deadline_ms(1000);

    // Wait until we can write
    while (mmio_read(MBOX_STATUS) & MBOX_FULL)
        if (expired(d)) return 0;

    // Write the buffer address (with channel appended) to the mailbox
    mmio_write(MBOX_WRITE, r);

    while (1) {
        // Is there a reply?
        while (mmio_read(MBOX_STATUS) & MBOX_EMPTY)
            if (expired(d)) return 0;

        // Is it a reply to our message?
        if (r == mmio_read(MBOX_READ))
            return mbox[1] == MBOX_RESPONSE;   // success?
    }
    return 0;
}

// One-value property calls (clock ids: 3 = ARM, 4 = CORE). Tags from the
// firmware wiki "Mailbox property interface". 0 on failure.
static unsigned int prop2(unsigned int tag, unsigned int a, unsigned int b, int ret_idx)
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = tag; mbox[3] = 8; mbox[4] = 0; mbox[5] = a; mbox[6] = b;
    mbox[7] = MBOX_TAG_LAST;
    return mbox_call(MBOX_CH_PROP) ? mbox[ret_idx] : 0;
}
unsigned int mbox_get_clock(unsigned int id)     { return prop2(0x00030002, id, 0, 6); }
unsigned int mbox_get_max_clock(unsigned int id) { return prop2(0x00030004, id, 0, 6); }
unsigned int mbox_get_min_clock(unsigned int id) { return prop2(0x00030007, id, 0, 6); }
unsigned int mbox_get_clock_measured(unsigned int id) { return prop2(0x00030047, id, 0, 6); }   // what it runs at (after firmware throttling)
unsigned int mbox_get_temp(void)                 { return prop2(0x00030006, 0, 0, 6); }
unsigned int mbox_get_throttled(void)            { return prop2(0x00030046, 0, 0, 5); }
unsigned int mbox_set_clock(unsigned int id, unsigned int hz)
{
    mbox[0] = 9 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00038002; mbox[3] = 12; mbox[4] = 0;
    mbox[5] = id; mbox[6] = hz; mbox[7] = 0;     // 0 = don't skip turbo setting
    mbox[8] = MBOX_TAG_LAST;
    return mbox_call(MBOX_CH_PROP) ? mbox[6] : 0;
}
