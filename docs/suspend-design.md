# Suspend to disk (and cloud): design (phase 1, no code yet)

Status: **draft for review**, 2026-12-05, agent 🟦A. Nothing here is built.
Open decisions for the user are in §9.

Goal (user): the mini-dash (Home key panel, `sysui*`) gets a **Suspend**
item. It freezes the running game **to disk** and returns to the dashboard.
Later the game resumes exactly where it was. If the frozen state is not too
big, it syncs through the game's store, so the game can be resumed on
another console.

What exists today (PLATFORM_PLAN §6c): Suspend in the mini-dash freezes the
game **in RAM only**. `loader.c` parks the program's context, the dashboard
runs in the shell slot, and `app_resume` switches back. That survives no
reboot and allows one suspended game. This design keeps the RAM freeze as
the fast path and adds a durable copy behind it.

---

## 0. Facts this design rests on (checked in the code)

- **One address space, fixed slots.** The game slot is always
  `0x8000_0000 .. 0xC000_0000` (1 GB, `loader.c slot_mem[]`). The ELF is a
  static PIE relocated to that base, so every pointer inside the game is an
  absolute address in that window. Restoring the bytes at the **same
  address** keeps all of them valid. No relocation of a snapshot is needed.
- **Programs are frozen only at ABI pause points.** `prog_pause_point()` is
  reached from `display_commit`, `display_wait_vsync`, `sys_yield`,
  `event_poll` (when the queue is empty) and `time_sleep_us`. The switch is
  `ctx_switch`: a normal function call. So at a freeze the program is
  **inside an ABI call**: only callee-saved registers (x19..x30, sp,
  d8..d15) and FPCR/FPSR matter. Caller-saved registers, x18 and the upper
  halves of v8..v15 are dead by the AAPCS64 rules. No interrupt can catch a
  game mid-instruction (the kernel does not use IRQs; the vectors in
  `boot.S` are fatal-only).
- **GPU work is synchronous.** `a_gpu_submit_cl` waits for the job.
  `gpu_wait` is a no-op. At a pause point **no GPU job is in flight**, and
  V3D 4.2 keeps no state between jobs: every control list sets all its
  state. So **the whole GPU state of a game is the content of its BOs**
  (textures, shaders, CLs, render targets), plus the BO table.
- **BO addresses are baked into game memory.** The game keeps `pin_bo.map`
  (CPU pointer) and `pin_bo.offset` (GPU VA == ARM physical address), and
  its control lists hold GPU addresses. So the BOs must come back at the
  **same addresses**. Today the pool is in the kernel's `.gpumem` section
  (a build-dependent address), shared by the shell, the kernel and the game,
  with a bump allocator plus a free list.
- **Kernel pointers in game memory today:** the `pin_boot *` (in `progs[]`
  in kernel `.bss`), `get_abi` and the function table (kernel text and
  rodata), `argv`, `game_id`, `last_app_id`, the engine launch block and
  `manifest_json` (kernel `malloc`). On the stack, at a freeze, there are
  also kernel frames (`a_display_commit` → `pump` → `prog_pause_point` →
  `ctx_switch`) with kernel return addresses. A raw memory image is
  therefore only valid **on the exact same kernel build**. §3.2 removes this
  limit.
- **The SDK never reads the hardware counter.** Time comes only from
  `time_us()` (libpin `pin_time`, `clock()`, `time()`). So the kernel can
  give a restored program a time offset (§3.5).
- **SDK libc heap:** one big first-fit, boundary-tag heap over the whole
  `mem_region(HEAP)` (≈ 900 MB), with a sentinel block at the very top. The
  kernel does not zero the heap at load, so untouched heap holds old data
  from earlier programs.
- **Engines already have save states.** z26 (`a26_state_save`) and SameBoy
  (`GB_save_state_to_buffer`) write states through `pin_state_write`. Both
  set `want_flush` on `PIN_EV_SUSPENDING`.
- **zstd: only the decoder is in-tree** (`src/lib/zstddeclib.c`, also in
  libpinsys). Writing compressed snapshots needs the zstd compressor
  sources (BSD, same project; §5.2).
- **Storage today:** SD via EMMC2, 4-bit at 25/50 MHz, **PIO** (≤ 25 MB/s on
  the bus). The USB key is BOT/SCSI through a 64 KB bounce, and a slow key
  can stall a single 64 KB write for seconds (changelog, 464c257).
- **Finding (bug in today's RAM suspend):** `prog_pause_point` pushes
  `PIN_EV_SUSPENDING` and then freezes **in the same step**, so the game
  only sees "flush your saves now" **after** it resumes. A game that is
  never resumed loses its unsaved progress. §3.6 fixes this (two-phase
  suspend). It is worth fixing even before the rest.

---

## 1. What a running program's state is

| Part | Where it lives | Capture | Restore |
|---|---|---|---|
| Code, data, bss | game slot, `[base, base+image_size)` | copy bytes | copy back, I-cache sync |
| Entry stack | game slot, 256 KB after the image | copy | copy |
| Game stack | in the game's `.bss` (crt0 switches to it) | part of the image | part of the image |
| Heap | game slot, rest of the 1 GB | only the **touched** parts (§3.3) | copy back. Untouched parts are left as they are: the program never read them. |
| CPU registers | x19..x30, sp, d8..d15, FPCR, FPSR at the ABI call | ABI entry frame (§3.2) | "return from the ABI call" |
| FP/SIMD | only d8..d15 survive a call (AAPCS64) | in the frame | in the frame |
| TLS | the SDK uses none (no `__thread`, TPIDR unused) | — | — |
| Files (`prog_fd`) | kernel: FatFs `FIL`/`DIR` | root + path + flags + position (+ dir index), after `f_sync` | re-open and seek. If the file is gone or changed, the fd goes stale (`PIN_E_IO`). |
| BOs | GPU pool | BO table (handle, offset, size, flags) + content | the same addresses in a **fixed game pool** (§3.4), content copied back, GPU caches flushed |
| GPU fences | `fence_submitted/done` counters | two integers | set |
| HVS planes | `p->planes[4]`, `n_planes` | copy | `show_planes()` (as RAM resume does) |
| Overlay tab | `ov_tab` (kernel copy of the items, thumbnails) | serialise | rebuild |
| Event queue | `evq[128]` | copy the pending events | put them back, then add `RESTORED` + `RESUMED` |
| Keys and pads | `keys[32]`, `hid_prev`, the gamepad cursor | — (not kept) | everything is released: send KEY_UP and PAD_BUTTON up for anything held, DEVICE_REMOVED/ADDED for slots that changed |
| Audio | kernel stream (rate, channels, buffer) | config | re-open the stream. The queue is dropped (a short silence). |
| Sockets, DNS | `netabi` (only programs with `net`) | — | all handles report `PIN_E_RESET`, plus `PIN_EV_NET_CHANGED` |
| Time | `time_us()` = counter since boot | the value at the freeze | per-program offset (§3.5) |
| Identity | id, dirs, engine info, perms, ABI major | header | header |

**Is a full snapshot feasible? Yes, and it is unusually easy here:** one
fixed address window, cooperative freeze points, synchronous GPU, no
interrupts, no threads, no kernel objects that the game can't name by a
small integer. The hard parts are just three: kernel pointers inside the
image (§3.2), fixed BO addresses (§3.4) and the size of what to write
(§3.3, §5).

**Native vs engine-run games.** For the kernel both are one ELF in the game
slot, so the image path works for both unchanged. Engines also have a much
better option: their emulator save state is a few KB, is independent of the
kernel and the engine build, and is already written by the code that exists
(§2c).

---

## 2. The options

### (a) Kernel-level image (full process snapshot)

The kernel writes the touched memory, the BOs and a re-creatable handle
table. On resume it loads them back to the same addresses and continues the
program at its ABI call.

- **+** Works for **every** program, including ones already published: no
  game changes, no SDK changes.
- **+** Exact: the game resumes mid-frame, mid-level, mid-anything.
- **−** Big: tens of MB for 3D games (§5). Slow on the USB key.
- **−** Tied to the exact `game.elf` (and engine) build. A game update
  invalidates it.
- **−** Before §3.2 it is also tied to the exact kernel build. After §3.2 it
  needs only a kernel that serves the same ABI major and minor.
- GPU state: **no replay list is needed.** Recording pgl objects and
  replaying them, or making games rebuild GPU state, both solve a problem
  this platform doesn't have. The BOs at fixed addresses *are* the GPU
  state (§0). The game's CLs, shader code and tiled textures come back
  byte for byte.

### (b) Cooperative ABI: the game writes its own state

The kernel sends a new `PIN_EV_SUSPEND_SAVE`. The game serialises what it
needs into a blob through the ABI and confirms. Later the kernel starts the
game fresh with `launch_reason = PIN_LAUNCH_RESUME`, and the game reads the
blob back.

- **+** Small (bytes to KB), so it fits the cloud easily.
- **+** Survives kernel updates, and game updates if the game versions its
  format.
- **−** Every game has to implement it, and it is easy to get subtly wrong.
- **−** Resume is a cold start plus loading the state (a level load for
  Quake, about 1–3 s).
- **−** Some games can't save everywhere: Quake and Doom can't save during
  intermissions, menus or demos.

### (c) Engines save their emulator state

This is (b) for engines, nearly free. z26 and SameBoy already have
`state_save`/`state_load`. On `SUSPEND_SAVE` the engine writes the same
bytes it writes to a slot (plus its battery RAM, which it flushes anyway).
On `PIN_LAUNCH_RESUME` it loads them after `retro_load_game`/ROM load.

- z26: about 1–3 KB. SameBoy: about 40–200 KB (GBC work RAM and VRAM, plus
  up to 128 KB of cartridge RAM).
- Doom (a `doom-wad` engine) could use its savegame (≈ 50–300 KB), but only
  in a level. Outside a level it falls back to (a).

### Recommendation: a hybrid with a per-suspend fallback

1. **Suspend always starts as today's RAM freeze**, so the panel closes at
   once. Resume from RAM stays instant.
2. **Persist at once** (§4.3), using the best tier the program offers:
   - **State tier (b/c)**: when the program has said it supports it
     (manifest `"suspend": "state"`, or at run time `suspend_mode`) and it
     answers `SUSPEND_SAVE` with `suspend_done(0)` before the deadline.
   - **Image tier (a)**: otherwise. That covers programs that don't support
     state, refuse right now (`suspend_done(<0)`: "can't save here"), time
     out, or are old builds.
   - **No persist** when the game opted out (`"suspend": "none"`, if the
     user allows opt-out, §9 Q3). Then Suspend stays RAM-only, as today.
3. A game may support both. Quake could use its savegame in a level and
   fall back to the image in menus.
4. Only one program occupies the game slot. The new benefit: **launching
   another game no longer requires quitting the suspended one.** The kernel
   makes sure its disk copy is complete, frees the slot, and the old game
   is resumed from disk later.

---

## 3. Kernel design (owner 🟦A)

### 3.1 Two-phase suspend

```
mini-dash "Suspend"
  -> suspend_req; the panel shows "Suspending..." (sysui plane)
  -> at the next pause point: push SUSPENDING (and SUSPEND_SAVE if state tier)
     and let the program run (muted, its frames hidden under the panel) until
       - it calls suspend_done(), or
       - a deadline passes (e.g. 1 s; SUSPENDING-only programs get ~3 frames)
  -> freeze at the next pause point (today's ctx_switch path)
  -> write the snapshot (state: ms; image: seconds, progress bar)
  -> launch_reason APP_SUSPENDED to the shell, as today
```

The same two-phase step also fixes the bug from §0: saves are flushed
before the freeze. Hung games: the planned timer-interrupt overlay can
**Quit** a hung game but can't **Suspend** it (there is no consistent
state), so it hides Suspend.

### 3.2 Making the image independent of the kernel build: the "pin page"

The loader reserves the first 2 MB of the game slot for a **pin page** and
loads the ELF at `base + 2 MB` (still 2 MB aligned; static PIE, so existing
games load unchanged). The pin page holds:

- the `pin_boot` block, `argv` strings, `game_id`, the engine launch block,
  the content list and the manifest JSON. All of these are copied here
  instead of pointing into `progs[]` or the kernel heap.
- **the ABI table and one veneer per entry.** Table entries point to
  veneers in the pin page. Each veneer is
  `ldr x16, =kernel_fn ; br x16`. The veneers of the five **pause-capable**
  entries first store x0..x7, x19..x30, sp, d8..d15, FPCR and FPSR into an
  **ABI entry frame** in the pin page. That is 14 stores, a few ns per
  call, and nothing on the other entries.

Then the only kernel addresses in game memory are the pin page's, which
never move. On restore the kernel **rewrites the veneers and the table** for
its own build, and **discards the kernel frames** on the game's stack
(everything below the frame's sp is dead). It resumes the program by
"returning from the ABI call": it reloads the callee-saved registers from
the frame, sets x0 to a defined result (`event_poll` → 0 events,
`display_commit`/`wait_vsync` → 0 with `*count` filled in, `sys_yield` and
`time_sleep_us` → void), and branches to the saved x30. The first
`event_poll` then returns `RESTORED` and `RESUMED`.

Result: an image needs a kernel that **serves the program's ABI major and
at least the table size it asked for**, nothing more. That works across OS
updates, and across consoles for the cloud. A cheaper first step (phase S2
in §8) can skip the pin page and accept images only from the identical
kernel build (`kernel_build_id` in the header).

### 3.3 What memory to write

- Always: the pin page, the image, the entry stack.
- Heap: only blocks the program **touched**. Recommended: map the game GB
  with 2 MB L2 blocks with **AF = 0** at load; the first access to each
  block takes one access-flag fault, and the handler sets AF and returns.
  That is at most 512 faults over a whole run, about µs each, so play is not
  slowed. At suspend the AF bits are the touched-block map. This needs a
  returning data-abort path (today all exceptions are fatal) and an L2
  table for the game GB (`mmu.c` maps it as one 1 GB block today).
- Alternative, no exceptions: zero the heap at load (≈ 150 ms memset, which
  launch time pays) and skip all-zero 64 KB runs while compressing.
- Optional, later: libc reports its high-water mark (`mem_hint_used`).
  That is not needed if AF tracking works.

### 3.4 A fixed GPU pool for the game slot

Split `.gpumem` into a **shell/kernel pool** (inside the kernel image, as
now) and a **game pool at a fixed physical range** in the first GB (the HVS
needs < 1 GB bus addresses), asserted in `link.ld` and kept the same in
every kernel. For example, 192 MB at `0x2000_0000`. Quake peaks at about
78 MB of pool. Only game-slot BOs come from it. On restore the kernel
rebuilds the game pool's allocator from the BO table and copies each
non-volatile BO's content back. The V3D MMU keeps GPU VA == PA, as now.

2026-12-09: that range is now in use. `0x1C00_0000` + 256 MB is the second
arena of the one BO pool shared by every program (PLATFORM_PLAN.md §1a,
`v3d_pool.h`), not a game-only pool: allocation fills the first arena inside
the kernel image before it. A fixed game-only pool as described here would
have to be carved out of that arena or given another range.

BOs flagged `PIN_BO_VOLATILE` (§6) are restored as zero-filled memory and
not written. pgl's per-frame scratch is about 45 MB (2 × vertices 6 MB +
records 3 MB + BCL 1 MB, tile alloc 8 MB, TSDA) and qualifies, because pgl
resets it at frame start and the freeze happens between frames. **Render
targets are not volatile**, because the shown frame is in one of them.

### 3.5 Time

The kernel keeps a per-program `t_off`. `time_us()` and event `time_us`
return `counter + t_off`. On restore,
`t_off = t_at_freeze - counter_now + 1 frame`, so time continues from where
it stopped and never runs backwards. Without this, Quake's
`Sys_FloatTime` deltas would go negative after a reboot. `RESUMED.value` =
µs suspended (wall time if the clock is known, else 0), as today. Doc
change: `time_us` is "monotonic for this program"; it equals time since
boot only for programs that were never restored.

### 3.6 Handles on restore

- **Files:** at the freeze, `f_sync` every writable fd. Record the root,
  path, flags, position, size and mtime (and the entry index for dirs). On
  restore, open again without `CREATE/TRUNC/EXCL` and seek. If the file is
  missing or its size changed under a write fd, the fd is stale and gives
  `PIN_E_IO`. Libc's `.pin-tmp` atomic writes then fail cleanly, and the
  old file is kept.
- **Pads and keys:** all released (KEY_UP and PAD_BUTTON up for anything
  held), and slots re-announced. No stuck keys.
- **Audio:** re-open with the recorded config. The game refills the queue.
- **Net:** handles reset (games have no `net` in v1; engines may).
- **Overlay tab:** rebuilt from the serialised copy.

### 3.7 Validation on resume

Before loading an image, the kernel checks: the header and section
sha256s, the program id and the `game.elf` sha256 (and the engine's
`game.elf` sha256 plus the game content version for engine-run games), the
ABI major and minor, the pin-page layout version, and that the game pool
range is free. Any mismatch means "can't resume this snapshot" with a
reason, never a crash.

---

## 4. Storage

### 4.1 Where

On the **game card**, next to the game, in a console-owned folder:

```
/pinstant/suspend/<game_id>/
    suspend.json       small: kind, created, size, title, game/engine versions,
                       abi, device, save-folder digest, cloud rev (for listing)
    suspend.pss        the snapshot container (4.2)
    thumb.xrgb         320x180 thumbnail (kernel scales the last scanout plane,
                       or the game's own via suspend_thumb)
```

Why the card and not the USB key: games live on the card, so a snapshot
travels with its game (put the card in another console and resume there).
Most cards also write faster than the 4 GB key (§5.3). Why not
`saves/<id>/`: the game would see and could change it, save sync would
upload it as a normal file, and it would hit the 32 MiB per file limit.
Writes are atomic: write `suspend.pss.pin-tmp`, then rename. A power cut
during the write keeps the previous snapshot. Storage recovery on mount
removes stale temp files, as it does for other writes.

### 4.2 Container `suspend.pss`

A header (magic `PINSUSP1`, format version, kind `state|image`, created UTC
and its quality, device id, kernel version, ABI major/minor, program id,
version and ELF sha256, engine id, version and sha256, game content
version, origin `store_id`, pin-page layout version, save-folder digest),
then sections. Each section is one or more zstd frames with its own
sha256:

`META` (JSON) · `THUMB` · `PROG` (the kernel state from §1 as TLV: fds,
planes, BO table, overlay, events, time) · `CPU` (the ABI entry frame) ·
`MEM` (`{addr, len}` + data per touched block) · `GPU` (`{handle, offset,
size, flags}` + data per non-volatile BO) · `STATE` (state tier: the
program's blob instead of `CPU`/`MEM`/`GPU`).

A trailer has the whole-file sha256. Readers skip unknown sections, so the
format can grow.

### 4.3 How many, and when

- **One snapshot per game** (the newest replaces the older one). The total
  is capped by a space budget, for example ≤ 10% of the card's free space,
  oldest evicted first, with the user told. See §9 Q2.
- Written **at Suspend time**, with a progress bar on the mini-dash plane.
  The Pi 400 has no power button and can lose power at any time, so a
  "write later" policy would lose state. The RAM copy stays, so resuming
  in the same session is still instant.
- Deleted when the game is resumed and later **quits** or is suspended
  again (replaced). It is kept while the game runs, as a crash fallback.
  Also deleted by the player (dashboard), and when the game is uninstalled.
- Deleting doesn't wait for the card (`snapdel.c`): `suspend_delete` renames
  the game's folder to a tombstone, `SUSPEND_DIR/.deleting-<key>-<n>`, one
  directory-entry write, so the quit goes straight back to the dashboard.
  Listings, `suspend_exists` and resumes never see a tombstone, and the game's
  next suspend writes a fresh `<key>` folder. Core 0's chore loop (the frame
  path without one) removes the tombstone's files a step at a time: small
  files at once, a snapshot cut from its end in chunks (an eighth of it, at
  least 8 MB), one step every 40 ms with the card lock held for that step
  only. Tombstones left by a power cut are swept once the card mounts. The
  space budget counts a tombstone's bytes as free. If the rename fails, the
  snapshot is deleted as before. Host test: `test/snapdel_host/run.sh`.

### 4.4 Invalidation

| Change | State tier | Image tier |
|---|---|---|
| Kernel/OS update, same ABI major | valid | valid with §3.2. Without it (S2) it is invalid: the dashboard says so, and OS updates warn first. |
| ABI major the kernel no longer serves | the game can't run at all | invalid |
| Game update (new `version`) | the game decides (the blob carries the writer's version; `suspend_info` reports it) | **invalid** |
| Engine update (engine-run games) | the engine decides (its state magic and version) | **invalid** |
| Save folder changed since the suspend (cloud sync, another console) | ask (§7.4) | ask (§7.4) |
| Card moved to another console | valid | valid (same rules) |

Policy proposal: while a game has an image snapshot, the dashboard **holds
automatic updates** of that game (and of its engine): "Update after you
finish, or update now and discard the suspended game". §9 Q5.

---

## 5. Size and speed

### 5.1 Size estimates

These are estimates from the code (heap and pool sizes, known buffers) and
must be measured in phase S0. "Raw" = touched memory + non-volatile BOs.
Compressed sizes assume zstd level 1–3.

| Program | Raw image | Image, zstd | State tier | Notes |
|---|---|---|---|---|
| Snake (C, pgl 1080p) | 15–30 MB | 2–6 MB | < 1 KB (score, snake, RNG) | a 1080p XRGB target is 8.3 MB; pgl scratch is volatile |
| 2048 (Rust) | 15–30 MB | 2–6 MB | < 1 KB | like Snake |
| Doom engine (`-mb 64` zone, CPU-scaled 1080p plane) | 30–60 MB | 8–15 MB | 50–300 KB savegame (in a level only) | Freedoom lumps cached in the zone compress well |
| Quake (96 MB hunk, ~78 MB GPU pool, 10 MB bss) | 110–170 MB | 40–70 MB | ~100–200 KB savegame (in a level only) | RGBA textures derived from palettes compress about 3–4× |
| Atari 2600 engine (z26) | 10–20 MB | 1–4 MB | **1–3 KB** + thumbnail | the image is dominated by the 1080p plane |
| Game Boy engine (SameBoy) | 10–20 MB | 1–4 MB | **40–200 KB** + thumbnail | |

The thumbnail is 320×180 XRGB: 230 KB raw, 20–60 KB compressed.

### 5.2 Compression

- The decoder is in-tree. The **encoder must be added** (zstd lib/compress,
  BSD/GPLv2 dual, about 150–250 KB of kernel code). The alternative is LZ4
  (tiny, faster, but a ratio of about 2× against 2.5–3.5× for zstd).
  Storage is the bottleneck by 10× or more, so **zstd level 1–3 is the
  choice**.
- Expected speed on the Cortex-A72 at 1.8 GHz, one core: level 1 about
  150–250 MB/s, level 3 about 80–150 MB/s; decode about 400–800 MB/s. To
  measure in S0.
- Later (S6): the kernel runs on one core. Compressing on core 1 while
  core 0 does the PIO writes would hide almost all of the compression time.
  That is a contained change (one worker loop, no scheduler).

### 5.3 Write and read times (to measure in S0)

Assumed rates: SD card writes about 8–15 MB/s (PIO at 50 MHz, a class 10 /
U1 card, large sequential writes), reads about 15–22 MB/s. The 4 GB USB key
writes about 3–8 MB/s (64 KB commands, flash GC stalls) and reads about
15–25 MB/s with read-ahead.

| Snapshot | Suspend, SD | Suspend, USB key | Resume from disk, SD | Resume from RAM |
|---|---|---|---|---|
| State tier (≤ 200 KB) | **< 0.2 s** | < 0.3 s | cold start ≈ 0.3–0.5 s + the game's own load (emulators: instant; Quake: level load 1–3 s) | instant |
| Snake / z26 / GB image (2–6 MB) | 0.3–0.8 s | 0.5–2 s | 0.2–0.5 s | instant |
| Doom image (8–15 MB) | 1–2 s | 2–5 s | 0.6–1 s | instant |
| Quake image (40–70 MB) | **3–8 s** | 6–20 s | 2–4 s | instant |

"Quick resume" is therefore: instant from RAM (same session); under 1 s for
everything except Quake-class 3D images; and best for state-tier programs.

---

## 6. ABI additions (owner 🟧E; append-only, MINOR++)

ABI v1 is still a draft (rc6). If it is not frozen yet when this lands,
these go in as **rc7**; otherwise as **1.1**. Old programs get none of
these and are handled by the image tier.

**Constants**

```c
#define PIN_EV_SUSPEND_SAVE  39  /* state tier: write your state with suspend_write, then suspend_done.
                                    value = max bytes the kernel will keep, value2 = deadline ms */
#define PIN_EV_RESTORED      40  /* you were restored from a disk image (before the RESUMED event).
                                    value = PIN_RESTORE_* flags */
#define PIN_RESTORE_OTHER_CONSOLE (1u << 0)
#define PIN_RESTORE_DEVICES_CHANGED (1u << 1)
#define PIN_RESTORE_HANDLES_RESET (1u << 2)   /* sockets reset / some fds stale */
#define PIN_LAUNCH_RESUME     5  /* started to continue a state-tier suspend: read it with suspend_read */
#define PIN_BO_VOLATILE (1u << 2) /* contents need not survive a suspend to disk (restored as zero);
                                     older kernels ignore the bit */
#define PIN_SUSPEND_IMAGE 0      /* default: kernel image */
#define PIN_SUSPEND_STATE 1      /* program writes its own state on SUSPEND_SAVE (falls back to IMAGE) */
#define PIN_SUSPEND_NONE  2      /* RAM-only suspend; never persisted (if opt-out is allowed) */
```

The event numbers 39 and 40 are free. 37/38 are the overlay events, 48–50
the shell events, and 64–79 are reserved for sessions.

**Table entries (appended after `sys_open_page`)**

```c
int     (*suspend_mode)(uint32_t mode, uint32_t flags);   /* PIN_SUSPEND_*; overrides the manifest */
int64_t (*suspend_write)(const void *p, uint64_t n);      /* during SUSPEND_SAVE: append to the blob */
int     (*suspend_thumb)(const void *xrgb, uint32_t w, uint32_t h, uint32_t stride); /* optional */
int     (*suspend_done)(int status);                      /* 0 = commit; < 0 = can't now (kernel uses the image) */
int64_t (*suspend_read)(void *p, uint64_t n, uint64_t off);/* after PIN_LAUNCH_RESUME: -> bytes, 0 at end */
int     (*suspend_info)(struct pin_suspend_info *out);    /* blob size, writer's game version, created, flags */
```

`struct pin_suspend_info` is new: `{u32 size; u32 flags; u64 blob_bytes; u32
writer_version; u32 writer_abi_minor; i64 created_unix_us; u64
_reserved[4]}` = 48 bytes.

**Shell (`apps.manage`) entries**

```c
int (*app_suspend_list)(struct pin_suspend_entry *out, uint32_t max, uint32_t first);
     /* disk snapshots on the card: id, kind, bytes, created, valid + reason */
int (*app_resume_id)(const char *id);       /* like app_resume, from RAM or disk; no return on success */
int (*app_suspend_delete)(const char *id);
int (*app_suspend_import)(const char *id);  /* validate a downloaded suspend.pss (cloud, 7) before it may be resumed */
```

`app_suspended` and `app_resume` stay. `app_launch` of a different game
while one is suspended now persists the suspended one first, and no longer
needs `app_quit_suspended`.

**Manifest:** `"suspend": "image" | "state" | "none"` (default `image`)
and `"suspend_state_max": <bytes>` (information for the store). 🟨C should
accept these keys.

**SDK (🟧E):** `pin_suspend.h` helpers (`pin_suspend_begin/write/done`,
`pin_resume_state_load`). pgl marks its scratch BOs `PIN_BO_VOLATILE`.
Docs go in `abi-reference.md`, `architecture.md#lifecycle`,
`making-an-engine.md`, `for-ai-agents.md`. Engines (⬜H for z26/SameBoy,
🟫G for Doom) call `suspend_mode(STATE)` and reuse their state code.

---

## 7. Cloud (owner 🟨C for the server, libpinsys for the client)

### 7.1 Principle

A suspend syncs with the **game's origin store** account (§7a), like saves.
It is **not** a save file. It gets its own endpoint, because of its size,
its single-slot semantics (only the newest matters), and its claim and
consume semantics. Only snapshots under the size limit are uploaded
(§9 Q1). The state tier almost always is; the image tier is a choice.
Images are only useful elsewhere when the other console has the **same
game build** (and, before §3.2, the same kernel).

### 7.2 Store API (proposal for 🟨C)

All under the user's token. Store identity gets `features: [..., "suspends"]`
and `suspend_max_bytes` (the store's limit; the console uses the minimum of
the store's limit and the user's setting).

- `GET  /api/v1/me/suspends` → `[{game_id, rev, kind, size, sha256,
  created, device:{id,name}, game_version, engine:{id,version}|null, abi,
  claimed:{device, at}|null, thumb_url}]`
- `GET  /api/v1/me/suspends/{game_id}` → one entry
- Upload, resumable (an image can be 10–70 MB on a flaky link):
  `POST /api/v1/me/suspends/{game_id}/uploads {size, sha256, meta}` →
  `{upload_id, chunk_size}`;
  `PUT  .../uploads/{upload_id}` with `Content-Range: bytes a-b/size`;
  `POST .../uploads/{upload_id}/commit` with `If-Match: <rev>` (or
  `If-None-Match: *`) → `{rev}`; **412** + `current` on a conflict;
  **413** `too_large` past `suspend_max_bytes`. Unfinished uploads expire
  after 24 h.
- `GET  /api/v1/me/suspends/{game_id}/data` (Range) and `/thumb`.
- `POST /api/v1/me/suspends/{game_id}/claim {rev, device}` → 200, or 412
  if the rev changed. This marks the suspend as continued on that device.
- `DELETE /api/v1/me/suspends/{game_id}` with `If-Match`.
- The server keeps the **current one plus the previous one** (7 days) per
  game, in a per-user quota (for example 512 MB), and never reads the
  content. The web UI lists and deletes suspends.

### 7.3 Flow

1. **Suspend** on console A writes the snapshot locally. If A is online,
   signed in to the origin store, and the snapshot is under the limit, the
   shell uploads it in the background, sliced per frame like downloads (the
   dashboard stays at 60 fps), with `If-Match` = the rev A last saw.
2. **On console B** the dashboard lists cloud suspends newer than the local
   one, with a thumbnail: "Continue *Quake* from *Living room*, 12 min ago".
   It checks compatibility first: the game must be installed, with the same
   version and ELF sha256 for images (state tier: any version; the game
   decides). If not: "Install version N to continue", or "can't continue
   here".
3. B **syncs the game's saves first**, then downloads the snapshot, calls
   `app_suspend_import`, **claims** it, and resumes.
4. Back on A, the claimed suspend shows "Continued on *B*". A's local copy
   is kept but marked stale ("resume anyway?"), so two diverging runs never
   happen silently.

### 7.4 Conflicts

- **Two consoles suspend the same game independently:** the commit gets a
  412. **Decided (user, 2026-12-06): ask on the second console**, showing
  both suspends (this console and the cloud's: where and when) to choose
  from. Keeping this console's replaces the cloud's (which stays as
  "previous" for 7 days); taking the cloud's replaces the card's. §9 Q4.
- **Saves vs suspend:** the snapshot stores a digest of the save folder
  (names + sha256s). If the save folder changed before resume (sync brought
  newer saves), the dashboard asks: "Your saves changed since you suspended
  (played elsewhere?). Resume anyway (the game may overwrite the newer
  saves) / Discard suspend". **Decided (user, 2026-12-06): ask every
  time.** The kernel reports it per entry in `app_suspend_list`. §9 Q6.
- The trust model is the same as saves and packages: the account and the
  store. An image is code that runs at EL2, so a stolen account token could
  plant code. This is the same exposure as a malicious package from that
  store today. It shrinks when games move to EL0 (§6b's later milestone).

---

## 8. Risks and phased plan

### Risks

| Risk | Impact | Mitigation |
|---|---|---|
| A game pokes hardware directly (possible at EL2) | that state is not captured, and resume misbehaves | that breaks the ABI rules already; such a game opts out |
| A hidden kernel pointer in game memory | crash after resume on another kernel | pin page (§3.2); the header records the kernel build; validation refuses, never crashes; test resume across two kernel builds in CI |
| GPU pool range collides with a future kernel layout | images unusable | fixed range asserted in `link.ld`, documented here and in PLATFORM_PLAN |
| Quake-class images are slow on the USB key | 6–20 s suspend | store on the card; state tier for Quake in a level; compress on core 1 (S6) |
| Save folder and suspend diverge (cloud) | lost progress | digest check and prompt (§7.4); claims |
| Game or engine update invalidates images | lost suspend | hold updates while suspended (§4.4) |
| Power loss mid-write | a partial file | atomic rename; the previous snapshot survives |
| Card pulled while a snapshot exists | the game can't resume elsewhere | the snapshot lives on the card, so it simply travels with it |
| An AF-fault path in the hot loop | slowdown | 2 MB granularity: ≤ 512 faults per run. If measured as a problem, use zero-on-load instead. |
| Time-sensitive or online games | broken sessions | `RESTORED` flags; such games use `"suspend": "none"` (if allowed) |
| Different TV mode on another console | wrong scaling | planes default to fit-to-screen; `RESTORED` lets the game re-query `display_info` |

### Phases (effort in agent-days, estimates)

| Phase | What | Owner | Effort |
|---|---|---|---|
| **S0** | Measure: SD/USB write and read MB/s, zstd encoder speed on the A72, touched-heap and pool use for Snake, Doom and Quake. Fix two-phase SUSPENDING (§3.1, today's bug). | 🟦A | 1 |
| **S1** | Kernel foundations: fixed game GPU pool; per-program time offset; serialise/restore of `struct prog` resources (fds, BOs, planes, overlay, events); AF touched-block tracking. | 🟦A | 3 |
| **S2** | Image suspend to the card, **same kernel build**: container, zstd encoder import, write with progress on the sysui plane, resume from disk, `app_suspend_list/resume_id/delete`, launch-another-game. Test with Snake, Doom, Quake, z26, SameBoy. | 🟦A, 🟫G (panel) | 4 |
| **S3** | Pin page + ABI veneers: images survive OS updates. Cross-build resume test. | 🟦A, 🟧E (doc) | 2 |
| **S4** | ABI state tier: events, table entries, manifest key, `PIN_LAUNCH_RESUME`, libpin helpers, pgl VOLATILE; z26 and SameBoy adopt (½ day each); Doom and Quake savegame paths (optional). | 🟧E, ⬜H, 🟫G | 3 |
| **S5** | Dashboard: "Continue" tile with thumbnail, suspend list and delete, invalid reasons, update hold, save-digest prompt. | 🟪D | 2 |
| **S6** | Cloud: store endpoints and web UI (🟨C, 2); libpinsys resumable upload/download, claims, conflicts (2). | 🟨C, libpinsys owner | 4 |
| **S7** (optional) | Compression on core 1, overlapped with the writes. | 🟦A | 1–2 |

The total is about **19–21 agent-days**. S0–S2 alone (≈ 8 days) give
"Suspend to disk, resume after a reboot" for every game on an unchanged
kernel. S3 makes that survive OS updates. S4–S6 add small states and the
cloud.

---

## 9. Decisions for the user

1. **Cloud size limit** for one suspend: state tier only (≤ 1 MB), or images
   too up to N MB (16? 64? 128?), or a per-user setting?
2. **How many disk snapshots:** one per game with a space budget (proposed
   ≤ 10% of free card space, oldest evicted), or only one game suspended at
   a time (as today, but surviving reboots)?
3. **May games opt out** (`"suspend": "none"`: RAM-only, or no Suspend at
   all)? Or must every game be suspendable?
4. **Cloud conflict** when two consoles suspended the same game: newest
   wins silently (the previous is kept 7 days), or ask on the second console?
   **Decided (user, 2026-12-06): ask on the second console**, showing both
   suspends (where and when) to choose from.
5. **Updates while suspended:** hold game and engine updates until the
   suspended game is finished (proposed), or update and discard the
   suspend?
6. **Saves changed since the suspend** (played elsewhere): ask every time
   (proposed), or always resume, or always discard?
   **Decided (user, 2026-12-06): ask every time** (Resume anyway / Discard).
7. **Auto-upload:** upload every suspend that fits the limit automatically
   when online (proposed), or only when the player chooses "Suspend to
   cloud"?
   **Decided (user, 2026-12-06): upload automatically** in the background
   after every suspend (to the card).
8. **Where:** on the game card next to the game (proposed), or on the USB
   system key?
