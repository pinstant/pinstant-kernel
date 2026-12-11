# Storage, game registry and loader (agent A)

Status log for PLATFORM_PLAN.md §3, §4/4a, §6, §6a-6c. All of it is always
built (the SD card, FatFs and the USB system drive are part of the OS).

## Pieces

| File | What |
|---|---|
| `src/kernel/emmc2.[ch]` | BCM2711 EMMC2 (0xFE340000) SDHCI driver: 3.3 V, 400 kHz init, 25/50 MHz, 4-bit, PIO, auto-CMD12, timeouts on every wait. Probe is a non-blocking state machine (card detect is broken on the Pi 400, so presence = polling). |
| `src/kernel/storage.[ch]`, `storage_int.h` | Card state machine (none/busy/unreadable/foreign/ready/newer/error), ~1 s hot-plug poll, FatFs glue, format (FAT32 <= 32 GB, exFAT above, label PINSTANT, `volume.json`), adopt, crash-safe writes (`.tmp` + rename, recovered on mount). Never writes boot files or a partition marked bootable. |
| `src/kernel/games.[ch]` | Registry of `/pinstant/games/*/manifest.json`, art (§4a: icon/hero/logo/card/cover, lazy PNG decode to ARGB8888), `state.json` last-played, inbox install `/pinstant/inbox/*.tar.zst` -> `cache/inst` -> verify sha256/size/no extra files -> `<id>.new` + `.verified` -> swap (`<id>.old` recovery). |
| `src/kernel/loader.[ch]`, `loader_int.h`, `abi.c`, `pin_abi.h` | Static-PIE ELF loader (ET_DYN at 0, `R_AARCH64_RELATIVE`, cache clean + I-cache invalidate), per-program contexts (no reboot to return), pin_abi v1 table, shell session (§6b), suspend/quit/kill + Home overlay hook stub (§6c). `pin_abi.h` is a verbatim copy of `PinstantSDK/include/pinstant/pin_abi.h` (E, MIT). |
| `src/kernel/storage_dev.c` | Kernel glue: busy hook keeps frames going during long jobs; debug lines 3/4 (F3 overlay); dev chords (hold F5: I install, L launch first game, A adopt, F then Y format). |
| `src/fatfs/` | FatFs R0.15a (ChaN, BSD-style). Config in `ffconf.h`; one fix in `ff.c` (FSINFO trail signature offset 498 -> 508, marked `pinstant:`). |
| `src/lib/json.*`, `sha256.*`, `tar.*` | Own code (tar is now MIT, shared with B). |
| `src/lib/zstddeclib.c`, `zstd*.h` | zstd 1.5.6 single-file decoder (BSD, Meta). |
| `src/lib/stb_image*` | stb_image 2.34 (MIT / public domain), PNG only. |
| `test/storage_host/` | Host test on disk images (gcc + ASan, WSL): format FAT32/exFAT + fsck, foreign -> adopt, newer -> read-only, installs (good/tampered/unsafe path/downgrade/update), crash recovery, removal, and the SDK's real Quake package. |

## Log

- 2026-12-05: host test all passed, including installing
  `PinstantSDK/ports/quake/dist/com.idsoftware.quake-1.tar.zst` (8 files,
  icon 256x256, card 1280x720). Commit d2c3f83.
- 2026-12-05: hardware run 1: USE_STORAGE kernel boots, dashboard ~54 fps,
  `sd: none` (CMD8 + CMD55 no response; controller reset/clock OK).

## Not done yet

- Boot-time shell selection (setting -> newest `com.pinstant.dashboard` ->
  built-in incbin copy) and Esc-at-boot recovery: `loader_shell_session()`
  exists, but kernel.c does not call it yet, and there is no built-in shell
  ELF to embed.
- `net_*` ABI calls return NOSYS (to be wired to B's `nsock`).
- Overlay itself, timer-interrupt preemption (only cooperative pause in
  present/vsync/yield).
