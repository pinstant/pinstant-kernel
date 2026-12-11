# Single-drive layout: the OS and games on one SD card

Design (🟧E, 2026-12-06). **Approved by the user (2026-12-06)** with the answers in §7. Stage 1 is
built (§6).

The user: "the OS and Games living on separate drives isn't giving us the benefits I expected. We
should support having the OS and games on the SD to be more compatible."

**Goal:** a console can run from one SD card, with no USB key. The split layout (USB system key
plus SD game card, PLATFORM_PLAN §3a) stays fully supported. Apps, the dashboard, `pinctl` and
the store must see no difference between the two layouts.

**Summary of the approach:**
- The card gets **two partitions**:
  1. a FAT32 boot partition with exactly today's system-key layout (labelled PINSTANTSYS);
  2. the game partition with today's card layout.
- FatFs keeps its two logical drives, **`1:` = system** and **`0:` = games**. In single-drive mode
  both point at partitions of the SD instead of at two devices.
- So everything that uses `SYS_DRV` today, which is 30 call sites (sysboot, sysupdate, bootimg,
  remote, the ABI roots), works unchanged.

## 1. Partitioning

MBR partition table. It is the simplest for the firmware, Windows and FatFs; GPT gains nothing
at these sizes.

| # | Type | Size | Label | Holds |
|---|---|---|---|---|
| 1 | FAT32 (0x0C), active | **2 GiB** (minimum 256 MiB) | `PINSTANTSYS` | firmware, `config.txt`, `tryboot.txt`, `boot.img` / `tryboot.img` / `boot.prev.img` (or `os/current|next|previous/` before boot.img), `system/` (shells, config, stores.json, remote.json, local app data, logs) |
| 2 | exFAT (0x07) or FAT32 (0x0C) | the rest | `PINSTANT` | `/pinstant/...` exactly as today (§3): games, saves, media, cache, suspend snapshots |

- **Why two partitions, not one.**
  - The firmware can only boot from FAT16/FAT32. A single FAT32 volume would force FAT32 on
    64 GB and larger cards, with its 4 GB file limit (a suspend snapshot or a large engine data
    file can pass that).
  - Two partitions also keep "Format the game card" from ever touching the OS. That is the same
    safety the split layout has today.
  - The system partition is the system key's layout byte for byte, so `mkbootdrive`, the
    updater, tryboot, boot.img A/B and promotion need no changes.
- **Why 2 GiB** (the user's choice; the design proposed 1 GiB).
  - Three boot images of about 8 MB each, plus three `os/` slots during the transition.
  - Up to 3 dashboard versions of 10–30 MB.
  - `system/local/` for apps, and logs.
  - 2 GiB leaves room for years of growth and costs about 3 % of a 64 GB card.
  - With 4 KB clusters it has 524k clusters, far above FAT32's minimum of 65525 (FatFs and
    Windows treat fewer as FAT16, so a small p1 needs small clusters).
- **Data partition filesystem.** Use the rule storage.c already follows when it formats a card:
  - FAT32 for 32 GB and smaller;
  - exFAT above 32 GB, which is how SDXC cards ship.

  **Recommendation:** keep that rule. exFAT is the better choice for large cards: no 4 GB file
  limit, a free-space bitmap that makes `f_getfree` and `f_expand` fast, and less FAT walking.
  FAT32 on small cards has two FAT copies and works in every PC tool.
- **FatFs exFAT cost.**
  - Already paid: `ffconf.h` has `FF_FS_EXFAT 1` and `FF_LBA64 1` today. Card format already
    makes exFAT above 32 GB, and `test/storage_host` already formats, fscks and installs on
    exFAT images.
  - The one new FatFs option is **`FF_MULTI_PARTITION 1`** (the `VolToPart[]` table, plus
    `f_fdisk` for the migration). That is a few hundred bytes of code and no run-time cost.
- **The firmware reads partition 1.** No `autoboot.txt` is needed.

## 2. Boot detection and the drive mapping

**How the kernel knows where it booted from.** sysboot.c already parses the device tree the
firmware passes (`fdt_tryboot`):
- `/chosen/bootloader/boot-mode`: 1 = SD, 2 = network, 4 = USB-MSD, 6 = NVMe;
- `build-timestamp` and `capabilities`;
- `/chosen/bootargs` `pinstant.boot=img` (boot.img).

The firmware also sets `/chosen/bootloader/partition` (the partition it booted from), which we
add to the same parser. No `config.txt` or cmdline flag is needed. The device tree is the
firmware's own statement.

**The SD is inspected once at mount.** storage.c reads sector 0. The card is a *system card*
when its MBR has partition 1 = FAT32 labelled PINSTANTSYS and a partition 2.

**Layout decision** (`storage_layout()`, made once at boot, logged):

| boot-mode | USB key PINSTANTSYS present | SD is a system card | Layout | `1:` (sys) | `0:` (games) |
|---|---|---|---|---|---|
| 4 USB | yes | no | **split** (today) | USB key | SD, first FAT volume |
| 4 USB | yes | yes | **split** (a system card used as a game card) | USB key | SD p2 (p1 never mounted) |
| 1 SD | – | yes | **single** | SD p1 | SD p2 |
| 1 SD | – | no (a hand-made one-partition card) | **single, combined** (see below) | SD p1 | SD p1 |
| 2 network | yes | – | split (netboot rig) | USB key | SD |
| 2 network | no | yes | single without boot (rig recovery) | SD p1 | SD p2 |
| 2 network | no | no | today's netboot: no system drive | – | SD |

- **The firmware already chooses the right one.** With BOOT_ORDER 0xf214 (USB, SD, network; the
  user's decision), a plugged-in system key always wins, and a console without a key boots the
  SD. A system card in a console with a key is just a game card.
- **Mapping.**
  - `VolToPart[]` is set at run time before the first `f_mount`: `{pd 0, part 2}` for `0:`, and
    `{pd 0, part 1}` or `{pd 1, auto}` for `1:`.
  - FatFs physical drive 0 is the EMMC2 path and 1 is the USB path. In single mode both logical
    drives go through physical drive 0.
- **Combined mode** is the fallback for a card someone unzipped the core onto: one FAT32
  partition holding both firmware and `/pinstant`.
  - FatFs can't mount one volume as two drives, so `0:` and `1:` would be the same volume. That
    means a runtime `sys_drv` prefix in place of the `SYS_DRV` literal, so it is not free.
  - **Recommendation:** don't support combined mode at first. A one-partition card that booted
    shows the recovery screen ("This card needs the system layout: Set up card", which runs
    §4's on-console setup), and the core-zip README says to use `mkbootdrive sd` or the
    "SD card" download.
- **What apps see:** nothing changes.
  - `PIN_ROOT_SYSTEM` / `LOCAL` → `1:/system/...`; `GAME` / `SAVE` / `CARD` / `APPS` / `SAVES` →
    `0:/pinstant/...`. The roots resolve exactly as in abi.c `mkpath` today.
  - `pinctl` `sys:` / `card:` paths map the same way.
- **One addition for the dashboard:** a layout-neutral flag in `struct pin_storage_device`:
  - `PIN_DEV_F_HOLDS_SYSTEM` goes in the `_pad` word, renamed `flags`. It is 0 on old kernels.
  - In single mode the `PIN_DEV_CARD` entry carries it, and `PIN_DEV_SYSTEM` reports
    `present = 1` with the same physical card. So the dashboard knows "one drive" without a new
    entry.

## 3. What changes

**storage.c (🟦A's area; surgical) and FatFs:**
- **MBR inspection and `VolToPart`** before mount. This is the system-card test above.
- **Format** ("Erase the game card") in single mode runs `f_mkfs("0:")`, which with
  `FF_MULTI_PARTITION` formats **partition 2 only**.
  - It keeps today's two-step confirm. The text says the games and saves go and the system
    stays.
  - It never calls `f_fdisk` on a card that holds the running system.
- **The guard rule changes.** Today the rule is "never make a card bootable". It becomes "never
  write partition 1 of a card except as the system drive". Partition 1 is written only through
  `1:` by the system code (updater, remote, shells).
- **Hot-plug poll:** a missing card in single mode is the "system drive gone" case (below), not
  the game-card case.

**The write path (the main new work):**
- The USB key has a queued, read-priority write path (sysdrive.c: a 4 MB sector cache,
  read-ahead, `disk_write` only queues, reads go ahead of writes, `sysdrive_flush`). EMMC2 is
  PIO and synchronous today.
- In single mode the system's small writes would block in the frame that issues them, behind the
  SD's busy time (100–250 ms worst case on cheap cards). These are config, `previous.log`,
  stores.json, remote uploads, OS deploys and promotion renames.
- They would also contend with the running game's asset reads.
- **Plan: generalise sysdrive's cache and queue into a block layer (`blkq.c`)** that sits under
  both backends:
  - the USB backend issues SCSI WRITE(10);
  - the EMMC2 backend issues CMD25 plus PIO blocks per slice and polls DAT0 busy across frames,
    instead of spinning on it.

  Reads keep priority (the "max 8 ms behind a write" property measured on the key). This is also
  what lets a suspend-to-card write and a remote `put` coexist with a running game.
- **Order of work:** the first stage can run with synchronous SD writes, to measure, before the
  queue lands (§6).

**sysupdate, promotion, tryboot, boot.img:** no logic change.
- The firmware reads `tryboot.txt` and `boot.img` / `tryboot.img` from the partition it boots
  (p1). Promotion's renames run in `1:`.
- `sysboot` health and confirm are the same.
- The mailbox tryboot flag (0x00038064) doesn't care about the device.
- One check: the firmware's tryboot and `boot_ramdisk` on SD (both documented for SD; to verify
  in the slot).

**Suspend to card:** unchanged paths (`0:/pinstant/suspend/<id>/suspend.pss`). It is on the
same device as the system, so a suspend write competes with system writes. The block layer's
queue orders them, and suspend is user-visible with its progress card anyway.

**pinctl and the remote paths (`remote.c`, 🟩B):** no change.
- `sys:` resolves to `1:` and `card:` to `0:`.
- `status` gains `"layout": "split"|"single"` (one line in remote.c's status JSON; noted for 🟩B).

**Dashboard storage settings (🟪D):**
- With `PIN_DEV_F_HOLDS_SYSTEM`, Settings › Storage shows **one drive** ("SD card: system and
  games", one capacity bar with a "System" segment of about 2 GiB) rather than two.
- "Move to system drive" for apps disappears, since `can_install` on the system entry becomes 0.
- "Erase games" replaces "Format card".

**Card removal:** not supported while running in single mode.
- The kernel itself is in RAM (boot.img), so it survives. But the shell, its config and the game
  are gone.
- **Behaviour:**
  - the running program gets `PIN_E_GONE`, as with a removed game card;
  - the kernel shows a full-screen kernel-drawn notice: "Put the SD card back";
  - when a card with the same `volume_id` and PINSTANTSYS serial comes back, it remounts, and the
    shell restarts (a dashboard restart is a sys_exit + reread);
  - any other card, or a timeout of a few minutes, leads to a reboot.
- Nothing is written while the card is out. The write queue is dropped with a log line, and
  crash-safe writes (`.tmp` + rename) mean a half write is recovered at the next mount.

**Recovery:**
- **A broken OS update** is handled by tryboot plus `boot.prev.img`, as on the key.
- **A broken dashboard** is handled by the recovery screen (§3a v1.9c), as on the key.
- **An unbootable card:** a USB key with the core (`core.zip` unzipped onto any PINSTANTSYS key)
  boots first because of the boot order.
  - The recovery screen gets one more action for a system card it finds: **"Repair the system
    partition on the SD card"**. It copies firmware and `boot.img` from the key to SD p1, and
    never touches p2.
- **The netboot rig (KVM .108)** still works when no key is present and the SD fails to boot, or
  when the SD's firmware is disarmed (`start4.elf` → `start4.elf.off`, the existing
  `mkbootdrive arm/disarm` idea applied to p1).
  - A netbooted kernel maps the system card in "single without boot" mode, so `pinctl` can
    repair it.
  - **The rig can't pull the card,** so remote testing of single mode relies on disarm/arm. See
    §6.

## 4. Tools

**`mkbootdrive` (SDK `tools/mkbootdrive`), new subcommands:**
- **`sd-format-cmd N --name ... --size ... [--size-sys 2G]`** prints the elevated PowerShell for disk N.
  - It shows the same guard checks as `format-cmd`: removable media only, the disk's size and
    model printed, refuses disk 0.
  - Then `Clear-Disk`, `Initialize-Disk -PartitionStyle MBR`, `New-Partition -Size 2048MB
    -IsActive` → FAT32 PINSTANTSYS, then `New-Partition -UseMaximumSize` → exFAT or FAT32
    PINSTANT.
  - As today, the tool **never formats a disk itself**.
- **`write OUT E:`** is unchanged: it writes the system tree to the PINSTANTSYS partition's
  drive letter. Windows mounts both partitions of an SD card.
- **`sd-image OUT.img --size 8G`** builds a raw disk image with both partitions for rpi-imager
  or Etcher. It uses `fat32img.py` (FAT32 with folders, next to `fatimg.py`, which builds boot.img); exFAT isn't
  needed for this because an 8 GB image uses FAT32 and the console can reformat p2.
  - This is the **"SD card" download** next to `core.zip` on the store's `/usb-key` page, which
    becomes "Make a pinstant SD card or USB key" (🟨C).
  - It contains the core only, with an empty `system/`. The first boot lands in recovery and
    installs the dashboard from the store, as the core key does (§3a v1.9d).
- **`stage --core` and `core-zip`** are unchanged. The zip's README gets a paragraph saying it
  is for a USB key or for p1 of a card made with `sd-format-cmd`.
- `bootimg`, `os-package`, `check-disk` and `arm` are unchanged. `arm` / `disarm` take any
  PINSTANTSYS volume.

**Migration from a system key to the card:**
- **(a) On the console** (Settings › Storage › "Move the system to the SD card", key and card
  both present; destructive to the card, so a two-step confirm):
  1. Check that the key has room for the card's `/pinstant/saves` and `suspend/`. If it doesn't,
     offer "saves only".
  2. Copy saves (and optionally snapshots) to `1:/migrate/`.
  3. `f_fdisk` the SD into 2 GiB + rest, then `f_mkfs` both partitions.
  4. Copy the key's firmware, boot files and `system/` to p1, and the saved data to p2.
  5. Games are copied when there is room for them (on the key during the move, user decision
     (c)); otherwise they are reinstalled from their stores, and the dashboard lists them as
     "Download again". A 4 GB key usually has room for the saves only.
  6. Write `1:/system/migrated.json` on the key. The next boot without the key runs from the
     card.

  Each step is resumable from `migrate.json` (state, files done). A power cut in step 3 leaves an
  empty card, and the key still boots and resumes the migration.
- **(b) On a PC:** `mkbootdrive sd-format-cmd`, then `mkbootdrive write` from a staged tree or by
  copying the key. Copy `/pinstant` back by hand if the card's data was backed up first. This is
  documented in the SDK `docs/` page for the tool.

## 5. Performance

**Known, from earlier measurements and estimates** (docs/suspend-design.md §2 and §9;
PLATFORM_PLAN 2026-12-06):

| | SD (EMMC2, PIO, 4-bit 50 MHz, class 10 / U1) | USB key (Transcend 4 GB) |
|---|---|---|
| Sequential read | ~15–22 MB/s (estimate) | 15–25 MB/s with read-ahead (estimate); `get` 1.5–1.8 MB/s over the network |
| Sequential write | ~8–15 MB/s (estimate) | 3–8 MB/s; single WRITEs up to 1.7 s |
| Small-write latency | 1–250 ms card busy (card dependent), CPU spins today | queued, up to 1.7 s command time |
| Mount | 91 ms (once); probe 105 ms at boot | key enumeration plus LUN probe (BOOT_ORDER and `USB_MSD_LUN_TIMEOUT` question) |

- **What we expect:**
  - The SD is likely the **faster** device for both reads and writes. Firmware loading of
    `boot.img` from SD avoids USB enumeration, which should shorten power-on → first frame.
  - The cost is that every write the system makes shares one device with game asset reads.
- **What to measure in a slot** (one 15-minute slot, single mode, card disarmed back to split
  afterwards):
  1. Power-on → kernel entry → first frame → dashboard interactive, for SD single against the
     USB split layout (the KVM capture's timestamps, plus the kernel's `sysboot` timings).
  2. Sequential write and read MB/s on `0:` and on `1:`, 1 MB, 64 KB and 4 KB chunks
     (`pinctl put/get`, plus a kernel self-test `sdbench` command over remote).
  3. Latency of `f_sync` on a 200-byte config file: median, p99 and max (the SD busy time).
     Also the frame time of the frame doing it, today's synchronous path.
  4. Reads behind writes: `behind_write` / `behind_ms_max` from `status` while a 10 MB `put`
     runs, with Quake running.
  5. Suspend to card (Quake, 10.6 MB): time against the split layout.
  6. An OS deploy plus tryboot plus promotion on SD, with the promotion's slowest step.

## 6. Risks and staged plan

**Risks:**
- **SD busy stalls in the frame.** Cheap cards hold DAT0 busy for 100+ ms on small writes. That
  is mitigated by the block-layer queue (stage 3), and until then by measuring (stage 2).
- **Card wear and quality.** OS writes are few (config, logs, updates). Logs are already
  ring-buffered in RAM (`previous.log` only on shutdown or crash). No swap, no journaling.
  Fine.
- **A power cut during a system write.** The same crash-safe rules as on the key apply: temp
  file plus rename, boot.img written whole then renamed, A/B fallback. FAT32 p1 can still get
  a dirty FAT; FatFs tolerates that. We add an `f_getfree` sanity pass at mount.
- **The user formats the card on a PC or with a camera.** Then the console doesn't boot. Any
  core USB key, or the SD card download, recovers it; the README says so.
- **Two system drives** (a key and a system card): the boot-mode rule decides, and the other
  card's p1 is never mounted. Settings shows "This SD card also holds a pinstant system (not
  in use)".
- **Hot removal in single mode** is a user error we can only soften (§3).
- **The firmware on SD:** tryboot and `boot_ramdisk` are documented for SD boot. Verify both in
  stage 2 before we rely on them.
- **Testing on the rig:** the KVM can't swap the SD or pull the key. Single mode is reached
  remotely with **disarm** of the key's `start4.elf` (the firmware then falls through to SD).
  It is undone by **arm** from a single-mode boot (the key is still visible as USB), or, if the
  SD boot fails, by netbooting (no bootable key or SD) and arming from the netbooted kernel.
  - That chain must be proven before anything else (stage 2, step 1).
  - Preparing the SD the first time **erases the game card** in the Pi, so the user must
    approve it, or we use a spare card that the user inserts.

**Staged plan:**

| Stage | Work | Who | Slot |
|---|---|---|---|
| 0 | This design, user review | 🟧E | – |
| 1 | `FF_MULTI_PARTITION` + runtime `VolToPart`, MBR system-card test, layout decision from the device tree (`partition` too), drive 1 over EMMC2. Host test on 2-partition images (both filesystems for p2), split layout unchanged. `mkbootdrive sd-format-cmd` / `sd-image`. | 🟧E (storage.c hunks with 🟦A) | – |
| 2 | First single-mode boot. **Step 1:** prove disarm → SD boot → arm back → USB boot (with netboot as the safety net). Then measure §5 1–6 with synchronous SD writes. Needs a prepared card (user-approved erase, or a spare card) | 🟧E | 1 slot, 20 min, USB key present |
| 3 | Block layer: sysdrive's cache and queue generalised; EMMC2 async CMD25 with busy polling across frames; read priority on both backends | 🟧E + 🟦A (emmc2/storage) | 1 slot, 15 min (re-measure 3–5) |
| 4 | Dashboard: one-drive Storage page, "Erase games", the "also holds a system" notice (🟪D). Recovery "Repair the system partition". Card-out notice and remount. `pinctl status` layout (🟩B). Store "SD card" download (🟨C). | 🟪D, 🟧E, 🟩B, 🟨C | 1 slot, 15 min |
| 5 | On-console migration (key → card), resumable; tested with a power cut at each step on the host image test, then once on the Pi | 🟧E | 1 slot, 20 min (destructive to that card) |

## 7. Decisions (the user, 2026-12-06)

- (a) The system partition is **2 GiB**, not 1.
- (b) For the first test, **erasing the game card in the Pi is approved**. Its saves and suspend
  snapshots are pulled to the PC first (`pinctl get`), as a safety copy.
- (c) The on-console migration **copies games when there's room**, otherwise they are
  downloaded again.

## 8. Stage 1, as built

- **FatFs:** `FF_MULTI_PARTITION 1`. `VolToPart[]` lives in `src/kernel/sdpart.c`; its default
  (`{0, 0}`, `{1, 0}`, partition 0 = FatFs's own search) is exactly the old behaviour.
- **`sdpart.c`:** `sdpart_scan()` reads sector 0, and on an MBR with p1 FAT32 (0x0B/0x0C) and a
  p2 after it, p1's boot sector and root folder. The card is a *system card* when p1's volume
  label is PINSTANTSYS (case ignored). A whole-card FAT volume, GPT, or a bad table is never one.
- **storage.c** (🟦A agreed): `classify()` scans before mounting. On a system card `0:` is p2
  (`VolToPart[0].pt = 2`), `size_bytes` is p2's size, and "Format" formats p2 only, choosing
  FAT32 or exFAT by p2's size. FatFs physical drive 2 is the same SD for `1:` = p1, without the
  game side's read-only and format-progress handling. `storage_system_card()` reports -1 until
  the first probe ends, then 0 or 1.
- **sysdrive.c:** `sysdrive_set_boot_mode()` (sysboot, from `/chosen/bootloader/boot-mode`)
  chooses where `1:` may come from:
  - 4 (USB): the key only (a system card is just a game card);
  - 1 (SD): the card's p1, or a key if the card is no system card;
  - other (network, no device tree): a key if one is found, else the card's p1.

  `1:` on p1 is checked for the PINSTANTSYS label like a key. Writes are synchronous (EMMC2 PIO;
  the block layer is stage 3). `sysdrive_wait()` also probes the SD then, drawing the boot logo
  during the card's busy time. If the card goes away, `1:` is unmounted and remounted when a
  system card is back (the card-out notice is stage 4).
- **sysboot.c** also logs `/chosen/bootloader/partition`.
- **Tests:** `test/storage_host` gains system cards: MBR parser cases, a 300 MB card (FAT32 p2,
  `1:` written through physical drive 2, "Erase games" leaves p1's files and the MBR alone), a
  card with another p1 label (not a system card), and a 40 GB card (p2 exFAT, p1 still FAT32).
  appmgr, bootimg and sysupdate host tests link `sdpart.c`.
- **SDK `mkbootdrive`:** `sd-format-cmd` and `sd-image` (with `fat32img.py`). An image's p2 is an
  empty FAT32 volume: the console shows it as a card to set up. An image is the size given
  (8 GB by default); on a bigger card p2 stays that size until the console grows it (a stage 4
  item: an empty p2 on a bigger card is re-partitioned to the card's end and formatted).

## 9. Stage 2 test path (no netboot: the rig is retired, the Pi is on Wi-Fi)

A real firmware boot from the SD can't fall back by itself: BOOT_ORDER is fixed, and tryboot,
`autoboot.txt` and `reboot N` choose a partition on the same device only. So the key stays armed
throughout, and the test is split in two:

- **Part A, remote, falls back by itself.** `sdtest.c` acts on one-shot flag files on the key,
  read by sysboot right after the system drive mounts. Each flag is deleted, and the delete is
  flushed to the key, before anything happens, so a crash or a watchdog reboot lands in the
  normal key boot. Flags are put on the key only for the duration of a slot.
  - `system/sdtest/make-card`: the game card becomes a system card (MBR written whole, since
    `f_fdisk` would pick GPT from 128 GiB; p1 2 GiB FAT32 4 KB clusters PINSTANTSYS; the key's
    tree copied to p1 through FatFs `2:`; p2 formatted by storage.c's own job). Erases the card.
  - `system/sdtest/use-sd`: one boot from the key with `1:` = the card's p1
    (`sysdrive_use_sd_once`). Without a usable system card it goes back to the key.
  - Before it: the card's saves and suspend snapshots are copied to the PC with `pinctl get`.
- **Part B, the user present for about 2 minutes:** power off, unplug the key, power on (SD boot),
  then plug the key back. Any failure (no picture, rainbow, stuck logo, broken dashboard) is
  undone by plugging the key back in: USB boots first.

`FF_VOLUMES` is 3 for this: `2:` = the card's p1 while `1:` is the key (also what the migration
and "Repair the system partition" will use).

## 10. Migration and queue implementation (2026-12-06)

The console backend is `sdmigrate.c` + `sdmigrate_fatfs.c`; rc13 adds three
append-only calls, described in `storage_migration_abi.h`. A plan explicitly
stops resident apps/music after the dashboard's **Stop apps and scan** action.
Foreground/suspended apps, active transfers and storage jobs must finish first.
Background autoload remains suppressed until completion, error or cancellation;
stopped playback is never resumed automatically.

The dashboard then has two distinct confirmations: review the exact selected
data, followed by **Erase and migrate**. Mandatory saves/settings are preserved;
suspend snapshots and games/media are each selected in full only when the USB
backup and new data partition both have room, with a 16 MiB reserve. There is no
partial game selection. The review clearly labels anything NOT preserved. Files
outside `pinstant/` and excluded cache/inbox/trash are erased. A fresh nonce is
bound to card CID, capacity, generation, original volume and USB volume serial.
Start must echo the exact selected flags and consumes the token once.

Capacity accounting uses the key's actual cluster size and the target's explicit
cluster size separately (4 KiB FAT32 / 128 KiB exFAT). The target also reserves
1% for FAT/bitmap/alignment overhead. FAT32's 4 GiB single-file limit is checked
before offering preservation; an oversized mandatory save refuses the plan.
Recovery reclaims the old destination before restarting each temporary copy,
so a repeated phase does not require a second full copy's spare capacity.

The USB key keeps numbered verified backups, a bounded manifest and alternating
CRC journals under `migrate/`. The stages are backup, verify backup, write MBR,
format p1/p2, copy system, restore user data, verify restore, and publish firmware
`start*.elf` last. The key's boot/system source files are never replaced by the
migration. Every phase is journaled and physically drained before its work begins.
After a reset nothing runs automatically: replan with the same card/key, review
and confirm again. Recovery rechecks immutable manifest/backup CRCs before any
destructive continuation. Keep the key until the SD boot is proven.
Before the first erase, the selected original source tree is enumerated again
and its CRCs are compared with the durable backups. Added, removed or changed
saved data invalidates the plan instead of being silently omitted.

`PIN_MIGRATION_CANCEL` (0x80000000 alone to plan) cancels scanning/review and
invalidates its token. Once backup begins, cancellation returns BUSY; a reset
requires explicit recovery. Files copy in 16 KiB units, scanning advances one
directory entry per poll. FatFs `f_mkfs` remains a synchronous stage that services
the existing busy hook between disk operations; it is not a hard latency bound.
Manifests are limited to 4096 entries, 383-byte relative paths and depth 16;
exceeding a limit fails before erase. This is a recovery workflow, not a claim
that arbitrary flash/controller failures can be repaired automatically.

`blkq` provides ordered epochs, newest-write read overlays and fail-closed queue
retention. EMMC2 start/poll issues CMD24/CMD25 and processes at most one 512-byte
PIO block per poll; completion waits for DATA_DONE and DAT inhibit to clear.
Reads cannot overlap the card's physical programming interval. The new SD queue
is shared by p1/p2, with a bounded 500 us cooperative service budget and read
priority. It is **off by default (`USE_SD_ASYNC=0`) pending physical validation**.
USB retains its established write queue; that queue is not replaced by this patch.

After a system SD is removed, its mounts/queued data are discarded. Only the
same CID, capacity and p1 FAT serial can remount; another card or USB key is not
silently adopted. `sysdrive_card_notice(0/1/2)` is the overlay hook for restored,
missing and wrong-card states. Physical removal is unsafe while writing: power
off normally. The host policy tests do not prove physical hot removal behavior.

### Evidence and remaining hardware work

`python test/storage_migration_host/run.py` compiles with clang `-Werror` and
checks 50 transaction/torn-journal cut positions; actual FatFs image migration
with baseline plus 16 phase/chunk resets and fresh confirmation; corrupted
backup refusal before erase; five cuts inside backup/MBR/format disk writes;
truncated-newest-journal fallback; changed/new-save refusal; low-space optional
games omission; cancellation/token/identity guards; 6000 randomized
queued writes/overlays; and EMMC2 IRQ/timeout/DAT-busy register models. These
tests use isolated regular files and fake registers, never a live disk.

Existing storage, appmgr, bootimg and sysupdate host suites pass with ASan/UBSan;
the USB queue suite passes six seeds of 3000 operations. The UI host migration
tour renders the stop, preservation review, erase confirmation and done states.

Parent-observed Part B **passed on 2026-12-06**: the user powered off, removed
the USB key and booted the existing partitioned SD. Boot-mode 1/partition 1,
SD system drive, dashboard, `/view` HTTP 200 and preserved game/save folders were
observed. This used the existing stable image and matching firmware files,
without formatting. It does not validate this new migration formatter or queue.

Remaining, under a separately approved hardware slot:

1. On a disposable card, keep an independent PC backup of saves/suspends. Run
   reviewed migration with the USB recovery key connected; compare file hashes.
2. Interrupt during backup, formatting and restore in separate runs. Reboot with
   the key, confirm no automatic writes, then review/reconfirm recovery. Verify
   saved data hashes and the original key's boot files after every run.
3. Test a `USE_SD_ASYNC=1` image: p1/p2 writes, queue pressure, simultaneous reads,
   flush before reboot, card errors, then normal power-off/SD-only boot. Measure
   audio underruns and worst poll time. Keep the default off until these pass.
4. With a recovery key and test card, check missing/wrong-card notices, no queued
   replay to a replacement, and same-card reinsertion. Verify stale app handles
   fail instead of accessing a newly mounted card. Never unplug real user data
   as a routine test.
5. `boot.img` A/B promotion and recovery still need their dedicated firmware
   test; host bootimg assertions alone do not establish firmware behavior.

No netboot rig, EEPROM change, KVM dependency or boot-disarm script is required.

The layout-neutral `PIN_DEV_F_HOLDS_SYSTEM` flag occupies the old reserved word
at offset 20 of the unchanged 96-byte `pin_storage_device`. The dashboard marks
the shared system card, warns to power off before removal and labels the existing
p2-only format as **Erase games**, explicitly saying the system partition stays.
Repair-system and growing an empty undersized p2 remain separate follow-up work;
neither is silently performed by this migration or normal boot.
