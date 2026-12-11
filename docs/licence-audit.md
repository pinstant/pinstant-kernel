# Code-origin and licence audit

Status: 2026-12-05, tree at a121b04, by 🟫G.

The upstream licences below were checked against the upstream sources on
2026-12-05 (read-only fetches of the files' SPDX lines). Where a file only
*names* a source as a reference, it was written from that reference, not
copied.

The console's own code is **GPL-2.0-or-later** since 2026-12-06 (user
decision, section 7; it was GPL-2.0-only). Bluetooth will be our own stack
(decided 2026-12-05). The GPL-2.0-only exceptions are listed in section 7.

## 1. Third-party code in the tree

| Path | Origin | Licence | In `kernel8.img` |
|---|---|---|---|
| `src/quake/` | id Software Quake 1 | GPL-2.0-or-later (every file says "or any later version") | yes |
| `src/doom/` | Doom (id Software) via doomgeneric | GPL-2.0-or-later | **no**: work in progress, not built |
| **`src/doom/sha1.c`** | **GnuPG** (FSF) | **GPL-3.0-or-later** | no, but see §4 |
| `src/fatfs/` | FatFs R0.15a, ChaN | FatFs licence (BSD-style, 1 clause), `src/fatfs/LICENSE.txt` | yes |
| `src/net/lwip/` | lwIP 2.2.1, Adam Dunkels / SICS and others | BSD-3-Clause (`COPYING`). The `netif/ppp` folder holds headers only, none of its `.c` files are built | yes |
| `src/mbedtls/` | mbedTLS 3.6.8 (Arm / Trusted Firmware), unmodified `library/` + `include/` | Apache-2.0 OR GPL-2.0-or-later (`LICENSE`); the kernel takes GPL-2.0-or-later. See §5 | yes (kernel HTTPS, `src/net/ktls.c`) |
| `src/lib/zstd*` | zstd 1.5.6, Meta | BSD-3-Clause or GPL-2.0, dual (`zstd.LICENSE`) | yes |
| `src/lib/stb_image.h` | stb_image 2.34, Sean Barrett | MIT or public domain | yes |
| `src/codec/minimp3.h` (+ `minimp3.LICENSE`) | minimp3, lieff, commit 48e3a08, unmodified | CC0-1.0 (licence text copied; the header states the dedication) | yes, with the audio streams (stage 5; branch audio-streams until merged) |
| `src/codec/dr_flac.h` | dr_flac 0.13.5, mackron/dr_libs, unmodified | public domain (Unlicense) or MIT-0 (text at the end of the file) | yes (as above) |
| `src/codec/stb_vorbis.c` | stb_vorbis 1.25, Sean Barrett (nothings/stb), unmodified | MIT or public domain (Unlicense) (text at the end of the file) | yes (as above) |
| `src/codec/codecs.c` | ours (agent H); `mp3_vbrtag` copied from minimp3's `minimp3_ex.h` (CC0-1.0) | GPL-2.0-or-later (the CC0 part combines freely) | yes (as above). Patents: MP3's have expired; FLAC and Vorbis are royalty-free; AAC uses faad2 (§6) |
| `src/pgl/pgl_v3d.c`, `src/kernel/pgl_shaders.h`, `v3d42_pack.h`, `v3d_pack_helpers.h`, `v3d_cl.h`, `v3d_tri_shaders.h` | Mesa (Broadcom, Intel, Raspberry Pi) | MIT | yes |
| `src/font/font.c` (8×8 font) | rpi4-osdev `terminal.h` | CC0-1.0 | yes |
| **`src/font/OpenSans-*.ttf` → `font2.c` glyph bitmaps** | **Open Sans 1.10** (Google, 2010–2011) | **Apache-2.0** (the font's name table says so). Open Sans 3.x is OFL-1.1 | yes, as glyph data |
| `src/ui/fonts/PlusJakartaSans*.ttf` | Plus Jakarta Sans | OFL-1.1 (`OFL.txt`) | yes, as glyph data |
| `boot/firmware/start4.elf`, `fixup4.dat`, `bootcode.bin` | Raspberry Pi boot firmware | Broadcom redistributable binary licence | no: separate files on the card |
| `boot/firmware/*.dtb` | Linux device trees | GPL-2.0 or MIT | no |
| Wi-Fi firmware, `system/firmware/wlan/` (system drive, not in git) | Cypress / Synaptics | redistributable firmware licence | no: loaded into the chip |
| Bluetooth firmware `BCM4345C5.hcd` (planned, system drive) | Cypress / Synaptics (Raspberry Pi bluez-firmware) | redistributable firmware licence, shipped with its licence file | no: loaded into the chip |

## 2. Our files written from other drivers

| File | Reference | Upstream licence (checked) | Result |
|---|---|---|---|
| `src/kernel/genet.c` | U-Boot `drivers/net/bcmgenet.c` | GPL-2.0+ | fine |
| | Linux `drivers/net/phy/broadcom.c` (PHY clock delay) | GPL-2.0+ | fine |
| | **Linux `genet/bcmmii.c` (RGMII delay) and `bcmgenet.c` (MDF filter set-up)** | **GPL-2.0-only** | **blocks "or later"**: rewrite those parts from the datasheet or the U-Boot code, or keep them GPL-2.0-only |
| `src/kernel/vdec/rpivid.c` | Raspberry Pi Linux `hevc_dec/hevc_d_*.c` | GPL-2.0-or-later (rpi-6.12.y) | fine. The file's own header says GPL-2.0-only and could say "or later" |
| `src/kernel/v3d.c`, `v3d_regs.h` | Linux `drm/v3d` | GPL-2.0+ | fine |
| `src/kernel/hdmi_audio.c` | Linux `drm/vc4/vc4_hdmi.c` (register offsets, sequence) | GPL-2.0-only | low risk: written from the sequence, not copied. Register offsets are facts. Review it before any relicensing |
| `src/kernel/wifi_chip.c` | OpenBSD `bwfm(4)` | ISC | fine |
| `emmc2.c`, `hvs.c`, `usbhid.c`, `gamepad.c`, `wifi*.c`, `kernel.c` | name Linux drivers as a reference | n/a | written from behaviour, no copied code |
| `src/lib/http.c`, `clock.c`, `tar.c` | ours | MIT | fine |
| everything else | ours | GPL-2.0 (the user owns all agent-written code) | fine |

## 3. Could the kernel be "GPL-2.0-or-later"?

That would allow linking Apache-2.0 code such as NimBLE, with the
combined binary shipped as GPL-3.0.

What has to change first:

1. **`genet.c`:** the GPL-2.0-only Linux parts (the RGMII delay and the
   MDF filter set-up) need rewriting from U-Boot or the datasheet. They
   are small.
2. **`hdmi_audio.c`:** review that nothing is copied from `vc4_hdmi.c`
   (GPL-2.0-only).
3. Our own files' headers need to say "or later" (`rpivid.c` included).

Everything else either already allows "or later" or is permissive.

Even then, a kernel with NimBLE linked in can only ship as GPL-3.0. The
"separate program" route (NimBLE in its own program over the ABI) is a
weak argument, because everything runs in one address space with no
protection between them.

**Decision for now:** our own Bluetooth stack (GPL-2.0-or-later since
2026-12-06, section 7).

## 4. To fix regardless

- **`src/doom/sha1.c` (GPL-3.0-or-later) must not be linked into a
  GPL-2.0-only kernel.** If Doom is ever built, replace it with our own
  SHA-1. It is about 100 lines, and we already have SHA-1 in
  `wifi_crypto.c`.
- **Open Sans 1.10 is Apache-2.0**, which isn't compatible with GPL-2.0
  if the glyph data counts as linked code. Regenerate `font2.c`
  (`tools/make_font.py`) from Open Sans 3.x (OFL-1.1), or switch the
  font to Plus Jakarta Sans (OFL-1.1, already in the tree).
- Record each third-party piece in `README.md`. The 8×8 font (CC0) and
  Open Sans are missing there.

## 5. TLS for apps: mbedTLS and Mozilla's roots (SDK, 2026-12-06)

Added by 🟨C for the SDK's `libpinhttp` (pinstant-sdk `docs/https.md`),
linked into programs that use `"libs": ["pinhttp"]`. **Since 2026-12-06 also
in `kernel8.img`:** the kernel's HTTPS (`src/net/ktls.c`, NETWORK.md) uses
an unmodified copy of the same mbedTLS 3.6.8 `library/` + `include/` in
`src/mbedtls/` (with `LICENSE`), under the **GPL-2.0-or-later** branch, and
compiles in ISRG Root X1 and X2 from the same Mozilla bundle
(`src/net/ktls_roots.h`, MPL-2.0 data, as for apps).

| Component | Where | Licence | Use |
|---|---|---|---|
| mbedTLS 3.6.8 | pinstant-sdk `runtime/mbedtls/` (from the upstream release tarball, sha256 `bc54b818…9595b`; not copied from MoonStream) | **Apache-2.0 OR GPL-2.0-or-later** | GPL-2.0 programs (this console, if it ever links it; the Quake port) take the **GPL-2.0-or-later** branch, which combines with GPL-2.0. MIT/proprietary apps take Apache-2.0 (licence shipped in the package) |
| Mozilla root certificates (curl's `cacert.pem`, data of 2026-12-03) | pinstant-sdk `runtime/libpinhttp/ca/` | **MPL-2.0** | data compiled into apps; MPL-2.0 §3.3 "Larger Work": the app keeps its licence; the unmodified source form is in the SDK; packages carry the notice |

Conclusions:

- mbedTLS's dual licence leaves nothing to resolve for a GPL-2.0 program:
  GPL-2.0-or-later code may be part of a GPL-2.0-only work. The SDK and the
  store's registry policy (games of any licence) need the Apache-2.0 branch,
  so the SDK records the full expression `Apache-2.0 OR GPL-2.0-or-later`.
- The root bundle is acceptable as data in GPL-2.0 and in MIT programs.
  MPL-2.0 has no "Incompatible With Secondary Licenses" notice here, so even
  combining it into GPL-2.0 code would be allowed (§3.3); treating it as a
  separate Larger-Work component is the simpler reading.
- **Update policy (agreed 2026-12-06):** the SDK refreshes its built-in
  copy every release; the console OS update also ships the same file,
  unmodified, as `sys:/system/certs/cacert.pem` (MPL-2.0 notice
  alongside), which libpinhttp prefers when newer. The kernel lets `"net"`
  programs read that one file, never write it (`src/kernel/syspolicy.h`,
  host test `test/syspolicy_host`). OS packages carry it as
  `certs/cacert.pem` + `certs/README.md` (the MPL-2.0 notice; SDK
  `mkbootdrive os-package`), and staging the update installs both into
  `system/certs/` when the bundle is newer (`sysupdate.c`, host test
  `test/sysupdate_host/run_os.py`).

## 6. Media libraries for apps (pinstant-libs registry, 2026-12-06)

Added by 🟧E for Pintube's media request (`S:\pinstant\pintube\SDK-REQUEST.md`
P0 items 2–3). Not in `kernel8.img`; static libraries in the store's
registry, linked only into programs that add them. Each `lib.json` records
the licence, attribution and the upstream tarball's sha256.

| Library | Source | Licence | Notes |
|---|---|---|---|
| `openh264` 2.7.0 | Cisco openh264 release tarball (sha256 `5178775c…4924d`), decoder only, built from source | **BSD-2-Clause** | carries 4 bug fixes of ours, each marked "Pinstant fix" (deblocking, B_8x8 direct prediction ×2, FlushFrame leak) |
| `pinmp4` 1.0.0 | our own code | **MIT** | MP4 / ISO BMFF demuxer |
| `opus` 1.6.1 | Xiph release tarball (sha256 `6ffcb593…72411a1`), unmodified, plus our `pin_opus.c` | **BSD-3-Clause** | |
| `speexdsp` 1.2.1 (resampler only) | Xiph release tarball (sha256 `8c777343…54d3d`), `resample.c` + headers, unmodified | **BSD-3-Clause** | |

All four are permissive and can be used by GPL-2.0 programs (this console)
and by MIT or proprietary apps (Pintube). The copyright notices must ship
with the program (the packages carry the `LICENSE` files).

Patents (not copyright; decisions are the user's):

- **H.264** is covered by pool patents (Via LA, formerly MPEG LA). Cisco
  pays the royalties only for the **binaries Cisco distributes**; a decoder
  built from the source, as here, is not covered by Cisco's arrangement.
  Whether the store or an app needs an AVC licence for a decoder it ships
  was put to the user on 2026-12-06: **noted, carry on** (below).
- **Opus** comes with royalty-free patent licences declared to the IETF
  (Xiph.Org, Broadcom, Microsoft/Skype; see opus-codec.org/license), which
  end for a licensee that sues over Opus patents.
- **MP4 demuxing** and the **speexdsp resampler**: no licence needed as far
  as known.

**AAC: faad2 inside the OS (user's decision, 2026-12-06).** AAC is decoded
by **faad2 2.11.4** (upstream release tarball, sha256
`ee479ccbae4a8387ab696e6f21a481bd83fe3881471cafa81b4ae59d7d3aed43`; the
`libfaad` sources unmodified in `src/faad2/`, built with
`LC_ONLY_DECODER`: AAC-LC and HE-AAC v1/v2). It is
**GPL-2.0-or-later**, the same licence as the console's own code, and part of
`kernel8.img`. Apps of any licence (Pintube is proprietary) reach it only
through the ABI system calls 123..126 `aac_open` / `aac_decode` /
`aac_reset` / `aac_close` (rc10, `src/kernel/aacdec.c`), like the HEVC
decoder and the file system: the app never links faad2 code, so the
licences don't mix. The SDK's `pin_aac.h` is an MIT wrapper over those
calls. The registry still refuses GPL libraries, so there is no
`pinstant-libs` AAC package.
- faad2's notice asks for the GPLv2 §2c "appropriate copyright message"
  to read *"Code from FAAD2 is copyright (c) Nero AG, www.nero.com"*:
  it is in the dashboard's Settings › Licences list (`src/ui/ui.c`).
- fdk-aac stays out (its licence is incompatible with GPL-2.0 and grants
  no patent rights); Opencore AAC is no longer needed.

**Patents: noted, carry on (user's decision, 2026-12-06).** AAC (and
HE-AAC) and H.264 are covered by pool patents (Via LA). Shipping a
decoder in the OS or in an app can need a pool licence in some
countries; the user has noted this and decided to carry on. The SDK
docs (`PinstantSDK/docs/libraries.md`, "Codecs and patents") say the
same, so app developers know they are responsible for their own app's
codec use.

## 7. Relicensing to GPL-2.0-or-later (2026-12-06, user decision)

**Decision (user, 2026-12-06):** the console's own code moves from
GPL-2.0-only to **GPL-2.0-or-later**. Done by 🟦A: the licence lines in the
headers of our own files (SPDX lines and the "GPL-2.0 (this project)"
notes) now say `GPL-2.0-or-later`; `LICENSE` keeps the GPL version 2 text
with a notice in front; `README.md` says the same. Third-party files keep
their own licences and were not touched (`src/quake/`, `src/doom/`,
`src/fatfs/`, `src/net/lwip/`, zstd, stb_image, Mesa-derived files, fonts,
firmware). The SDK (MIT) and MoonStream are separate repos and unchanged.
Statements in our headers about *other* projects' licences ("Linux ...
(GPL-2.0)") were left as written.

`src/kernel/vdec/rpivid.c` / `rpivid.h` moved to "or later" too: their
source, Raspberry Pi's `hevc_d_h265.c` (rpi-6.12.y), is
`GPL-2.0-or-later` (re-checked 2026-12-06).

**GPL-2.0-only exceptions** (files left as they were; a kernel built with
any of them is, as a whole, distributable under GPL-2.0 only, which is
every `kernel8.img` today, since all of them are always built):

| File | GPL-2.0-only source | Header now | To lift the exception |
|---|---|---|---|
| `src/kernel/genet.c` | Linux `genet/bcmmii.c` (RGMII delay) and `bcmgenet.c` (MDF filter set-up), "taken from Linux" | `GPL-2.0-only` (marked 2026-12-06, honest labelling; it had said "or later") | optional, later: rewrite the two parts from the datasheet or U-Boot's `bcmgenet.c` (GPL-2.0+), section 3 |
| `src/kernel/hdmi_audio.c`, `hdmi_audio.h` | Linux `drm/vc4/vc4_hdmi.c`, `vc4_hdmi_regs.h`, `vc4_regs.h` (audio sequence, register offsets) | `GPL-2.0` (unchanged) | review that nothing is copied (offsets are facts) |
| `src/kernel/hvs.c` | Linux `drm/vc4` (the Mitchell-Netravali filter kernel values, "come from" vc4) | `GPL-2.0` (unchanged) | regenerate the filter values from the formula |
| `src/kernel/vdec/hvs_yuv.c`, `hvs_yuv.h` | Linux `drm/vc4` `vc4_plane.c`, `vc4_regs.h` (word layouts, scaler set-up "follow" them) | `GPL-2.0-only` (unchanged) | review: layouts are likely facts |

Files that name Linux or other GPL drivers only as a reference for
hardware facts or behaviour (no code copied, per their headers and
section 2) were relicensed: `gamepad.c/.h`, `emmc2.c/.h`,
`v3d_regs.h` (its source is GPL-2.0+), `wifi_sdio.c`, `bt_chip.c`.
`usbhid.c` and `v3d.c/.h` have no licence line of their own and follow
`README.md`; so do our other files without one.

Also unchanged: `src/doom/sha1.c` (GPL-3.0-or-later) is now compatible
with our own code, but still not with the GPL-2.0-only exceptions above
(Doom is not built).
