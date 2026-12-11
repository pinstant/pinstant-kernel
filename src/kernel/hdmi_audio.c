// hdmi_audio.c - HDMI audio (HDMI0 or HDMI1) for the Pi 400 (BCM2711), bare metal, polled.
//
//   PCM (mixer, audio.c) -> IEC958 subframes in a DMA ring (.dma, uncached)
//   -> legacy DMA channel (DREQ 10 / 17 = HDMI0 / HDMI1 MAI) -> HD_MAI_DATA -> HDMI audio
//      sample packets (+ N/CTS clock regeneration, audio infoframe)
//
// The firmware brings up HDMI video (PHY, timings, HDMI vs DVI mode, AVI
// infoframe); this file only adds what Linux's vc4_hdmi.c does for audio:
// vc4_hdmi_audio_startup / _prepare / set_mai_clock / set_n_cts and the
// audio infoframe (vc4_hdmi_write_infoframe). Register offsets and bitfields
// come from Linux drivers/gpu/drm/vc4/vc4_hdmi_regs.h + vc4_regs.h and the
// bcm2711.dtsi hdmi0 node (GPL-2.0, Broadcom / Eric Anholt / Maxime Ripard);
// the IEC958 subframe layout and channel-status bytes follow alsa-lib's
// pcm_iec958.c + cards/vc4-hdmi.conf.  SPDX-License-Identifier: GPL-2.0
//
// DMA ring: HDA_SEGS segments of 192 frames (one IEC958 block, 4 ms), each
// frame two 32-bit subframes. The control-block chain is a loop:
//     play seg0 -> clear seg0 -> play seg1 -> clear seg1 -> ... -> play seg0
// "play" moves a segment to the MAI FIFO paced by DREQ 10; "clear" is a fast
// memory-to-memory copy of a pre-encoded silent block over the segment just
// played. So the CPU only ever writes ahead of the read position, and if it
// stops (long load, hung game) the output falls silent instead of looping.
// Every segment starts a 192-frame block, so the block-start preamble and
// channel-status bits are a fixed function of the frame index in the segment.

#include "hdmi_audio.h"
#include "dbg.h"
#include "hdmi_vic.h"
#ifndef HOST
#include "kernel.h"
#include "io.h"
#endif

typedef uint32_t u32;

// ------------------------------------------------------------ IEC958 ------
// Consumer channel status (first 5 of 24 bytes; the rest 0), as alsa-lib's
// vc4-hdmi default: not copyrighted, PCM coder/original, 48 kHz, 16-bit.
static const unsigned char cs_bytes[5] = { 0x04, 0x82, 0x00, 0x02, 0x02 };
// Preambles as alsa-lib's iec958 plugin (Z = block start, X = left, Y = right);
// the HDMI block's B-frame identifier is programmed to match (8).
#define PRE_Z 0x08u
#define PRE_X 0x02u
#define PRE_Y 0x04u

uint32_t hda_subframe(int16_t s, unsigned f, int right)
{
    // bits 0-3 preamble, 4-27 sample (24-bit, so s16 goes in 12-27),
    // 28 validity (0 = valid), 29 user, 30 channel status, 31 parity (even
    // over bits 4-30).
    u32 w = (u32)(uint16_t)s << 12;
    unsigned byte = f >> 3;
    if (byte < sizeof cs_bytes && (cs_bytes[byte] >> (f & 7)) & 1) w |= 1u << 30;
    if (__builtin_popcount(w & 0x7FFFFFF0u) & 1) w |= 1u << 31;
    w |= right ? PRE_Y : (f == 0 ? PRE_Z : PRE_X);
    return w;
}

// The ring (and the silent block the DMA copies from) live in .dma: mapped
// Normal non-cacheable, so the DMA always sees what the CPU wrote.
#ifdef HOST
#define DMA_SEC
#else
#define DMA_SEC __attribute__((section(".dma")))
#endif
static u32 __attribute__((aligned(64))) DMA_SEC ring[HDA_RING_FRAMES * 2];
static u32 __attribute__((aligned(64))) DMA_SEC silent[HDA_SEG_FRAMES * 2];
// "Extra" bits (preamble + C bit) per frame of a block; parity added per sample.
static u32 extra_l[HDA_SEG_FRAMES], extra_r[HDA_SEG_FRAMES];

static void encode_tables(void)
{
    for (unsigned f = 0; f < HDA_SEG_FRAMES; f++) {
        u32 l = hda_subframe(0, f, 0), r = hda_subframe(0, f, 1);
        silent[2 * f] = l; silent[2 * f + 1] = r;
        extra_l[f] = l & 0x4000000Fu;          // preamble + C (parity per sample)
        extra_r[f] = r & 0x4000000Fu;
    }
}

void hdmi_audio_put(unsigned at, const int16_t *lr, unsigned n)
{
    at %= HDA_RING_FRAMES;
    while (n--) {
        unsigned f = at % HDA_SEG_FRAMES;
        u32 l = 0, r = 0;
        if (lr) { l = (u32)(uint16_t)lr[0] << 12; r = (u32)(uint16_t)lr[1] << 12; lr += 2; }
        l |= extra_l[f]; r |= extra_r[f];
        if (__builtin_popcount(l & 0x7FFFFFF0u) & 1) l |= 1u << 31;
        if (__builtin_popcount(r & 0x7FFFFFF0u) & 1) r |= 1u << 31;
        ring[2 * at] = l;
        ring[2 * at + 1] = r;
        if (++at == HDA_RING_FRAMES) at = 0;
    }
}

#ifdef HOST
// Host build: no hardware; the test drives the "DMA" position.
unsigned host_hda_pos;
static int ok;
int hdmi_audio_init(void) { encode_tables(); for (unsigned i = 0; i < HDA_RING_FRAMES; i++) hdmi_audio_put(i, 0, 1); ok = 1; return 0; }
int hdmi_audio_ok(void) { return ok; }
unsigned hdmi_audio_pos(void) { return host_hda_pos % HDA_RING_FRAMES; }
void hdmi_audio_dump(void) {}
const char *hdmi_audio_status(void) { return "host"; }
const u32 *host_hda_ring(void) { return ring; }
int hdmi_audio_dma_irq_id(void) { return -1; }
void hdmi_audio_dma_irq_enable(int on) { (void)on; }
int hdmi_audio_dma_irq_ack(void) { return 0; }
#else

// ---------------------------------------------------------- registers ----
// ARM addresses (low-peripheral mode: bus 0x7Exxxxxx = ARM 0xFExxxxxx).
#define DVP_BASE   0xFEF00000UL        // "dvp" clock/reset (clk-bcm2711-dvp.c)
#define HD_BASE    0xFEF20000UL        // "hd" (shared by both ports)
// Per port (bcm2711.dtsi hdmi0 / hdmi1 nodes): "hdmi", "phy", "packet" RAM,
// HD MAI register offset (hdmi1's MAI block is 0x20 above hdmi0's), HD frame
// counter, DMA DREQ (10 / 17) and the DVP 108 MHz gate bit (3 / 4). The port
// used is the one the firmware drives (sink connected, real timings),
// detected at init: the Pi 400 has two micro-HDMI sockets.
static const struct hport {
    unsigned long hdmi, phy, ram;
    u32 mai, frame_count, dreq, dvp_gate;
} hports[2] = {
    { 0xFEF00700UL, 0xFEF00F00UL, 0xFEF01B00UL, 0x00, 0x60, 10, 3 },
    { 0xFEF05700UL, 0xFEF05F00UL, 0xFEF06B00UL, 0x20, 0x64, 17, 4 },
};
static const struct hport *hp = &hports[0];
static int hport_no;
#define HDMI_BASE  (hp->hdmi)
#define PHY_BASE   (hp->phy)
#define RAM_BASE   (hp->ram)
#define MAI_DATA_BUS (0x7EF2001CUL + hp->mai)   // HD + 0x1c (+0x20 hdmi1) as the DMA sees it

#define DVP_MISC_CONFIG 0x08           // bit 3: hdmi0 108 MHz gate (1 = off)

#define HD_MAI_CTL   (0x10 + hp->mai)
#define HD_MAI_THR   (0x14 + hp->mai)
#define HD_MAI_FMT   (0x18 + hp->mai)
#define HD_MAI_SMP   (0x20 + hp->mai)
#define HD_FRAME_COUNT (hp->frame_count)

#define H_MAI_CHANNEL_MAP   0x09c
#define H_MAI_CONFIG        0x0a0
#define H_AUDIO_PACKET_CFG  0x0b8
#define H_RAM_PACKET_CFG    0x0bc
#define H_RAM_PACKET_STATUS 0x0c4
#define H_CRP_CFG           0x0c8
#define H_CTS_0             0x0cc
#define H_CTS_1             0x0d0
#define H_SCHEDULER_CTL     0x0e0
#define H_HORZA             0x0e4
#define H_HORZB             0x0e8
#define H_VERTA0            0x0ec
#define H_VERTB0            0x0f0
#define H_HOTPLUG           0x1a8

#define PHY_POWERDOWN_CTL   0x004      // bit 4: RNDGEN power-down

#define MAI_CTL_RESET   (1u << 0)
#define MAI_CTL_ERRORF  (1u << 1)
#define MAI_CTL_ERRORE  (1u << 2)
#define MAI_CTL_ENABLE  (1u << 3)
#define MAI_CTL_CHNUM(n) ((u32)(n) << 4)
#define MAI_CTL_FLUSH   (1u << 9)
#define MAI_CTL_EMPTY   (1u << 10)
#define MAI_CTL_FULL    (1u << 11)
#define MAI_CTL_WHOLSMP (1u << 12)
#define MAI_CTL_CHALIGN (1u << 13)
#define MAI_CTL_DLATE   (1u << 15)

#define SCHED_MODE_HDMI   (1u << 0)
#define SCHED_HDMI_ACTIVE (1u << 1)
#define RAM_PACKET_ENABLE (1u << 16)
#define AUDIO_INFOFRAME_ID 4           // HDMI_INFOFRAME_TYPE_AUDIO (0x84) - 0x80
#define PACKET_STRIDE 0x24

// Legacy DMA (bcm2835-dma.c). Channel 4: in the ARM's dma-channel-mask
// (0x07f5) and a "full" (non-lite) engine; nothing else here uses it.
#define DMA_CH       4
#define DMA_BASE     (0xFE007000UL + 0x100UL * DMA_CH)
#define DMA_ENABLE   0xFE007FF0UL
#define DMA_CS       0x00
#define DMA_CONBLK   0x04
#define DMA_SOURCE   0x0c
#define DMA_DEBUG    0x20
#define DMA_CS_ACTIVE (1u << 0)
#define DMA_CS_END    (1u << 1)
#define DMA_CS_INT    (1u << 2)
#define TI_INTEN      (1u << 0)
// BCM2711 DT (dma@7e007000): legacy channel n (0..6) interrupts on GIC SPI 80 + n
#define DMA_INTID     (32 + 80 + DMA_CH)
#define DMA_CS_ERROR  (1u << 8)
#define DMA_CS_PRIO(x)  ((u32)(x) << 16)
#define DMA_CS_PANIC(x) ((u32)(x) << 20)
#define DMA_CS_WAIT_WRITES (1u << 28)
#define DMA_CS_RESET  (1u << 31)
#define DMA_CS_RUN    (DMA_CS_ACTIVE | DMA_CS_WAIT_WRITES | DMA_CS_PRIO(8) | DMA_CS_PANIC(15))
#define TI_WAIT_RESP (1u << 3)
#define TI_D_INC     (1u << 4)
#define TI_D_DREQ    (1u << 6)
#define TI_S_INC     (1u << 8)
#define TI_PERMAP(x) ((u32)(x) << 16)
#define DREQ_HDMI0   10
// Memory as the legacy DMA sees it on the BCM2711: bus 0xC0000000 + phys
// (dma-ranges of the legacy "scb"/soc bus, first GB only).
#define BUS(p) (0xC0000000u | (u32)(uintptr_t)(p))

static inline u32 rd(unsigned long a) { return *(volatile u32 *)a; }
static inline void wr(unsigned long a, u32 v) { *(volatile u32 *)a = v; }
#define HD(r)   (HD_BASE + (r))
#define HR(r)   (HDMI_BASE + (r))

struct cb { u32 ti, src, dst, len, stride, next, pad[2]; };
static struct cb __attribute__((aligned(32))) DMA_SEC cbs[HDA_SEGS * 2];

#ifndef HDA_FORCE_HDMI
#define HDA_FORCE_HDMI 1          // switch a DVI-mode link to HDMI (0 = leave DVI sinks alone)
#endif
static int ok, forced;
static char status[64] = "off";
static u32 pixel_hz, cts_val;

static void udelay(u32 us)
{
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    while (read_cntpct() < end) {}
}

static void put_str(char *d, const char *s) { while (*s) *d++ = *s++; *d = 0; }

// Pixel clock = htotal * vtotal * refresh. Totals from the firmware's HDMI
// timing registers (vc5_hdmi_set_timings layout), refresh measured on the
// HD frame counter. Needed for CTS (= f_TMDS * N / (128 * fs), 8-bit colour).
uint32_t hda_timing[4];                 // raw HORZA/HORZB/VERTA0/VERTB0 (debug log)
static u32 hact_px, vact_px;            // active size from the same registers (AVI VIC)
static u32 measure_pixel_hz(u32 *htot, u32 *vtot, u32 *mhz10)
{
    u32 ha = rd(HR(H_HORZA)), hb = rd(HR(H_HORZB));
    u32 va = rd(HR(H_VERTA0)), vb = rd(HR(H_VERTB0));
    u32 hap = ha & 0x3fff, hfp = (ha >> 16) & 0x1fff;
    u32 hsp = hb & 0x7ff, hbp = (hb >> 16) & 0x7ff;
    u32 val = va & 0x1fff, vfp = (va >> 16) & 0x7f, vsp = (va >> 24) & 0x1f;
    u32 vbp = vb & 0x1ff;
    hda_timing[0] = ha; hda_timing[1] = hb; hda_timing[2] = va; hda_timing[3] = vb;
    hact_px = hap; vact_px = val;
    *htot = hap + hfp + hsp + hbp;
    *vtot = val + vfp + vsp + vbp;
    // Time 8 frame-counter steps (edge to edge), 300 ms max.
    uint64_t f = read_cntfrq(), t0 = 0, t1 = 0, d = read_cntpct() + f * 3 / 10;
    u32 c = rd(HD(HD_FRAME_COUNT)), steps = 0;
    while (read_cntpct() < d && steps < 9) {
        u32 n = rd(HD(HD_FRAME_COUNT));
        if (n != c) { c = n; if (!steps) t0 = read_cntpct(); steps++; t1 = read_cntpct(); }
    }
    uint64_t hz1000 = 60000;                           // fallback 60.000 Hz
    if (steps == 9 && t1 > t0) hz1000 = 8ULL * 1000 * f / (t1 - t0);
    *mhz10 = (u32)hz1000;
    if (*htot < 100 || *vtot < 100) return 148500000;  // nonsense: assume 1080p60
    return (u32)((uint64_t)*htot * *vtot * hz1000 / 1000);
}

// vc4_hdmi_write_infoframe(): packet RAM slot = type - 0x80, 7 bytes per
// two words; b = header (type, version, length), checksum, payload.
static int write_infoframe(unsigned char *b, int len)
{
    unsigned id = b[0] - 0x80u;
    unsigned sum = 0;
    b[3] = 0;
    for (int i = 0; i < len; i++) sum += b[i];
    b[3] = (unsigned char)(0x100 - (sum & 0xff));
    if (!(rd(HR(H_RAM_PACKET_CFG)) & RAM_PACKET_ENABLE)) return -1;
    wr(HR(H_RAM_PACKET_CFG), rd(HR(H_RAM_PACKET_CFG)) & ~(1u << id));
    uint64_t d = deadline_ms(100);
    while (rd(HR(H_RAM_PACKET_STATUS)) & (1u << id)) if (expired(d)) break;
    unsigned long reg = RAM_BASE + PACKET_STRIDE * id;
    unsigned long end = reg + PACKET_STRIDE;
    for (int i = 0; i < len; i += 7) {
        wr(reg, b[i] | b[i + 1] << 8 | b[i + 2] << 16); reg += 4;
        wr(reg, b[i + 3] | b[i + 4] << 8 | b[i + 5] << 16 | (u32)b[i + 6] << 24); reg += 4;
    }
    for (; reg < end; reg += 4) wr(reg, 0);
    wr(HR(H_RAM_PACKET_CFG), rd(HR(H_RAM_PACKET_CFG)) | (1u << id));
    d = deadline_ms(100);
    while (!(rd(HR(H_RAM_PACKET_STATUS)) & (1u << id))) if (expired(d)) return -2;
    return 0;
}

static int write_audio_infoframe(void)
{
    // hdmi_audio_infoframe_pack(): 0x84 v1 len 10; PB1 = channels - 1,
    // coding type / rate / size = "refer to stream header".
    unsigned char b[PACKET_STRIDE] = { 0x84, 0x01, 0x0a, 0, 0x01 };
    return write_infoframe(b, 14);
}

// AVI infoframe for a forced HDMI mode: 0x82 v2 len 13; RGB full range,
// 16:9, active format = picture; VIC 16 when the measured timing is CEA
// 1080p60 (config.txt's hdmi_group=1 / hdmi_mode=16), else 0 (a CVT/DMT
// mode, hdmi_vic.h).
static int write_avi_infoframe(unsigned vic)
{
    unsigned char b[PACKET_STRIDE] = { 0x82, 0x02, 0x0d, 0, 0x00, 0x28, 0x08, (unsigned char)vic };
    return write_infoframe(b, 17);
}

static void dma_start(void)
{
    for (int s = 0; s < HDA_SEGS; s++) {
        struct cb *p = &cbs[2 * s], *c = &cbs[2 * s + 1];
        p->ti = TI_PERMAP(hp->dreq) | TI_S_INC | TI_D_DREQ | TI_WAIT_RESP;
        p->src = BUS(&ring[2 * HDA_SEG_FRAMES * s]);
        p->dst = MAI_DATA_BUS;
        p->len = HDA_SEG_FRAMES * 8;
        p->stride = 0;
        p->next = BUS(c);
        c->ti = TI_S_INC | TI_D_INC | TI_WAIT_RESP;
        c->src = BUS(silent);
        c->dst = BUS(&ring[2 * HDA_SEG_FRAMES * s]);
        c->len = HDA_SEG_FRAMES * 8;
        c->stride = 0;
        c->next = BUS(&cbs[(2 * s + 2) % (2 * HDA_SEGS)]);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    wr(DMA_ENABLE, rd(DMA_ENABLE) | (1u << DMA_CH));
    wr(DMA_BASE + DMA_CS, DMA_CS_RESET);
    udelay(10);
    wr(DMA_BASE + DMA_DEBUG, 7);                       // clear error flags
    wr(DMA_BASE + DMA_CONBLK, BUS(&cbs[0]));
    wr(DMA_BASE + DMA_CS, DMA_CS_RUN);
}

int hdmi_audio_dma_irq_id(void) { return ok ? DMA_INTID : -1; }

void hdmi_audio_dma_irq_enable(int on)
{
    // the DMA loads TI with each control block, so this takes effect on the
    // next lap of the ring at the latest
    for (int s = 0; s < HDA_SEGS; s++) {
        struct cb *c = &cbs[2 * s + 1];
        c->ti = on ? (c->ti | TI_INTEN) : (c->ti & ~TI_INTEN);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (!on) wr(DMA_BASE + DMA_CS, DMA_CS_RUN | DMA_CS_INT);   // drop a pending one
}

int hdmi_audio_dma_irq_ack(void)
{
    u32 cs = rd(DMA_BASE + DMA_CS);
    if (!(cs & DMA_CS_INT)) return 0;
    wr(DMA_BASE + DMA_CS, DMA_CS_RUN | DMA_CS_INT);   // INT is write-1-to-clear; keep it running
    return 1;
}

unsigned hdmi_audio_pos(void)
{
    if (!ok) return 0;
    // CONBLK and SOURCE are two reads: the DMA can move to the next control
    // block in between (SOURCE then points into the silent block or the next
    // segment). Re-read until both belong to the same block; a torn read
    // used to look like a jump of almost a whole ring.
    unsigned seg = 0;
    for (int tries = 0; tries < 8; tries++) {
        u32 cb = rd(DMA_BASE + DMA_CONBLK), src = rd(DMA_BASE + DMA_SOURCE);
        if (rd(DMA_BASE + DMA_CONBLK) != cb) continue;
        u32 i = (cb - BUS(cbs)) / sizeof(struct cb);
        if (i >= 2 * HDA_SEGS) return 0;
        seg = i / 2;
        if (i & 1) return ((seg + 1) % HDA_SEGS) * HDA_SEG_FRAMES;   // clearing: next one plays
        u32 base = BUS(&ring[2 * HDA_SEG_FRAMES * seg]);
        if (src < base || src - base > HDA_SEG_FRAMES * 8) continue;  // CB just loaded, SOURCE not yet
        return (seg * HDA_SEG_FRAMES + (src - base) / 8) % HDA_RING_FRAMES;
    }
    return seg * HDA_SEG_FRAMES;
}

int hdmi_audio_ok(void) { return ok; }
const char *hdmi_audio_status(void) { return status; }

static void hex8(char *o, u32 v) { for (int i = 7; i >= 0; i--) { u32 x = v & 15; o[i] = (char)(x < 10 ? '0' + x : 'a' + x - 10); v >>= 4; } }

void hdmi_audio_dump(void)
{
    const struct { const char *n; unsigned long a; } r[] = {
        { "sched ", HDMI_BASE + H_SCHEDULER_CTL }, { "rampk ", HDMI_BASE + H_RAM_PACKET_CFG },
        { "rpsta ", HDMI_BASE + H_RAM_PACKET_STATUS }, { "crp   ", HDMI_BASE + H_CRP_CFG },
        { "cts0  ", HDMI_BASE + H_CTS_0 }, { "apkt  ", HDMI_BASE + H_AUDIO_PACKET_CFG },
        { "maicfg", HDMI_BASE + H_MAI_CONFIG }, { "maimap", HDMI_BASE + H_MAI_CHANNEL_MAP },
        { "maictl", HD_BASE + HD_MAI_CTL }, { "maithr", HD_BASE + HD_MAI_THR },
        { "maifmt", HD_BASE + HD_MAI_FMT }, { "maismp", HD_BASE + HD_MAI_SMP },
        { "dvpmsc", DVP_BASE + DVP_MISC_CONFIG }, { "hotplg", HDMI_BASE + H_HOTPLUG },
        { "dmacs ", DMA_BASE + DMA_CS }, { "dmadbg", DMA_BASE + DMA_DEBUG },
    };
    char line[64];
    for (unsigned i = 0; i < sizeof r / sizeof r[0]; i += 2) {
        int n = 0;
        for (unsigned k = i; k < i + 2 && k < sizeof r / sizeof r[0]; k++) {
            for (const char *s = r[k].n; *s; s++) line[n++] = *s;
            line[n++] = '=';
            hex8(line + n, rd(r[k].a)); n += 8;
            line[n++] = ' ';
        }
        line[n] = 0;
        dbg_log(line);
    }
}

int hdmi_audio_init(void)
{
    encode_tables();
    for (unsigned i = 0; i < HDA_RING_FRAMES; i++) hdmi_audio_put(i, 0, 1);

    // Pick the port: hot-plug detected and real timings (the firmware leaves
    // an unused port at its 640x480 default and in DVI mode).
    {
        int best = -1, score[2];
        for (int i = 0; i < 2; i++) {
            const struct hport *q = &hports[i];
            u32 hpd = rd(q->hdmi + H_HOTPLUG), sc = rd(q->hdmi + H_SCHEDULER_CTL);
            u32 hap = rd(q->hdmi + H_HORZA) & 0x3fff;
            score[i] = (hpd & 1 ? 4 : 0) + (hap > 640 ? 2 : 0) + (sc & SCHED_MODE_HDMI ? 1 : 0);
            if (sc == 0xffffffff) score[i] = -1;
            dbg_loghex(i ? "audio: hdmi1 hpd/hap/sched " : "audio: hdmi0 hpd/hap/sched ",
                       ((hpd & 1) << 28) | (hap << 8) | (sc & 0xff));
            if (best < 0 || score[i] > score[best]) best = i;
        }
        hport_no = best;
        hp = &hports[best];
    }
    u32 sched = rd(HR(H_SCHEDULER_CTL));
    dbg_loghex("audio: hdmi sched ", sched);
    if (sched == 0xffffffff) { put_str(status, "no HDMI block"); return -1; }
    if (!(sched & SCHED_MODE_HDMI)) {
        // DVI mode: the sink (or config) made the firmware skip HDMI data
        // islands, so no audio packets can be sent. hdmi_drive=2 in
        // config.txt forces HDMI mode.
        put_str(status, "DVI mode (hdmi_drive=2?)");
        dbg_log("audio: HDMI port is in DVI mode");
#if !HDA_FORCE_HDMI
        return -2;
#else
        // Switch the link to HDMI ourselves, as Linux's
        // vc4_hdmi_encoder_post_crtc_enable does for an HDMI sink: MODE_HDMI,
        // wait for HDMI_ACTIVE, packet RAM on, AVI infoframe.
        wr(HR(H_SCHEDULER_CTL), sched | SCHED_MODE_HDMI);
        uint64_t d = deadline_ms(200);
        while (!(rd(HR(H_SCHEDULER_CTL)) & SCHED_HDMI_ACTIVE)) if (expired(d)) break;
        wr(HR(H_RAM_PACKET_CFG), rd(HR(H_RAM_PACKET_CFG)) | RAM_PACKET_ENABLE);
        u32 aht, avt, arate;
        u32 apx = measure_pixel_hz(&aht, &avt, &arate);
        unsigned vic = hdmi_avi_vic(hact_px, vact_px, aht, avt, apx);
        int ar = write_avi_infoframe(vic);
        dbg_loghex("audio: forced HDMI mode, sched ", rd(HR(H_SCHEDULER_CTL)));
        dbg_logdec("audio: AVI VIC ", (long)vic);
        if (ar) dbg_logdec("audio: AVI infoframe failed ", ar);
        forced = 1;
#endif
    }

    // Clocks: the hdmi0 108 MHz gate on the DVP (also the MAI sample clock).
    wr(DVP_BASE + DVP_MISC_CONFIG, rd(DVP_BASE + DVP_MISC_CONFIG) & ~(1u << hp->dvp_gate));
    // vc4_hdmi_audio_startup
    wr(HD(HD_MAI_CTL), MAI_CTL_RESET | MAI_CTL_FLUSH | MAI_CTL_DLATE | MAI_CTL_ERRORE | MAI_CTL_ERRORF);
    wr(PHY_BASE + PHY_POWERDOWN_CTL, rd(PHY_BASE + PHY_POWERDOWN_CTL) & ~(1u << 4));
    // set_mai_clock: 108 MHz / 48 kHz = 2250 exactly (n = 2250, m = 1).
    wr(HD(HD_MAI_SMP), (2250u << 8) | 0);
    // vc4_hdmi_audio_prepare (2 channels, 48 kHz, PCM)
    wr(HD(HD_MAI_CTL), MAI_CTL_CHNUM(2) | MAI_CTL_WHOLSMP | MAI_CTL_CHALIGN | MAI_CTL_ENABLE);
    wr(HD(HD_MAI_FMT), (9u << 8) | (2u << 16));        // 48000 | PCM
    wr(HR(H_AUDIO_PACKET_CFG), (1u << 29) | (1u << 24) | (8u << 10) | 0x3);
    wr(HD(HD_MAI_THR), (0x10u << 24) | (0x10u << 16) | (0x1cu << 8) | 0x1cu);
    wr(HR(H_MAI_CONFIG), (1u << 27) | (1u << 26) | 0x3);   // FORMAT/BIT_REVERSE, ch 0+1
    wr(HR(H_MAI_CHANNEL_MAP), (0u << 0) | (1u << 4));
    // N/CTS for 48 kHz: N = 6144, CTS = f_pixel * N / (128 * 48000).
    u32 ht, vt, rate1000;
    pixel_hz = measure_pixel_hz(&ht, &vt, &rate1000);
    cts_val = (u32)((uint64_t)pixel_hz * 6144 / (128 * 48000));
    wr(HR(H_CRP_CFG), (1u << 24) | 6144u);             // EXTERNAL_CTS_EN | N
    wr(HR(H_CTS_0), cts_val);
    wr(HR(H_CTS_1), cts_val);
    dbg_logdec("audio: htotal ", ht);
    dbg_logdec("audio: vtotal ", vt);
    dbg_logdec("audio: refresh mHz ", rate1000);
    dbg_logdec("audio: pixel Hz ", pixel_hz);
    dbg_logdec("audio: CTS ", cts_val);
    int r = write_audio_infoframe();
    if (r) dbg_logdec("audio: infoframe failed ", r);

    dma_start();
    udelay(2000);
    u32 cs = rd(DMA_BASE + DMA_CS);
    if (!(cs & DMA_CS_ACTIVE) || (cs & DMA_CS_ERROR)) {
        dbg_loghex("audio: DMA not running, CS ", cs);
        dbg_loghex("audio: DMA debug ", rd(DMA_BASE + DMA_DEBUG));
        put_str(status, "DMA stalled");
        hdmi_audio_dump();
        return -3;
    }
    ok = 1;
    unsigned p0 = hdmi_audio_pos();
    udelay(10000);
    unsigned p1 = hdmi_audio_pos();
    unsigned adv = (p1 + HDA_RING_FRAMES - p0) % HDA_RING_FRAMES;
    dbg_logdec("audio: frames in 10 ms ", adv);       // ~480 if DREQ paces at 48 kHz
    put_str(status, adv == 0 ? "DMA not paced (no DREQ)" : adv > 300 && adv < 700 ? "HDMI 48k ok" : "HDMI: odd DMA rate");
    {   // + "forced" + frames/10 ms + pixel kHz + CTS, for the debug log
        char *o = status;
        while (*o) o++;
        put_str(o, hport_no ? " hdmi1" : " hdmi0"); while (*o) o++;
        if (forced) { put_str(o, " forced"); while (*o) o++; }
        u32 vals[3] = { adv, pixel_hz / 1000, cts_val };
        const char *lab[3] = { " f/10ms ", " kHz ", " cts " };
        for (int k = 0; k < 3; k++) {
            put_str(o, lab[k]); while (*o) o++;
            char t[12]; int n = 0; u32 v = vals[k];
            do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 11);
            while (n) *o++ = t[--n];
            *o = 0;
        }
    }
    hdmi_audio_dump();
    return 0;
}
#endif
