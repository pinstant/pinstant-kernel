// loader.c - program loader + lifecycle: static-PIE ELF loading, program
// contexts, exit / suspend / resume / force-kill, teardown of everything the
// kernel owns for a program. See loader.h; the ABI table is in abi.c.
// PLATFORM_PLAN.md sections 6, 6a-6c. GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "audio.h"                  // agent H: ax_owner_hold at a suspend
#include "loader.h"
#include "safestop.h"
#include "loader_int.h"
#include "loader_layout.h"
#include "games.h"
#include "storage_int.h"
#include "kernel.h"
#include "dbg.h"
#include "sysui.h"
#include "engset.h"                 // engine settings (the mini-dash row)
#include "mmu.h"
#include "suspend.h"
#include "liveview.h"
#include "scrsave.h"
#include "guest.h"
#include "applife.h"
#include "watch.h"
#include "toast.h"
#include "vinput.h"
#include "pointer.h"
#include "appthreads.h"
#include "launch_cover.h"

// ------------------------------------------------------------- contexts ---
// ctx_switch(save, load): save callee-saved state into *save, load *load.
// A new context starts in ctx_trampoline with x19 = the program.
__asm__(
    ".text\n"
    ".global ctx_switch\n"
    ".type ctx_switch, %function\n"
    "ctx_switch:\n"
    "    mov x9, sp\n"
    "    stp x19, x20, [x0, #0]\n"
    "    stp x21, x22, [x0, #16]\n"
    "    stp x23, x24, [x0, #32]\n"
    "    stp x25, x26, [x0, #48]\n"
    "    stp x27, x28, [x0, #64]\n"
    "    stp x29, x30, [x0, #80]\n"
    "    str x9,       [x0, #96]\n"
    "    stp d8,  d9,  [x0, #104]\n"
    "    stp d10, d11, [x0, #120]\n"
    "    stp d12, d13, [x0, #136]\n"
    "    stp d14, d15, [x0, #152]\n"
    "    ldp x19, x20, [x1, #0]\n"
    "    ldp x21, x22, [x1, #16]\n"
    "    ldp x23, x24, [x1, #32]\n"
    "    ldp x25, x26, [x1, #48]\n"
    "    ldp x27, x28, [x1, #64]\n"
    "    ldp x29, x30, [x1, #80]\n"
    "    ldr x9,       [x1, #96]\n"
    "    ldp d8,  d9,  [x1, #104]\n"
    "    ldp d10, d11, [x1, #120]\n"
    "    ldp d12, d13, [x1, #136]\n"
    "    ldp d14, d15, [x1, #152]\n"
    "    mov sp, x9\n"
    "    ret\n"
    ".size ctx_switch, . - ctx_switch\n"
    ".global ctx_trampoline\n"
    ".type ctx_trampoline, %function\n"
    "ctx_trampoline:\n"
    "    mov x0, x19\n"
    "    mov x29, #0\n"
    "    bl  prog_main\n"
    "1:  b 1b\n"
    ".size ctx_trampoline, . - ctx_trampoline\n");

void ctx_switch(struct ctx *save, const struct ctx *load);
void ctx_trampoline(void);

struct prog progs[SLOT_COUNT];
struct prog *cur;                         // program whose ABI calls are running

static const struct {
    uint64_t base, size;
} slot_mem[SLOT_COUNT] = {
    { 0x80000000ULL, 0x40000000ULL },     // game
    { 0xC0000000ULL, 0x2C000000ULL },     // shell (704 MB)
    { 0xEC000000ULL, 0x0E000000ULL },     // screensaver / modal app over the frozen shell (224 MB)
    { 0xFA000000ULL, 0x02000000ULL },     // microapp over the mini-dash (32 MB, up to the peripherals)
    { 0x14000000ULL, 0x02000000ULL },     // background microapp 0 (32 MB, bgsched.c)
    { 0x16000000ULL, 0x02000000ULL },     // background microapp 1
};

#define ENTRY_STACK  LOADER_ENTRY_STACK

int loader_abi_supported(int major) { return abi_get_table((uint32_t)major, 0) != 0; }

// ------------------------------------------------------------- caches ---
void cache_clean_range(const void *p, size_t n)
{
    uintptr_t a = (uintptr_t)p & ~63UL, e = (uintptr_t)p + n;
    for (; a < e; a += 64) __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
void cache_invalidate_range(void *p, size_t n)
{
    uintptr_t a = (uintptr_t)p & ~63UL, e = (uintptr_t)p + n;
    for (; a < e; a += 64) __asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
void cache_sync_code(const void *p, size_t n)
{
    uintptr_t a = (uintptr_t)p & ~63UL, e = (uintptr_t)p + n;
    for (uintptr_t x = a; x < e; x += 64) __asm__ volatile("dc cvau, %0" : : "r"(x) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    // Reloads reuse virtual/physical app addresses on all worker cores.
    // Invalidate their instruction caches too, after publishing the new bytes.
    __asm__ volatile("ic ialluis; dsb ish; isb" ::: "memory");
}

// ---------------------------------------------------------------- ELF ---
#define PT_LOAD    1
#define PT_DYNAMIC 2
#define PT_NOTE    4
#define DT_NULL    0
#define DT_RELA    7
#define DT_RELASZ  8
#define DT_RELAENT 9
#define DT_RELR    36
#define R_AARCH64_NONE     0
#define R_AARCH64_RELATIVE 1027

typedef struct { uint8_t ident[16]; uint16_t type, machine; uint32_t version; uint64_t entry, phoff, shoff;
                 uint32_t flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Elf64_Ehdr;
typedef struct { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; } Elf64_Phdr;
typedef struct { int64_t tag; uint64_t val; } Elf64_Dyn;
typedef struct { uint64_t offset, info; int64_t addend; } Elf64_Rela;

// Manifest "suspend" of an installed program: PIN_SUSPEND_* (default image).
static int manifest_suspend_mode(const char *id)
{
    static game_info_t info;                         // big: off the stack
    int i = id ? games_find(id) : -1;
    if (i < 0 || games_internal(i, &info, 0, 0, 0)) return PIN_SUSPEND_IMAGE;
    if (!strcmp(info.suspend, "none")) return PIN_SUSPEND_NONE;
    if (!strcmp(info.suspend, "state")) return PIN_SUSPEND_STATE;
    return PIN_SUSPEND_IMAGE;
}

static int fail(char *err, size_t es, int code, const char *msg)
{
    snprintf(err, es, "%s", msg);
    return code;
}

static int read_at(FIL *f, uint64_t off, void *buf, uint64_t n)
{
    UINT br;
    if (f_lseek(f, off) != FR_OK) return -1;
    uint8_t *p = buf;
    while (n) {
        UINT k = n > (64u << 20) ? (64u << 20) : (UINT)n;
        if (f_read(f, p, k, &br) != FR_OK || br != k) return -1;
        p += k; n -= k;
        st_busy_tick();
    }
    return 0;
}

// Load into slot s. Fills p->entry, image/heap ranges.
static int load_elf(struct prog *p, const char *path, char *err, size_t es)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return fail(err, es, -5, "can't open game program");
    Elf64_Ehdr eh;
    int r = -2;
    Elf64_Phdr *ph = 0;
    if (read_at(&f, 0, &eh, sizeof eh)) { r = fail(err, es, -5, "read error"); goto out; }
    if (memcmp(eh.ident, "\177ELF", 4) || eh.ident[4] != 2 || eh.ident[5] != 1 ||
        eh.machine != 183 || eh.type != 3 /* ET_DYN */ || eh.phentsize != sizeof(Elf64_Phdr) ||
        eh.phnum == 0 || eh.phnum > 32) { r = fail(err, es, -2, "not an AArch64 static-PIE ELF"); goto out; }
    ph = malloc(sizeof(Elf64_Phdr) * eh.phnum);
    if (!ph || read_at(&f, eh.phoff, ph, sizeof(Elf64_Phdr) * eh.phnum)) { r = fail(err, es, -5, "read error"); goto out; }

    uint64_t lo = ~0ULL, hi = 0;
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_LOAD) continue;
        if (ph[i].filesz > ph[i].memsz) { r = fail(err, es, -2, "bad segment"); goto out; }
        if (ph[i].vaddr < lo) lo = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > hi) hi = ph[i].vaddr + ph[i].memsz;
    }
    if (lo != 0 || hi == 0) { r = fail(err, es, -2, "ELF must be linked at 0"); goto out; }
    uint64_t img, heap_offset;
    if (loader_layout(p->size, hi, &img, &heap_offset)) { r = fail(err, es, -3, "program too big"); goto out; }
    uint8_t *base = (uint8_t *)(uintptr_t)p->base;
    // Clear the image AND the entry stack before switching SP. Game-slot
    // access tracking clears AF in 2 MiB blocks. If image ends near a block
    // boundary, the entry stack may be in a different, untouched block.
    // Taking an AF fault after switching to that stack recursively faults
    // in af_entry's first register save. Touch it on the kernel stack now.
    memset(base, 0, heap_offset);                    // bss, gaps, entry stack
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_LOAD || !ph[i].filesz) continue;
        if (read_at(&f, ph[i].offset, base + ph[i].vaddr, ph[i].filesz)) { r = fail(err, es, -5, "read error"); goto out; }
    }
    // the Pinstant note: ABI major + size the game needs
    int note_ok = 0;
    for (int i = 0; i < eh.phnum && !note_ok; i++) {
        if (ph[i].type != PT_NOTE || ph[i].vaddr + ph[i].filesz > img) continue;
        uint8_t *n = base + ph[i].vaddr, *e = n + ph[i].filesz;
        while (n + 12 <= e) {
            uint32_t namesz = *(uint32_t *)n, descsz = *(uint32_t *)(n + 4), type = *(uint32_t *)(n + 8);
            uint8_t *name = n + 12, *desc = name + ((namesz + 3) & ~3u);
            if (desc + descsz > e) break;
            if (namesz == 9 && !memcmp(name, "Pinstant", 9) && type == PIN_NOTE_TYPE_ABI &&
                descsz >= sizeof(struct pin_elf_note_desc)) {
                const struct pin_elf_note_desc *d = (const void *)desc;
                if (!abi_get_table(d->abi_major, d->abi_min_size)) {
                    snprintf(err, es, "needs ABI %u (size %u): not served", d->abi_major, d->abi_min_size);
                    r = -4;
                    goto out;
                }
                p->abi_major = d->abi_major;
                note_ok = 1;
                break;
            }
            n = desc + ((descsz + 3) & ~3u);
        }
    }
    if (!note_ok) { r = fail(err, es, -2, "no Pinstant ABI note"); goto out; }
    // relocations (R_AARCH64_RELATIVE only)
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_DYNAMIC) continue;
        Elf64_Dyn *dyn = (Elf64_Dyn *)(base + ph[i].vaddr);
        uint64_t rela = 0, relasz = 0, relaent = sizeof(Elf64_Rela);
        for (; (uint8_t *)dyn < base + img && dyn->tag != DT_NULL; dyn++) {
            if (dyn->tag == DT_RELA) rela = dyn->val;
            else if (dyn->tag == DT_RELASZ) relasz = dyn->val;
            else if (dyn->tag == DT_RELAENT) relaent = dyn->val;
            else if (dyn->tag == DT_RELR) { r = fail(err, es, -2, "RELR relocations not supported"); goto out; }
        }
        if (relaent != sizeof(Elf64_Rela) || rela + relasz > img) { r = fail(err, es, -2, "bad relocation table"); goto out; }
        for (uint64_t k = 0; k < relasz / sizeof(Elf64_Rela); k++) {
            Elf64_Rela *rl = (Elf64_Rela *)(base + rela) + k;
            uint32_t t = (uint32_t)rl->info;
            if (t == R_AARCH64_NONE) continue;
            if (t != R_AARCH64_RELATIVE || rl->offset + 8 > img) { r = fail(err, es, -2, "unsupported relocation"); goto out; }
            uint64_t v = p->base + (uint64_t)rl->addend;
            memcpy(base + rl->offset, &v, 8);
        }
    }
    if (eh.entry >= img) { r = fail(err, es, -2, "bad entry point"); goto out; }
    cache_sync_code(base, img);
    p->entry = p->base + eh.entry;
    p->image_size = img;
    p->stack_top = p->base + heap_offset;
    p->heap_base = p->stack_top;
    p->heap_size = p->base + p->size - p->heap_base;
    r = 0;
out:
    free(ph);
    f_close(&f);
    return r;
}

// PIN_LAUNCH_F_CHECK: what load_elf would refuse, read from the file only
// (the running dashboard stays loaded): header, segments, the game slot's
// size, the Pinstant ABI note. 0 = it would load, else load_elf's codes.
int loader_check_elf(const char *path, char *err, size_t es)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return fail(err, es, -5, "can't open game program");
    Elf64_Ehdr eh;
    Elf64_Phdr *ph = 0;
    uint8_t *note = 0;
    int r = -2;
    if (read_at(&f, 0, &eh, sizeof eh)) { r = fail(err, es, -5, "read error"); goto out; }
    if (memcmp(eh.ident, "\177ELF", 4) || eh.ident[4] != 2 || eh.ident[5] != 1 ||
        eh.machine != 183 || eh.type != 3 || eh.phentsize != sizeof(Elf64_Phdr) ||
        eh.phnum == 0 || eh.phnum > 32) { r = fail(err, es, -2, "not an AArch64 static-PIE ELF"); goto out; }
    ph = malloc(sizeof(Elf64_Phdr) * eh.phnum);
    if (!ph || read_at(&f, eh.phoff, ph, sizeof(Elf64_Phdr) * eh.phnum)) { r = fail(err, es, -5, "read error"); goto out; }
    uint64_t lo = ~0ULL, hi = 0;
    for (int i = 0; i < eh.phnum; i++) {
        if (ph[i].type != PT_LOAD) continue;
        if (ph[i].filesz > ph[i].memsz) { r = fail(err, es, -2, "bad segment"); goto out; }
        if (ph[i].vaddr < lo) lo = ph[i].vaddr;
        if (ph[i].vaddr + ph[i].memsz > hi) hi = ph[i].vaddr + ph[i].memsz;
    }
    if (lo != 0 || hi == 0) { r = fail(err, es, -2, "ELF must be linked at 0"); goto out; }
    uint64_t img, heap_offset;
    if (loader_layout(slot_mem[SLOT_GAME].size, hi, &img, &heap_offset)) { r = fail(err, es, -3, "program too big"); goto out; }
    if (eh.entry >= img) { r = fail(err, es, -2, "bad entry point"); goto out; }
    int note_ok = 0;
    for (int i = 0; i < eh.phnum && !note_ok; i++) {
        if (ph[i].type != PT_NOTE || !ph[i].filesz || ph[i].filesz > 4096) continue;
        free(note);
        note = malloc(ph[i].filesz);
        if (!note || read_at(&f, ph[i].offset, note, ph[i].filesz)) { r = fail(err, es, -5, "read error"); goto out; }
        uint8_t *n = note, *e = note + ph[i].filesz;
        while (n + 12 <= e) {
            uint32_t namesz = *(uint32_t *)n, descsz = *(uint32_t *)(n + 4), type = *(uint32_t *)(n + 8);
            uint8_t *name = n + 12, *desc = name + ((namesz + 3) & ~3u);
            if (desc + descsz > e) break;
            if (namesz == 9 && !memcmp(name, "Pinstant", 9) && type == PIN_NOTE_TYPE_ABI &&
                descsz >= sizeof(struct pin_elf_note_desc)) {
                struct pin_elf_note_desc d;
                memcpy(&d, desc, sizeof d);
                if (!abi_get_table(d.abi_major, d.abi_min_size)) {
                    snprintf(err, es, "needs ABI %u (size %u): not served", d.abi_major, d.abi_min_size);
                    r = -4;
                    goto out;
                }
                note_ok = 1;
                break;
            }
            n = desc + ((descsz + 3) & ~3u);
        }
    }
    r = note_ok ? 0 : fail(err, es, -2, "no Pinstant ABI note");
out:
    free(note);
    free(ph);
    f_close(&f);
    return r;
}

// ---------------------------------------------------------- lifecycle ---
void prog_main(struct prog *p);

// First code on the program's context: enter the ELF.
void prog_main(struct prog *p)
{
    typedef int (*entry_t)(const struct pin_boot *);
    if (!strcmp(p->id, "org.pinstant.ruffle")) st_log("ruffle loader: prog_main enter");
    int code = ((entry_t)(uintptr_t)p->entry)(&p->boot);
    // _pin_start only returns if it could not get the ABI (or a bare game)
    prog_exit(p, code);
}

void prog_exit(struct prog *p, int code)
{
    appthreads_stop(p);
    p->exit_code = code;
    p->state = PROG_EXITED;
    ctx_switch(&p->ctx, p->ret);
    for (;;) ;                                       // never resumed
}

#define SUSPEND_GRACE_MS 1000

// Is the event at evq index i still waiting to be read?
static int ev_pending(const struct prog *p, int i)
{
    if (i < 0) return 0;
    int used = (p->evt - p->evh + PROG_EVQ) % PROG_EVQ;
    return (i - p->evh + PROG_EVQ) % PROG_EVQ < used;
}

// Called from ABI pause points (present/vsync/yield/event_poll) on the
// program's context: handles pending suspend / kill requests.
void prog_pause_point(struct prog *p)
{
    watch_pause_point(p);                            // heartbeat (watch.c)
    safestop_pause_point(p);                         // a stop that was asked for starts here (safestop_sys.c)
    if (p->kill_req) prog_exit(p, -9);
    if (p->quit_deadline && st_ms() > p->quit_deadline) {
        st_log("loader: %s did not quit in time: killed", p->id);
        prog_exit(p, -9);
    }
    if (appthreads_owned(p)) { p->suspend_req = 0; p->susp_phase = 0; }
    if (p->suspend_req && !p->susp_phase) {
        // Phase 1: tell the program and let it run, so it flushes its saves
        // BEFORE the freeze (it may never be resumed).
        p->suspend_req = 0;
        int before = p->evt;
        abi_event_push(p, PIN_EV_SUSPENDING_DRAFT, 0, 0);
        p->susp_evidx = p->evt != before ? before : -1;
        p->susp_phase = 1;
        p->susp_deadline = st_ms() + SUSPEND_GRACE_MS;
    }
    if (p->susp_phase == 1 && !ev_pending(p, p->susp_evidx)) {
        p->susp_phase = 2;                           // taken: freeze after its next frame
        p->susp_vbl = abi_vblanks();
    }
    if (p->susp_phase && ((p->susp_phase == 2 && abi_vblanks() != p->susp_vbl) || st_ms() > p->susp_deadline)) {
        if (p->susp_phase == 1) st_log("loader: %s did not take SUSPENDING in time: frozen anyway", p->id);
        else st_log("loader: %s frozen %llu ms after SUSPENDING", p->id,
                    (unsigned long long)(st_ms() + SUSPEND_GRACE_MS - p->susp_deadline));
        p->susp_phase = 0;
        p->state = PROG_SUSPENDED;
        p->t_frozen_us = abi_prog_time_us(p);
#if USE_AUDIO
        ax_owner_hold(p, 1);                         // agent H: its voices wait, in place (rings stay in its RAM)
#endif
        ctx_switch(&p->ctx, p->ret);                 // returns on resume (from RAM, or restored from the card)
#if USE_AUDIO
        ax_owner_hold(p, 0);
#endif
        p->state = PROG_RUNNING;
        cur = p;
        abi_display_restore(p);
        p->last_input_ms = 0;                        // a suspend request needs a new press
        abi_event_push(p, PIN_EV_RESUMED_DRAFT, 0, p->resumed_value);
        p->resumed_value = 0;
    }
}

// agent D (scrsave.c background tick): a guest steps aside from its own
// pause point; loader_run_prog returns LOADER_PARKED to whoever ran it and
// loader_guest_continue runs it on from here.
void prog_park(struct prog *p)
{
    appthreads_pause(p);
    p->state = PROG_PARKED;
    ctx_switch(&p->ctx, p->ret);
    p->state = PROG_RUNNING;
    cur = p;
    appthreads_resume(p);
    watch_pause_point(p);                            // at a pause point: its normal limit, not the start-up grace (agent A)
}

// Run p until it exits or suspends. Returns exit code / LOADER_SUSPENDED.
int loader_run_prog(struct prog *p)
{
    struct prog *prev = cur;
    struct ctx here;                                 // where exit/suspend come back to
    struct ctx *prev_ret = p->ret;
    p->ret = &here;
    cur = p;
    p->state = PROG_RUNNING;
    p->persisted = 0;                                // it moves on from any snapshot
    if (!strcmp(p->id, "org.pinstant.ruffle")) st_log("ruffle loader: watch_enter");
    watch_enter(p);                                  // the app watcher (watch.c): a hang comes back as PROG_HUNG
    const struct ctx *go = &p->ctx;
    for (;;) {
        if (!strcmp(p->id, "org.pinstant.ruffle")) st_log("ruffle loader: ctx_switch");
        ctx_switch(&here, go);
        if (p->state != PROG_HUNG) break;
        if (watch_handle_hung(p)) {                  // Wait: carry on exactly where it was stopped
            p->state = PROG_RUNNING;
            cur = p;
            go = watch_resume_ctx();
            continue;
        }
        p->exit_code = LOADER_HUNG;                  // Close: torn down like a force-quit
        p->state = PROG_EXITED;
        break;
    }
    if (p->state != PROG_PARKED) appthreads_stop(p);
    watch_leave(p);
    p->ret = prev_ret;
    cur = prev;
    if (p->state == PROG_PARKED) return LOADER_PARKED;   // agent D: nothing of it goes; loader_guest_continue
    if (p->slot == SLOT_SHELL) scrsave_shell_gone();    // agent D: a screensaver parked under it goes too
    vinput_owner_gone(p);                            // agent F: its virtual devices let go (exit, crash, close, suspend)
    if (p->state != PROG_SUSPENDED) pointer_owner_gone(p);   // agent F: its OS pointer goes
    if (p->state == PROG_SUSPENDED) {
        // agent D: keep its last picture (the dashboard's morph, the still
        // beside the snapshot) while its planes are still the main planes
        if (p->slot == SLOT_GAME) liveview_capture(suspend_key(p), abi_display_owned(p));
        // to the card as well (docs/suspend-design.md), while its last frame
        // is still on screen under the progress panel
        int write_failed = 0;
        if (p->slot == SLOT_GAME && p->susp_mode != PIN_SUSPEND_NONE && !p->susp_ram && (write_failed = suspend_persist(p)) != 0)
            st_log("loader: %s stays suspended in RAM only", p->id);
        p->susp_ram = 0;
        abi_display_save_and_release(p);
        safestop_game_frozen(p, write_failed);       // a stop waiting for this game goes on (or asks, if the write failed)
        return LOADER_SUSPENDED;
    }
    int code = p->exit_code;
    if (p->slot >= SLOT_SAVER) guest_hide(p);      // agent F: the window goes before the teardown
    if (p->slot == SLOT_GAME) suspend_delete(suspend_key(p));   // ended: its snapshot is stale
    abi_teardown(p);
    p->state = PROG_FREE;
    safestop_game_exited(p);                         // a stop waiting for this game to close goes on
    return code;
}

// Shell from an explicit folder (system drive, 3a; agent E): set by
// loader_shell_session_dir, used instead of the card registry.
static struct { const char *dir, *save, *entry; uint64_t perms; } sys_shell;

static int start(int slot, const char *id, const char *game_dir, const char *save_dir,
                 const char *entry, char *err, size_t es,
                 const char *args, uint32_t launch_reason, int last_exit, const char *last_app)
{
    struct prog *p = &progs[slot];
    if (p->state != PROG_FREE) return fail(err, es, -6, "slot busy (a suspended game must be quit first)");
    memset(p, 0, sizeof *p);
    p->slot = slot;
    p->base = slot_mem[slot].base;
    p->size = slot_mem[slot].size;
    snprintf(p->id, sizeof p->id, "%s", id);
    snprintf(p->game_dir, sizeof p->game_dir, "%s", game_dir);
    snprintf(p->save_dir, sizeof p->save_dir, "%s", save_dir);
    const struct loader_engine_req *er = engine_req;
    engine_req = 0;
    if (slot == SLOT_GAME) {                         // suspend opt-out: the stricter manifest wins
        int m = manifest_suspend_mode(id);
        if (er && er->game_id) { int gm = manifest_suspend_mode(er->game_id); if (gm == PIN_SUSPEND_NONE) m = gm; }
        p->susp_mode = m;
    }
    char path[200];
    snprintf(path, sizeof path, "%s/%s", er ? er->engine_dir : game_dir, entry);
    snprintf(p->elf_path, sizeof p->elf_path, "%s", path);
    if (slot == SLOT_GAME) mmu_track_reset();       // which 2 MB blocks it touches (suspend to disk)
    uint64_t t0 = st_ms();
    if(slot==SLOT_GAME)launch_cover_begin(p,er?er->game_id:id);
    int r = load_elf(p, path, err, es);
    if (r) { launch_cover_abort(p);memset(p, 0, sizeof *p); return r; }
    st_log("loader: %s loaded %lluK in %llu ms, heap %lluM", id, (unsigned long long)(p->image_size >> 10),
           (unsigned long long)(st_ms() - t0), (unsigned long long)(p->heap_size >> 20));
    // boot block + argv
    p->argv_store[0] = p->id;
    p->argv_store[1] = 0;
    p->boot.magic = PIN_BOOT_MAGIC;
    p->boot.size = sizeof p->boot;
    p->boot.abi_major_min = 1;
    p->boot.abi_major_max = 1;
    p->boot.get_abi = abi_get_abi;
    p->boot.argc = 1;
    p->boot.argv = p->argv_store;
    p->boot.game_id = p->id;
    int gi = games_find(id);
    int type = 0;
    uint64_t perms = 0;
    if (gi >= 0) games_internal(gi, 0, 0, &type, &perms);
    if (slot == SLOT_SHELL && sys_shell.dir) { type = 1; perms = sys_shell.perms; }   // agent E
    p->app_type = type == 1 ? PIN_APP_SHELL : type == 2 ? PIN_APP_ENGINE : type == 3 ? PIN_APP_APP : PIN_APP_GAME;
    if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: engine metadata start");
    if (p->app_type == PIN_APP_ENGINE) {
        // 6d: an engine sees the game's folders as GAME/SAVE and its own as
        // ENGINE/ENGINE_SAVE; started on its own, GAME/SAVE are its own too.
        snprintf(p->engine_dir, sizeof p->engine_dir, "%s", er ? er->engine_dir : game_dir);
        snprintf(p->engine_save_dir, sizeof p->engine_save_dir, "%s", er ? er->engine_save_dir : save_dir);
        if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: engine save mkdir");
        st_mkdir_p(p->engine_save_dir);
        if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: engine save mkdir done");
        if (er) {
            struct pin_engine_launch *L = &p->elaunch;
            L->size = sizeof *L;
            L->format_api = er->format_api;
            snprintf(p->eformat, sizeof p->eformat, "%s", er->format);
            snprintf(p->egame_id, sizeof p->egame_id, "%s", er->game_id);
            L->format = p->eformat;
            L->game_id = p->egame_id;
            L->game_version = er->game_version;
            int nc = er->n_content > 16 ? 16 : er->n_content;
            for (int k = 0; k < nc; k++) {
                snprintf(p->econtent_buf[k], sizeof p->econtent_buf[k], "%s", er->content[k]);
                p->econtent[k] = p->econtent_buf[k];
            }
            p->econtent[nc] = 0;
            L->content_count = (uint32_t)nc;
            L->content = p->econtent;
            char mp[200];
            size_t ml = 0;
            snprintf(mp, sizeof mp, "%s/manifest.json", game_dir);
            if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: manifest read");
            char *mj = st_read_file(mp, 256 * 1024, &ml);   // NUL-terminated by st_read_file
            if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: manifest read done %llu", (unsigned long long)ml);
            L->manifest_json = "{}";
            L->manifest_len = 2;
            uint64_t need = (ml + 1 + 0xFFFF) & ~0xFFFFULL;
            if (mj && need < p->heap_size / 2) {
                // at the top of the slot, not in the kernel heap: the engine may
                // keep the pointer, and a suspend snapshot restores the slot only
                p->heap_size -= need;
                char *dst = (char *)(uintptr_t)(p->base + p->size - need);
                if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: top-slot manifest copy");
                memcpy(dst, mj, ml + 1);
                if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: manifest copy done");
                L->manifest_json = dst;
                L->manifest_len = (uint32_t)ml;
            }
            free(mj);
            p->boot.engine = L;
        }
    }
    // privileged permissions: shells get what they ask for; apps (rc7) only
    // "net"; games and engines none.
    p->perms = p->app_type == PIN_APP_SHELL ? perms : p->app_type == PIN_APP_APP ? (perms & PIN_PERM_NET) : 0;
    if (slot >= SLOT_SAVER) p->perms = perms & PIN_PERM_NET;   // screensavers, modal apps, microapps: the network, nothing else
    p->boot.app_type = (uint32_t)p->app_type;
    p->boot.permissions = p->perms;
    p->boot.launch_reason = launch_reason;
    p->boot.last_exit_code = last_exit;
    if (last_app && last_app[0]) {
        snprintf(p->last_app, sizeof p->last_app, "%s", last_app);
        p->boot.last_app_id = p->last_app;
    }
    if (args && args[0]) {
        snprintf(p->args, sizeof p->args, "%s", args);
        p->argv_store[1] = p->args;
        p->argv_store[2] = 0;
        p->boot.argc = 2;
    }
    if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: abi_prog_init");
    abi_prog_init(p);
    if (!strcmp(id, "org.pinstant.ruffle")) st_log("ruffle loader: abi_prog_init done");
    // fresh context on the entry stack
    memset(&p->ctx, 0, sizeof p->ctx);
    p->ctx.x[0] = (uint64_t)(uintptr_t)p;           // x19
    p->ctx.x[11] = (uint64_t)(uintptr_t)ctx_trampoline;   // x30
    p->ctx.sp = p->stack_top & ~15ULL;
    return 0;
}

const struct loader_engine_req *engine_req;

int loader_run(const char *id, const char *game_dir, const char *save_dir,
               const char *entry, int abi_major, char *err, size_t errsz)
{
    if (!loader_abi_supported(abi_major)) return fail(err, errsz, -4, "ABI not supported");
    struct prog *g = &progs[SLOT_GAME];
    const struct loader_engine_req *er = engine_req;
    const char *key = er ? er->game_id : id;
    if (g->state == PROG_SUSPENDED) {
        if (!strcmp(suspend_key(g), key)) {          // the same game: it continues
            engine_req = 0; launch_args = 0;
            launch_cover_resume(g,key);              // agent D: its last frame, not the artwork
            return loader_run_prog(g);
        }
        if (!g->persisted) return fail(err, errsz, -6, "quit the suspended game first");
        loader_kill_suspended();                     // it is on the card: free the slot
    }
    if (suspend_exists(key)) launch_cover_resume(g,key);   // agent D: the still stored beside the snapshot
    else launch_cover_begin(g,key);
    if (suspend_exists(key)) {                       // suspended to the card: restore it
        char rerr[96];
        engine_req = 0;
        if (suspend_restore(g, key, rerr, sizeof rerr) == 0) {
            launch_args = 0;
            return loader_run_prog(g);
        }
        st_log("loader: can't resume %s (%s): starting it fresh", key, rerr);
        suspend_delete(key);
        engine_req = er;
    }
    int r = start(SLOT_GAME, id, game_dir, save_dir, entry, err, errsz, launch_args, PIN_LAUNCH_NORMAL, 0, 0);
    launch_args = 0;
    if (r) { launch_cover_abort(g); return r; }
    return loader_run_prog(&progs[SLOT_GAME]);
}

// The suspended game: the one frozen in RAM, else the newest on the card.
const char *loader_suspended_id(void)
{
    if (progs[SLOT_GAME].state == PROG_SUSPENDED) return suspend_key(&progs[SLOT_GAME]);
    return suspend_latest();
}

int loader_launch_blocked(const char *id)
{
    const struct prog *g = &progs[SLOT_GAME];
    return g->state == PROG_SUSPENDED && !g->persisted && strcmp(suspend_key(g), id);
}

// Before a launch from the shell: see applife_switch_plan. 0 = go ahead,
// 1 = go ahead (something was drawn: the progress card or the quit), else
// PIN_E_NOSUSPEND (ask the player first).
int loader_make_room(const char *id, int quit_ok)
{
    struct prog *g = &progs[SLOT_GAME];
    struct applife_switch s = {0};
    s.resident = g->state == PROG_SUSPENDED;
    s.same = s.resident && !strcmp(suspend_key(g), id);
    s.persisted = g->persisted;
    s.susp_mode = g->susp_mode;
    s.quit_ok = quit_ok;
    int did = 0;
    for (;;) {
        switch (applife_switch_plan(&s)) {
        case SWITCH_GO: return did;
        case SWITCH_PERSIST:
            st_log("loader: launching %s: suspending %s to the card first", id, g->id);
            did = 1;
            if (suspend_persist(g) == 0) s.persisted = 1;   // the progress card shows meanwhile
            else s.persist_failed = 1;
            continue;
        case SWITCH_QUIT:
            st_log("loader: launching %s: quitting %s (it can't be suspended)", id, g->id);
            loader_quit_suspended(APPLIFE_QUIT_GRACE_MS);
            return 1;
        default:
            st_log("loader: launching %s: %s can't be suspended (%s)", id, g->id,
                   g->susp_mode == PIN_SUSPEND_NONE ? "opted out" : "no space or the snapshot failed");
            return PIN_E_NOSUSPEND_K;
        }
    }
}

// The game held in RAM (hold Home) to the card now: 0 ok (or already
// there), 1 none in RAM, -1 can't (opted out, no space, failed).
// The resident game and a launch of id, without doing anything (applife_switch_plan
// as if the snapshot would be written): 0 fine (it would be suspended to the card
// first, or nothing is in the way), PIN_E_NOSUSPEND_K it can't be.
int loader_make_room_check(const char *id)
{
    const struct prog *g = &progs[SLOT_GAME];
    struct applife_switch s = {0};
    s.resident = g->state == PROG_SUSPENDED;
    s.same = s.resident && !strcmp(suspend_key(g), id);
    s.persisted = g->persisted;
    s.susp_mode = g->susp_mode;
    // (suspend_room: 0 = there is room. The test was the wrong way round, so a game held in memory that could
    // be written to the card was reported as "can't be suspended".)
    return applife_switch_would_ask(&s, s.resident && !s.same && !s.persisted ? suspend_room(g) : 0) ? PIN_E_NOSUSPEND_K : 0;
}

int loader_suspend_to_card(void)
{
    struct prog *g = &progs[SLOT_GAME];
    if (g->state != PROG_SUSPENDED) return 1;
    if (g->persisted) return 0;
    if (g->susp_mode == PIN_SUSPEND_NONE) return -1;
    return suspend_persist(g) == 0 ? 0 : -1;
}

int loader_resume(void)
{
    struct prog *p = &progs[SLOT_GAME];
    if (p->state == PROG_SUSPENDED) { launch_cover_resume(p, suspend_key(p)); return loader_run_prog(p); }   // agent D
    const char *key = suspend_latest();              // from the card (games_launch restores it)
    if (!key) return -1;
    char k[72];
    snprintf(k, sizeof k, "%s", key);
    return games_launch(k);
}

void loader_kill_suspended(void)
{
    struct prog *p = &progs[SLOT_GAME];
    if (p->state != PROG_SUSPENDED) return;
    st_log("loader: killing suspended %s", p->id);
    abi_teardown(p);                                 // never runs again
    p->state = PROG_FREE;
}

// --------------------------------------------------------- shell mode ---
// A shell (manifest "type":"shell") runs in the shell slot. app_launch()
// records the request and ends the shell; the session loop runs the app in
// the game slot and starts the shell again with the result. One program in
// memory at a time, except a suspended game (game slot) under the shell.
static struct { int pending; char id[72]; char args[128]; int resume; } req;
const char *launch_args;

int loader_request_pending(void) { return req.pending; }
int loader_request_launch(const char *id, const char *args)
{
    if (req.pending) return -1;
    snprintf(req.id, sizeof req.id, "%s", id);
    snprintf(req.args, sizeof req.args, "%s", args ? args : "");
    req.resume = 0;
    req.pending = 1;
    return 0;
}
int loader_request_resume(void)
{
    if (req.pending || !loader_suspended_id()) return -1;
    req.resume = 1;
    req.pending = 1;
    return 0;
}

int loader_shell_session(const char *shell_id, char *err, size_t es)
{
    uint32_t reason = PIN_LAUNCH_NORMAL;
    int last_exit = 0, crashes = 0;
    char last_app[72] = "";
    static uint64_t hangs[3];                        // when the shell last stopped responding (watch.c)
    for (;;) {
        char gdir[128], sdir[128];
        snprintf(gdir, sizeof gdir, PIN_GAMES "/%s", shell_id);
        snprintf(sdir, sizeof sdir, PIN_SAVES "/%s", shell_id);
        const char *entry = "game.elf";
        if (sys_shell.dir) {                         // agent E: system-drive shell
            snprintf(gdir, sizeof gdir, "%s", sys_shell.dir);
            snprintf(sdir, sizeof sdir, "%s", sys_shell.save);
            entry = sys_shell.entry;
            st_mkdir_p(sdir);
        } else {
        st_mkdir_p(sdir);
        int gi = games_find(shell_id);
        if (gi < 0) return fail(err, es, -1, "shell not installed");
        games_internal(gi, 0, &entry, 0, 0);
        }
        int r = start(SLOT_SHELL, shell_id, gdir, sdir, entry, err, es, 0, reason, last_exit, last_app);
        if (r) return r;
        req.pending = 0;
        int code = loader_run_prog(&progs[SLOT_SHELL]);
        if (!req.pending) {                          // the shell itself ended
            if (code >= 0) return code;
            if (code == LOADER_HUNG) {                   // closed by the app watcher: start it again quietly
                uint64_t now = st_ms();
                hangs[0] = hangs[1]; hangs[1] = hangs[2]; hangs[2] = now;
                if (hangs[0] && now - hangs[0] < 10 * 60 * 1000) {
                    hangs[0] = hangs[1] = hangs[2] = 0;
                    return fail(err, es, -8, "the dashboard stopped responding 3 times in 10 minutes");
                }
                const char *sid = loader_suspended_id();     // a suspended game stays as it was
                reason = sid ? PIN_LAUNCH_APP_SUSPENDED : PIN_LAUNCH_APP_CRASHED;
                snprintf(last_app, sizeof last_app, "%s", sid ? sid : shell_id);
                last_exit = sid ? 0 : code;
                continue;
            }
            if (++crashes >= 3) return fail(err, es, -7, "shell crashed 3 times");
            reason = PIN_LAUNCH_APP_CRASHED;
            snprintf(last_app, sizeof last_app, "%s", shell_id);
            last_exit = code;
            continue;
        }
        crashes = 0;
        req.pending = 0;
        int rc;
        if (req.resume) {
            const char *sid = loader_suspended_id();
            snprintf(last_app, sizeof last_app, "%s", sid ? sid : "");
            rc = loader_resume();
        } else {
            snprintf(last_app, sizeof last_app, "%s", req.id);
            launch_args = req.args;
            rc = games_launch(req.id);
        }
        last_exit = rc;
        reason = rc == LOADER_SUSPENDED ? PIN_LAUNCH_APP_SUSPENDED
               : rc < 0 ? PIN_LAUNCH_APP_CRASHED : PIN_LAUNCH_APP_EXITED;
    }
}

int loader_run_saver(const char *id, const char *dir, const char *save_dir, const char *entry,
                     const char *args, struct prog **out, char *err, size_t es)
{
    return loader_run_guest(SLOT_SAVER, id, dir, save_dir, entry, args, PIN_LAUNCH_SCREENSAVER_DRAFT, 0, out, err, es);
}

int loader_run_guest(int slot, const char *id, const char *dir, const char *save_dir, const char *entry,
                     const char *args, uint32_t reason, const unsigned char hid[8], struct prog **out,
                     char *err, size_t es)
{
    if (slot < SLOT_SAVER || slot >= SLOT_BG0) return fail(err, es, -6, "not a guest slot");
    struct prog *p = &progs[slot];
    *out = 0;
    int r = start(slot, id, dir, save_dir, entry, err, es, args, reason, 0, 0);
    if (r) return r;
    if (hid) memcpy(p->hid_prev, hid, sizeof p->hid_prev);
    p->boot.get_abi = (const struct pin_abi *(*)(uint32_t, uint32_t))guest_get_abi;   // + theme, badges, toasts
    *out = p;
    return loader_guest_continue(p);
}

int loader_guest_continue(struct prog *p)
{
    int code = loader_run_prog(p);
    if (code == LOADER_SUSPENDED) {                  // can't happen (no suspend for it); never leave it frozen
        abi_teardown(p);
        p->state = PROG_FREE;
        code = -9;
    }
    return code;
}

int loader_start_bg(int slot, const char *id, const char *dir, const char *save_dir, const char *entry,
                    uint32_t reason, const void *(*get_abi)(uint32_t, uint32_t), struct prog **out,
                    char *err, size_t es)
{
    *out = 0;
    if (slot < SLOT_BG0 || slot >= SLOT_COUNT) return fail(err, es, -6, "not a background slot");
    int r = start(slot, id, dir, save_dir, entry, err, es, 0, reason, 0, 0);
    if (r) return r;
    progs[slot].boot.get_abi = (const struct pin_abi *(*)(uint32_t, uint32_t))get_abi;
    *out = &progs[slot];
    return 0;
}

int loader_shell_session_dir(const char *shell_id, const char *dir, const char *save_dir,
                             const char *entry, uint64_t perms, char *err, size_t es)
{
    sys_shell.dir = dir; sys_shell.save = save_dir; sys_shell.entry = entry; sys_shell.perms = perms;
    int r = loader_shell_session(shell_id, err, es);
    sys_shell.dir = 0;
    return r;
}

// Shell asks to quit the suspended game: run it with QUIT_REQUEST until it
// exits (grace, then forced); the shell's context waits on its own stack.
int loader_quit_suspended(uint32_t grace_ms)
{
    struct prog *g = &progs[SLOT_GAME];
    if (g->state != PROG_SUSPENDED) {                // only on the card: its saves were flushed at the suspend
        const char *key = suspend_latest();
        if (!key) return -1;
        suspend_delete(key);
        return 0;
    }
    abi_event_push(g, PIN_EV_QUIT_REQUEST, 0, (int)grace_ms);
    g->quit_deadline = st_ms() + (grace_ms ? grace_ms : 5000);
    int code = loader_run_prog(g);
    if (code == LOADER_SUSPENDED) { loader_kill_suspended(); code = -9; }
    return code;
}

// ------------------------------------------------------- overlay hooks ---
// The system overlay is the mini-dash (sysui.c, own HVS plane). It decides
// when it is open (Home, Resume, B, Quit all close it), so the pause points
// follow sysui_active() and the program hears about it via sysui_on_change.
int loader_overlay_active(void) { return sysui_active() && !guest_micro_running(); }   // a microapp gets the input
void loader_overlay_toggle(void) { if (!scrsave_wake_home() && !guest_home() && !toast_home()) sysui_overlay_toggle(); }   // Home: wake a screensaver, close a modal/microapp, follow a toast's link, else the mini-dash

// sysui.c's weak hooks: what is running, and open/close edges.
const char *sysui_program_title(void)
{
    if (!cur) return "";
    const char *id = cur->egame_id[0] ? cur->egame_id : cur->id;   // engine games: the game
    const char *dot = strrchr(id, '.');
    return dot && dot[1] ? dot + 1 : id;                             // "org.x.doom" -> "doom"
}
unsigned sysui_program_caps(void)
{
    if (!cur || cur->slot != SLOT_GAME) return 0;                    // shells can't be quit from here
    // CAN_ENGSET: its engine declares settings (engset.c loads them once per engine)
    unsigned es = cur->app_type == PIN_APP_ENGINE && engset_load(cur->id, cur->engine_dir) > 0 ? SYSUI_CAN_ENGSET : 0;
    if (appthreads_owned(cur)) return SYSUI_CAN_QUIT | es;
    // CAN_SUSPEND: a resume point can be written (the Quit and Shut down screens say what is kept)
    return SYSUI_CAN_QUIT | SYSUI_CAN_DASHBOARD | es | (cur->susp_mode != PIN_SUSPEND_NONE ? SYSUI_CAN_SUSPEND : 0);
}
void sysui_on_change(int open)
{
    dbg_log(open ? "overlay: open" : "overlay: closed");
    if (cur) abi_event_push(cur, open ? PIN_EV_PAUSED_DRAFT : PIN_EV_RESUMED_DRAFT, 0, 0);
}
void loader_request_quit(void)
{
    if (!cur || cur->quit_deadline) return;
    abi_event_push(cur, PIN_EV_QUIT_REQUEST, 0, 0);
    cur->quit_deadline = st_ms() + 5000;
}
void loader_request_suspend(void)
{
    if (appthreads_owned(cur)) return; // worker snapshots are not supported yet
    if (!cur || cur->slot != SLOT_GAME || cur->susp_phase) return;
    // The panel closed just before this and queued RESUMED: take it back, so
    // the program stays paused while it flushes for the suspend.
    int last = (cur->evt - 1 + PROG_EVQ) % PROG_EVQ;
    if (cur->evt != cur->evh && cur->evq[last].type == PIN_EV_RESUMED_DRAFT) cur->evt = last;
    cur->suspend_req = 1;
    cur->susp_ram = 0;
}
// Hold Home / the mini-dash's "Dashboard" (agent G): until SMP stage 4 runs
// the game live beside the dashboard, the game freezes in RAM (its saves are
// flushed by SUSPENDING as for any suspend, but no snapshot goes to the
// card), the shell starts with PIN_LAUNCH_APP_SUSPENDED and shows it with
// Resume. Suspend in the dashboard / mini-dash still writes the card.
void loader_request_suspend_ram(void)
{
    loader_request_suspend();
    if (cur && cur->suspend_req) cur->susp_ram = 1;
}
void loader_home_hold(void)
{
    if (scrsave_wake_home()) return;                 // a hold wakes a screensaver, like a press
    if (cur && cur->slot == SLOT_GAME && appthreads_owned(cur)) {
        // agent D: a game with worker threads (every Vulkan game) cannot be
        // frozen under the dashboard yet, and the suspend request below is
        // dropped for it. Say so instead of doing nothing: the mini-dash
        // opens (it offers Quit).
        st_log("loader: Home held: %s uses worker threads and cannot go to the dashboard while it runs; the mini-dash opens", cur->id);
        if (!sysui_active()) sysui_overlay_toggle();
        return;
    }
    if (sysui_active()) sysui_overlay_close();
    if (cur && cur->slot == SLOT_GAME) { st_log("loader: Home held: %s to the dashboard", cur->id); loader_request_suspend_ram(); return; }
    guest_home();                                    // a modal app / microapp closes; the dashboard stays
}
void loader_request_kill(void) { if (cur) cur->kill_req = 1; }

// ------------------------------------------- the program's own requests ---
// sys_request_quit / sys_request_suspend (rc9 proposal, agent A): an app
// asks for exactly what the mini-dash's Quit / Suspend do, so one save path
// (QUIT_REQUEST / SUSPENDING) serves both. The rules are in applife.c.
#ifndef PIN_REQUEST_CHECK
#define PIN_REQUEST_CHECK (1u << 0)
#endif

static void applife_fill(const struct prog *p, struct applife_state *s)
{
    memset(s, 0, sizeof *s);
    s->kind = p->slot == SLOT_GAME ? APPLIFE_GAME : p->slot == SLOT_SHELL ? APPLIFE_SHELL
            : p->slot == SLOT_MICRO ? APPLIFE_MICRO
            : p->slot == SLOT_SAVER ? (scrsave_running() ? APPLIFE_SAVER : APPLIFE_MODAL)
            : APPLIFE_BACKGROUND;
    s->susp_mode = p->susp_mode;
    s->quitting = p->quit_deadline != 0;
    s->suspending = p->suspend_req || p->susp_phase;
    s->killing = p->kill_req;
    s->minidash_open = sysui_active();
    s->now_ms = st_ms();
    s->last_input_ms = p->last_input_ms;
}

int loader_app_request_quit(struct prog *p, uint32_t flags)
{
    if (!p || p != cur) return PIN_E_INVAL;
    struct applife_state s;
    applife_fill(p, &s);
    int r = applife_quit_check(&s);
    if (r || (flags & PIN_REQUEST_CHECK) || p->quit_deadline) return r;   // a second ask changes nothing
    st_log("loader: %s asked to quit", p->id);
    if (p->slot != SLOT_GAME && guest_home()) return 0;   // modal app / microapp: closes at once, as Home does
    abi_event_push(p, PIN_EV_QUIT_REQUEST, 0, APPLIFE_QUIT_GRACE_MS);
    p->quit_deadline = st_ms() + APPLIFE_QUIT_GRACE_MS;
    return 0;
}

int loader_app_request_suspend(struct prog *p, uint32_t flags)
{
    if (!p || p != cur) return PIN_E_INVAL;
    if (appthreads_owned(p)) return PIN_E_NOSUSPEND_K;
    struct applife_state s;
    applife_fill(p, &s);
    s.room = s.kind == APPLIFE_GAME && suspend_room(p) == 0;
    int r = applife_suspend_check(&s);
    if (r || (flags & PIN_REQUEST_CHECK)) return r;
    st_log("loader: %s asked to be suspended", p->id);
    p->suspend_req = 1;                              // SUSPENDING at its next pause point, as from the mini-dash
    return 0;
}

// ------------------------------------------------------------ /v1/status (agent E)
static int front_slot(void)
{
    static const int order[] = { SLOT_SAVER, SLOT_MICRO, SLOT_GAME, SLOT_SHELL };
    for (unsigned i = 0; i < sizeof order / sizeof order[0]; i++)
        if (progs[order[i]].state == PROG_RUNNING) return order[i];
    return -1;
}

int loader_front(const char **id)
{
    int s = front_slot();
    if (id) *id = s >= 0 ? progs[s].id : 0;
    return s;
}

int loader_behind(const char **ids, int *slots, int *states, int max)
{
    int f = front_slot(), n = 0;
    for (int s = 0; s < SLOT_COUNT && n < max; s++) {
        int st = progs[s].state;
        if (s == f || (st != PROG_RUNNING && st != PROG_SUSPENDED && st != PROG_PARKED) || !progs[s].id[0]) continue;
        ids[n] = progs[s].id; slots[n] = s; states[n] = st; n++;
    }
    return n;
}
