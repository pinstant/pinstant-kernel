#include "appthreads.h"
#include "kernel.h"
#include "klog.h"
#include "chore.h"
#include "spin.h"                  // agent F hook (SMP stage 2)
#include "io.h"
#include "fb.h"
#include "hvs.h"
#include "draw.h"
#include "logo.h"
#include "boot_motion.h"
#include "dash.h"
#include "recovery.h"
#include "sd.h"
#include "storage.h"
#include "fat.h"
#include "dbg.h"
#include "kbd.h"
#include "touchpad.h"
#include "inputdev.h"
#include "os_settings.h"
#include "mmu.h"
#include "mb.h"
#include "v3d.h"
#include "mdg.h"
#if USE_AUDIO
#include "audio.h"         // HDMI audio + mixer (agent F)
#endif
void storage_kernel_init(void);    // storage_dev.c (agent A): SD card + games
void storage_kernel_frame(void);
#include "sysdrive.h"       // USB system drive, boot shell (agent E)
#include "sysboot.h"
#include "wifi.h"                 // onboard Wi-Fi (agent G)
#include "bgsched.h"              // background microapp ticks (agent F)
#include "loader.h"               // loader_cur_describe (the panic log)
#include "watch.h"                // the app watcher heartbeat (agent A)
#include "smp.h"                  // SMP stage 1 (agent F)
#if USE_REMOTE
#include "../net/remote.h"
#endif
#include "rng.h"                  // hardware RNG warm-up + pool (agent C)
#if USE_VDEC
#include "vdec/vdec_test.h"    // HEVC decoder self-test (agent H)
#endif
void net_kernel_init(void);        // src/net/net_kernel.c (agent B): GENET + lwIP + HTTP
void net_kernel_frame(void);
void view_foreground(void) __attribute__((weak));
void net_kernel_idle(void);        // spare frame time before the vsync wait
#if USE_UI2
// UI2 presents from inside pgl (pgl_present_override): run the network's
// idle slice just before that present, after the GPU frame is done.
extern void (*pgl_present_override)(const void *buf, int w, int h, int pitch);
static void (*ui2_present_next)(const void *buf, int w, int h, int pitch);
static void net_then_present(const void *buf, int w, int h, int pitch)
{
    net_kernel_idle();
    ui2_present_next(buf, w, h, pitch);
}
#endif

// USE_UI2: the dashboard (src/ui via dash2_frame in dash.c), built whenever
// pgl is. Without it, or if it can't start, the recovery screen
// (recovery.c) shows instead: there is no CPU-drawn dashboard any more.
#ifndef USE_UI2
#define USE_UI2 0
#endif

#ifndef ARM_MAX_CLOCK
#define ARM_MAX_CLOCK 1      // run the ARM at its max rate (see main())
#endif

// --- Mini UART (PL011) for a sanity message on the console ---
// #define (not enum) so the 64-bit peripheral base isn't truncated to int.
#define AUX_BASE        (PERIPHERAL_BASE + 0x215000)
#define AUX_ENABLES     (AUX_BASE + 4)
#define AUX_MU_IO_REG   (AUX_BASE + 64)
#define AUX_MU_IER_REG  (AUX_BASE + 68)
#define AUX_MU_IIR_REG  (AUX_BASE + 72)
#define AUX_MU_LCR_REG  (AUX_BASE + 76)
#define AUX_MU_MCR_REG  (AUX_BASE + 80)
#define AUX_MU_LSR_REG  (AUX_BASE + 84)
#define AUX_MU_CNTL_REG (AUX_BASE + 96)
#define AUX_MU_BAUD_REG (AUX_BASE + 104)
#define AUX_UART_CLOCK  500000000
#define AUX_MU_BAUD(baud) ((AUX_UART_CLOCK / (baud * 8)) - 1)

// PL011 UART0 (what QEMU's raspi machine exposes on -serial). Same TX/RX
// pins as the mini UART (14/15). Selected with -DUSE_PL011 for QEMU builds.
#ifndef UART0_BASE
#define UART0_BASE      (PERIPHERAL_BASE + 0x1F00)
#endif
#define UART0_DR        (UART0_BASE + 0x00)   // data
#define UART0_FR        (UART0_BASE + 0x18)   // flags: bit5 = TXFF (full)
#define UART0_IBR       (UART0_BASE + 0x24)   // integer baud divisor
#define UART0_FBR       (UART0_BASE + 0x28)   // fractional baud divisor
#define UART0_LCR_H     (UART0_BASE + 0x2C)   // line control: 8N1 = 3
#define UART0_CCR       (UART0_BASE + 0x30)   // control: bit0=EN,bit1=RXE,bit2=TXE
#define UART0_IFLS      (UART0_BASE + 0x34)   // interrupt FIFO level select
#define UART0_IMSC      (UART0_BASE + 0x38)   // masked interrupt set/clear
#define UART0_RIS       (UART0_BASE + 0x3C)   // raw interrupt status
#define UART0_ICR       (UART0_BASE + 0x44)   // interrupt clear

#ifdef USE_PL011
#define UART_DR   UART0_DR
#define UART_FR   UART0_FR
#else
#define UART_DR   AUX_MU_IO_REG
#define UART_FR   AUX_MU_LSR_REG
#endif

// GPIO (pins 14/15 -> UART0 TX/RX). Pins 14/15 are in GPFSEL1 (pins 10-19)
// at bits 12-14 and 15-17, so the mask is built in 64 bits then truncated.
#define GPFSEL1    (PERIPHERAL_BASE + 0x200004)
#define GPPUPPDN0  (PERIPHERAL_BASE + 0x2000E4)   // pulls, pins 0-15 (2 bits each)

static void uart_init(void) {
    // GPIO 14,15 -> UART0/mini-UART (in GPFSEL1, bits 12-14 and 15-17).
    unsigned long f1 = mmio_read(GPFSEL1);
    f1 &= ~((7UL << 12) | (7UL << 15));
#ifdef USE_PL011
    f1 |=  ((0UL << 12) | (0UL << 15));   // ALT0 = PL011 UART0
#else
    f1 |=  ((2UL << 12) | (2UL << 15));   // ALT5 = mini UART
#endif
    mmio_write(GPFSEL1, (unsigned int)f1);
    mmio_write(GPPUPPDN0, mmio_read(GPPUPPDN0) & ~(0xFu << 28));   // 14/15: no pull

#ifdef USE_PL011
    // PL011 UART0: 8N1, baud via IBR/FBR, enable TX/RX.
    mmio_write(UART0_LCR_H, 3);
    mmio_write(UART0_CCR, 0);
    mmio_write(UART0_IBR, 44);            // 460800/115200 ~ 4.0 -> 44 + 0 frac
    mmio_write(UART0_FBR, 0);
    mmio_write(UART0_IFLS, 0x22);
    mmio_write(UART0_IMSC, 0);
    mmio_write(UART0_ICR, 0xFF);
    mmio_write(UART0_CCR, 0x30);          // EN | RXE | TXE
#else
    mmio_write(AUX_ENABLES, 1);
    mmio_write(AUX_MU_IER_REG, 0);
    mmio_write(AUX_MU_CNTL_REG, 0);
    mmio_write(AUX_MU_LCR_REG, 3);
    mmio_write(AUX_MU_MCR_REG, 0);
    mmio_write(AUX_MU_IER_REG, 0);
    mmio_write(AUX_MU_IIR_REG, 0xC6);
    mmio_write(AUX_MU_BAUD_REG, AUX_MU_BAUD(115200));
    mmio_write(AUX_MU_CNTL_REG, 3);
#endif
}

// Serial log output (agent G). The Pi has nothing on its serial pins, and a
// log line written synchronously at 115200 baud held its caller ~5 ms (a
// Wi-Fi join's dozen lines cost a game frame 78 ms). So by default the log
// goes only to the RAM ring (klog.c: pinctl logs, previous.log,
// last-crash.log). PIN_SERIAL_LOG=1 (build define; always on for QEMU,
// whose tests read the serial port) mirrors it to the UART through a
// transmit ring that is drained as the FIFO has room, never waiting.
#ifndef PIN_SERIAL_LOG
#ifdef USE_PL011
#define PIN_SERIAL_LOG 1
#else
#define PIN_SERIAL_LOG 0
#endif
#endif
#if PIN_SERIAL_LOG
#include "conring.h"
static struct conring con;
// Mini UART LSR bit5 = "TX can accept a byte" (1 = room); PL011 FR bit5 =
// TXFF (1 = full) - opposite senses.
static int uart_tx_room(void) {
#ifdef USE_PL011
    return !(mmio_read(UART_FR) & 0x20);
#else
    return (mmio_read(UART_FR) & 0x20) != 0;
#endif
}
static void uart_tx(char c) { mmio_write(UART_DR, (unsigned int)c); }
// Whatever the FIFO takes now (pump calls this every frame).
void console_drain(void) { cr_drain(&con, uart_tx_room, uart_tx, 64); }
// Synchronous, bounded: panic, reboot, a full ring. With nothing attached
// the UART still drains at line rate, so this can't hang.
void console_flush(uint32_t ms) {
    uint64_t d = deadline_ms(ms);
    while (cr_count(&con) && !expired(d)) cr_drain(&con, uart_tx_room, uart_tx, 64);
}
#else
void console_drain(void) { }
void console_flush(uint32_t ms) { (void)ms; }
#endif
// RX byte 0-255, or -1 when nothing is waiting (used by kbd.c).
int serial_rx_byte(void) {
#ifdef USE_PL011
    if (mmio_read(UART0_FR) & 0x10) return -1;          // RXFE
#else
    if (!(mmio_read(AUX_MU_LSR_REG) & 0x01)) return -1; // data ready
#endif
    return (int)(mmio_read(UART_DR) & 0xFF);
}
void uart_puts(const char *s) {
    // agent F hook (SMP stage 2): one writer at a time into klog and the
    // console ring; dbg.c's push already holds L_LOG (no-op until SMP is live)
    // Bounded (100 ms): a core that hung holding it can't stop the log or a panic report.
    int lk = !spin_held_by_me(L_LOG);
    uint64_t daif = spin_irq_save();
    int got = lk && spin_lock_for(L_LOG, 100000);
    klog_puts(s);                   // the log (klog.c): pinctl logs, previous.log, last-crash.log
#if PIN_SERIAL_LOG
    for (; *s; s++) {
        if (cr_room(&con) < 2) { console_flush(20); if (cr_room(&con) < 2) { con.dropped++; continue; } }
        if (*s == '\n') cr_put(&con, '\r');
        cr_put(&con, *s);
    }
    console_drain();
#endif
    if (got) spin_unlock(L_LOG);                   // agent F hook (SMP stage 2)
    spin_irq_restore(daif);
}

// --- Reboot via the PM watchdog (as Linux bcm2835_wdt does) ---
#define PM_BASE         (PERIPHERAL_BASE + 0x100000)
#define PM_RSTC         (PM_BASE + 0x1c)
#define PM_WDOG         (PM_BASE + 0x24)
#define PM_PASSWORD     0x5a000000u
#define PM_RSTC_WRCFG_CLR        0xffffffcfu
#define PM_RSTC_WRCFG_FULL_RESET 0x00000020u

// Arm (or re-arm = feed) the watchdog: full reset after ticks/65536 s.
// ticks is 20 bits, so the longest timeout is ~16 s.
static uint32_t watchdog_emergency;
static void watchdog_arm_raw(unsigned int ticks)
{
    mmio_write(PM_WDOG, PM_PASSWORD | (ticks & 0xFFFFF));
    unsigned int v = mmio_read(PM_RSTC);
    v &= PM_RSTC_WRCFG_CLR;
    mmio_write(PM_RSTC, PM_PASSWORD | v | PM_RSTC_WRCFG_FULL_RESET);
}
void pi_watchdog_emergency(void)
{
    // Terminal, callback/lock-free path. A normal feed already in flight can
    // race the first write; periodically reassert after allowing ample time
    // for the one-tick timeout to expire. Never continuously re-feed it.
    __atomic_store_n(&watchdog_emergency, 1, __ATOMIC_SEQ_CST);
    for (;;) {
        watchdog_arm_raw(1);
        uint64_t until = read_cntpct() + read_cntfrq()/1000 + 1;
        while (read_cntpct() < until) __asm__ volatile("yield" ::: "memory");
    }
}
void pi_watchdog_arm(unsigned int ticks)
{
    if (__atomic_load_n(&watchdog_emergency, __ATOMIC_SEQ_CST)) pi_watchdog_emergency();
    if (!spin_live || smp_on_fg_core()) {
        watch_beat();
        chore_fg_beat();
    } else if (!chore_fg_alive(read_cntpct()*1000/read_cntfrq(),chore_fg_beat_ms())) {
        return;                         // core 0 activity cannot conceal a wedged foreground
    }
    if (__atomic_load_n(&watchdog_emergency, __ATOMIC_SEQ_CST)) pi_watchdog_emergency();
    watchdog_arm_raw(ticks);
    if (__atomic_load_n(&watchdog_emergency, __ATOMIC_SEQ_CST)) pi_watchdog_emergency();
}

int sysdrive_flush(uint32_t stall_ms) __attribute__((weak));   // agent E: queued key writes
void sysboot_before_reboot(void) __attribute__((weak));        // agent E: a tryboot promotion under way
void sysdrive_freeze(void) __attribute__((weak));              // no more writes to the system drive

// What every stop does before the power may go: a tryboot promotion under
// way is finished and the system drive's queued writes are flushed.
static int stop_prepared;
void pi_stop_prepare(void)
{
    if (!stop_prepared++ && sysboot_before_reboot) sysboot_before_reboot();   // (not again if it fails and reboots)
    // In this order: the promotion writes files; then the drive stops taking
    // writes from any core; then what is queued goes to the key. Every reset
    // and the halt come through here (test/stop_order_host).
    if (sysdrive_freeze) sysdrive_freeze();
    if (sysdrive_flush) sysdrive_flush(15000);    // queued writes to the system drive first (waits while the key makes progress)
}

// Power-off attempt, kept apart because it is NOT PROVEN on the Pi 400
// (docs/safe-stop.md, "Power-off spike") and nothing calls it by default
// (safestop_sys.c SAFESTOP_TRY_POWEROFF). It is what Linux's bcm2835
// watchdog driver does to power off: the "halt" partition (0x555) goes into
// PM_RSTS and the SoC is reset; the bootloader then stops instead of booting
// and, with POWER_OFF_ON_HALT=1 in the EEPROM config, cuts the 3V3 rail.
// Returns only if the reset did not come within a second.
#define PM_RSTS         (PM_BASE + 0x20)
void pi_poweroff_attempt(void)
{
    mmio_write(PM_RSTS, PM_PASSWORD | (mmio_read(PM_RSTS) & ~0x555u) | 0x555u);
    watchdog_arm_raw(10);
    uint64_t until = read_cntpct() + read_cntfrq();
    while (read_cntpct() < until) __asm__ volatile("yield" ::: "memory");
}

void perfboot_before_restart(void) __attribute__((weak));
void pi_reboot(void)
{
    if (!stop_prepared && perfboot_before_restart) perfboot_before_restart();   // an armed overclock trial runs on this restart (perfboot.c)
    pi_stop_prepare();
    // A remote restart can run on core 0 after the foreground stopped
    // beating. Arm the logging guard without the normal feed's liveness gate.
    watchdog_arm_raw(2 << 16);
    dbg_log("rebooting (watchdog)...");
    klog_mark(KLOG_F_REBOOT, read_cntpct() * 1000 / read_cntfrq());   // the next boot's "previous log" says why
    console_flush(1000);           // serial log (PIN_SERIAL_LOG) out before the reset
    // The drive is frozen. No other core may extend this countdown and
    // leave the shell running without its volume. Also covers an in-flight feed.
    pi_watchdog_emergency();
}

#define PI_BUILD_STAMP __DATE__ " " __TIME__
const char pi_kernel_build[] = PI_BUILD_STAMP;

static uint64_t boot_ticks;     // counter value at main() entry

static void check_autoreboot(void)
{
#if DEV_AUTOREBOOT_S
    if (read_cntpct() - boot_ticks >= (uint64_t)read_cntfrq() * DEV_AUTOREBOOT_S)
        pi_reboot();
#endif
}

// Any CPU exception lands here (vectors in boot.S): show it, then wait for
// the dev auto-reboot (or hang with the info on screen).
void exc_handler(unsigned long type, unsigned long esr, unsigned long elr, unsigned long far,
                 unsigned long lr, unsigned long sp)
{
    appthreads_fault(); // a worker fault cannot return to the foreground context
    static int nested;
    if (nested++) while (1) check_autoreboot();   // faulted while reporting
    dbg_logdec("!! EXCEPTION type ", (long)type);
    dbg_loghex("   ESR ", esr);
    dbg_loghex("   ELR ", elr);
    dbg_loghex("   FAR ", far);
    // A jump to a bad address leaves ELR useless: LR (x30) is the call site of a
    // bad blr, SP and the running program say whose stack it was on.
    dbg_loghex("   LR  ", lr);
    dbg_loghex("   SP  ", sp);
    {
        unsigned long mpidr;
        __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
        dbg_logdec("   core ", (long)(mpidr & 3));
    }
    {
        int slot = -1;
        const char *id = loader_cur_describe(&slot);
        dbg_logdec("   program slot ", slot);
        dbg_log(id && id[0] ? id : "   (no program)");
    }
    if (sp && !(sp & 7) && sp >= 0x1000 && sp < 0x100000000ULL - 64)   // a few words of the stack (return addresses)
        for (int i = 0; i < 8; i++) dbg_loghex("   [sp] ", ((const volatile unsigned long *)sp)[i]);
    klog_mark(KLOG_F_PANIC, read_cntpct() * 1000 / read_cntfrq());   // kept for the next boot (pinctl logs --previous)
    console_flush(2000);            // serial log (PIN_SERIAL_LOG): synchronous on a panic
    // Every build resets itself after a crash (the log above survives the
    // warm reset): 10 s to read the panic screen, then a full reset.
    pi_watchdog_arm(10 << 16);
    dbg_panic_show();               // log on the plain fb, whatever was showing
    while (1) check_autoreboot();
}

// Convert a raw FAT name (e.g. "SNAKE.ROM") into a display string ("Snake"):
// strip the extension, title-case the first letter.
static void to_display(const char *raw, char *out) {
    int i = 0;
    for (; raw[i] && raw[i] != '.' && i < 12; i++) out[i] = raw[i];
    out[i] = 0;
    for (int j = 0; out[j]; j++) {
        char c = out[j];
        if (j == 0) { if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A'); }
        else         { if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a'); }
        out[j] = c;
    }
}

// Scan the SD card's games/ dir and hand the found names to the dashboard.
// A missing card / empty dir just leaves count == 0 (fallback tiles).
// Partition start (LBA) of the FAT partition, found from the MBR.
static unsigned long part_start;
static int sd_block_read(unsigned long lba, unsigned char *buf, int n) {
    (void)n;  // sd_read_block always reads a full 512-byte sector
    return sd_read_block(lba + part_start, buf);   // fat.c uses partition-relative LBA
}
static void scan_games(void) {
    char raw[16][13];
    char disp[16][13];
    const char *ptrs[16];
    int count = 0;
    dbg_log("sd: init (SPI0)...");
    if (sd_init() != 0) { dbg_log("sd: no card / timeout"); return; }
    dbg_log("sd: card ok");
    // Read the MBR and take the first partition's LBA start (entry at 0x1BE).
    unsigned char mbr[512];
    if (sd_read_block(0, mbr) != 0) { dbg_log("sd: MBR read failed"); return; }
    part_start = (unsigned long)(mbr[0x1BE + 8] |
                 ((unsigned long)mbr[0x1BE + 9] << 8) |
                 ((unsigned long)mbr[0x1BE + 10] << 16) |
                 ((unsigned long)mbr[0x1BE + 11] << 24));
    unsigned char bs[512];
    if (sd_read_block(part_start, bs) != 0) { dbg_log("sd: boot sector read failed"); return; }
    if (fat_init(bs, sd_block_read) != 0) { dbg_log("fat: init failed"); return; }
    if (fat_dir_read("games", raw, 16, &count) != 0) count = 0;
    for (int i = 0; i < count && i < 16; i++) { to_display(raw[i], disp[i]); ptrs[i] = disp[i]; }
    dbg_logdec("games found: ", count);
    for (int i = 0; i < count && i < 16; i++) dbg_log2("  ", disp[i]);
}

// Tiny formatting helpers for the fps line (no libc).
static int fmt_str(char *d, int n, const char *s)
{
    while (*s && n < 78) d[n++] = *s++;
    return n;
}
static int fmt_dec(char *d, int n, long v)
{
    char t[20];
    int k = 0;
    if (v < 0) { if (n < 78) d[n++] = '-'; v = -v; }
    do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k && n < 78) d[n++] = t[--k];
    return n;
}

void main(void)
{
    boot_ticks = read_cntpct();
#ifndef NO_MMU
    mmu_init();                     // caches on: drawing was Device-memory slow
#endif
    uart_init();
    uart_puts("\n[bootlogo] starting\n");

    sysboot_mark_at("entry", boot_ticks);
    fb_init();
    sysboot_mark("fb");

    uint32_t freq = read_cntfrq();
    uint64_t t0 = read_cntpct();

    // Paint the first logo frame before any slow init, so a later stall still
    // leaves something on screen (and the debug log shows where it stopped).
    boot_motion_prepare();
    dbg_log("pinstant " PI_BUILD_STAMP);
    if (fb) { dbg_logdec("fb ok: w=", width); dbg_logdec("      h=", height); dbg_logdec("      pages=", fb_pages()); }
    else    dbg_log("fb: mailbox FAILED");
    dbg_logdec("timer hz: ", freq);
    { unsigned long el; __asm__ volatile("mrs %0, CurrentEL" : "=r"(el)); dbg_logdec("exception level: EL", (long)(el >> 2)); }
#if DEV_AUTOREBOOT_S
    dbg_logdec("dev: auto-reboot every s: ", DEV_AUTOREBOOT_S);
#endif

    rng_begin();                    // agent C: hardware RNG warms up by itself (sys_random never waits for it)
    storage_kernel_init();          // EMMC2 card: probed from the main loop
    storage_set_busy_hook(boot_motion_poll); // suppress legacy logo before timed start
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);      // USB bring-up below can take a few s
#endif
    kbd_init();                     // PCIe -> xHCI -> hubs -> keyboards
    sysboot_mark("usb");
    sysdrive_kernel_init();         // USB keys found by kbd_init: SCSI bring-up from the loop
#if USE_AUDIO
    audio_init();   // HDMI0 audio; synchronized boot cue starts after SMP handover
#endif
    net_kernel_init();              // GENET + PHY; DHCP etc. run from the main loop
    wifi_kernel_init();             // arms only: bring-up runs from the loop once the system drive is up
    // The firmware leaves the ARM at whatever its DVFS picked (no cpufreq
    // driver here); ask for the board's max rate, as Circle's CPU throttle
    // code does (mailbox SET_CLOCK_RATE, clock id 3 = ARM).
    dbg_logdec("arm MHz now ", mbox_get_clock(MBOX_CLK_ARM) / 1000000);
#if ARM_MAX_CLOCK
    mbox_set_clock(MBOX_CLK_ARM, mbox_get_max_clock(MBOX_CLK_ARM));
    dbg_logdec("arm MHz set ", mbox_get_clock(MBOX_CLK_ARM) / 1000000);
#endif
    fb_hvs_init();                  // our own HVS display list (USE_HVS)
    dbg_log(fb_hvs_active() ? "present: HVS dlist flip" : "present: mailbox pan");
#if USE_V3D
    // GPU spike S-B: after USB + HVS, so a GPU hang can't block either and
    // the last debug line shows which step it was.
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    v3d_init();                     // the dashboard (src/ui) draws with it
    mdg_init();                     // pgl mini: the mini-dash's GPU memory, reserved before anything else takes the pool (mdg.h)
    sysboot_mark("v3d");
#endif
    bgsched_init();                 // agent F: GIC + EL2 timer for background ticks (self-tests, else off)
    smp_init();                     // agent F: SMP stage 1, cores 1-3 up and idle (USE_SMP; else nothing)
    smp_handover();                 // agent F: SMP stage 2 (USE_SMP=2): from here this thread runs on core 1, core 0 runs the chores
    boot_motion_start();           // renderer/audio ready, foreground after SMP handover
    storage_set_busy_hook(boot_motion_poll);
    dbg_log("init done");
#if DEBUG_OVERLAY && defined(DEBUG_HOLD_MS)
    // Dev: hold on the debug log (keys still polled + logged) so the KVM's
    // screenshots can read it before the slow full-screen redraws start.
    {
        unsigned int k;
        uint64_t hold = deadline_ms(DEBUG_HOLD_MS);
        while (!expired(hold)) {
            boot_motion_poll();
            kbd_poll(&k);
#if USE_AUDIO
            audio_pump();
#endif
#ifdef BOOT_WATCHDOG
            pi_watchdog_arm(15 << 16);
#endif
        }
    }
#endif
#if USE_VDEC
    vdec_selftest();                // agent H: decodes sys:/test/*.rvj if present (USE_VDEC=1 builds only)
#endif
    appthreads_boot_probe();        // no-op except in an explicit worker diagnostic build
    sysboot_run();                  // system/shell.json -> installed shell (returns for the built-in one)
    t0 = read_cntpct();             // built-in recovery/dashboard clock

    const long BOOT_MS = 0;   // the boot timeline already ran before recovery

    uint64_t fps_t0 = read_cntpct();
    int frames = 0;
    unsigned int keys = 0, last_keys = 0;
    uint64_t t_kbd = 0, t_draw = 0, t_pres = 0;   // ticks per fps window
    while (1) {
#if USE_REMOTE
        remote_foreground_poll(1);                   // only this idle loop may run a queued launch
#endif
        touchpad_foreground_frame();
        inputdev_settings_poll();
        os_settings_poll();
        uint64_t ta = read_cntpct();
        kbd_poll(&keys);
#if USE_AUDIO
        audio_pump();
#endif
        storage_kernel_frame();     // card hot-plug poll (cheap) + jobs
        appthreads_boot_probe();
        sysdrive_kernel_frame();    // USB system drive (agent E)
        sysboot_frame();            // tryboot: promote os/next once healthy
        rng_frame();                // agent C: fill the RNG pool from the FIFO (never waits)
        if (view_foreground) view_foreground();
        net_kernel_frame();         // RX ring, lwIP timers, HTTP (cheap per frame)
        wifi_kernel_frame();        // bounded per call (docs/wifi-design.md 8)
        t_kbd += read_cntpct() - ta;
        if (keys != last_keys) {        // show logical keys on the debug log
            static const char *names[] = { "UP", "DOWN", "LEFT", "RIGHT", "FIRE",
                                           "STRAFE", "TURN", "USE", "MENU", "ESC" };
            char line[80] = "keys:";
            int n = 5;
            for (int b = 0; b < 10; b++) {
                if (!(keys & (1u << b))) continue;
                line[n++] = ' ';
                for (const char *s = names[b]; *s && n < 78; s++) line[n++] = *s;
            }
            if (!keys) { const char *s = " none"; while (*s) line[n++] = *s++; }
            line[n] = 0;
            dbg_log(line);
            last_keys = keys;
        }
        uint64_t now = read_cntpct();
        frames++;
        if (now - fps_t0 >= 3ULL * freq) {   // frame rate on the debug overlay
            uint64_t dt = now - fps_t0;
            // label by the phase the window ended in (the first dash
            // window still contains a little logo time)
            // "fps x10" plus where a frame's time goes (ms x10 per frame)
            char line[80];
            int n = 0;
            const char *lab = (long)((now - t0) * 1000ULL / freq) < BOOT_MS ? "logo" : "dash";
            uint64_t div = (uint64_t)frames * freq;
            n = fmt_str(line, n, lab);
            n = fmt_str(line, n, " fps x10: ");
            n = fmt_dec(line, n, (long)(10ULL * frames * freq / dt));
            n = fmt_str(line, n, "  ms x10: draw ");
            n = fmt_dec(line, n, (long)(10000ULL * t_draw / div));
            n = fmt_str(line, n, " present ");
            n = fmt_dec(line, n, (long)(10000ULL * t_pres / div));
            n = fmt_str(line, n, " kbd ");
            n = fmt_dec(line, n, (long)(10000ULL * t_kbd / div));
            line[n] = 0;
            dbg_log(line);
            n = fmt_str(line, 0, "  arm MHz ");
            n = fmt_dec(line, n, mbox_get_clock(MBOX_CLK_ARM) / 1000000);
            n = fmt_str(line, n, "  temp C ");
            n = fmt_dec(line, n, mbox_get_temp() / 1000);
            n = fmt_str(line, n, "  throttled ");
            n = fmt_dec(line, n, mbox_get_throttled());
            line[n] = 0;
            dbg_log(line);
            fps_t0 = now; frames = 0; t_kbd = t_draw = t_pres = 0;
        }
        long ms = (long)(((now - t0) * 1000ULL) / freq);

#if USE_UI2
        if (ms >= BOOT_MS && dash2_frame(ms - BOOT_MS, keys)) {   // GPU dashboard: presents itself
            if (pgl_present_override && pgl_present_override != net_then_present) {
                ui2_present_next = pgl_present_override;
                pgl_present_override = net_then_present;
            }
            check_autoreboot();
#ifdef BOOT_WATCHDOG
            pi_watchdog_arm(15 << 16);
#endif
            continue;
        }
#endif
        ta = read_cntpct();
        static int recovery_display_started;
        if (!recovery_display_started) {
            recovery_display_started=1;
            boot_motion_cancel();
            storage_set_busy_hook(0);
            hvs_begin_recovery();
        }
        fb_begin_frame();
        {
            // No dashboard to run (not built in, or it couldn't start): the
            // recovery screen. Until the boot flow (sysboot.c) drives it with
            // the store download, it offers Restart and the remote tools.
            static recovery_state_t rs;
            static long rec_t0 = -1;
            if (rec_t0 < 0) {
                rec_t0 = ms;
                rs.reason = USE_UI2 ? RECOVERY_START_FAILED : RECOVERY_NO_DASHBOARD;
                rs.dl = RECOVERY_DL_IDLE;
                dbg_log(USE_UI2 ? "recovery: the dashboard couldn't start" : "recovery: no dashboard in this build");
            }
            if (recovery_frame(ms - rec_t0, keys, &rs) == RECOVERY_ACT_RESTART) {
                dbg_log("recovery: restart");
                pi_reboot();
            }
        }
        dbg_draw();
        net_kernel_idle();          // downloads use the time present() would wait
        uint64_t tb = read_cntpct();
        t_draw += tb - ta;
        fb_present();
        t_pres += read_cntpct() - tb;
        check_autoreboot();
#ifdef BOOT_WATCHDOG
        pi_watchdog_arm(15 << 16);   // feed the boot.S safety-net watchdog
#endif
    }
}
