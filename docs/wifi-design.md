# Wi-Fi for pinstant: design (phase 1, no code yet)

Status: **approved, in progress**, 2026-12-05, agent 🟫G. Rev 2 adds the
Emu68 study (§1a) and the user's decisions (§11). Phase W0 onward is under
way; §9 tracks it.

Goal: a downloadable "core" USB key boots into recovery, which fetches the
latest dashboard from the store. Most homes have no ethernet next to the TV,
so the console needs the Pi 400's onboard Wi-Fi. Wi-Fi is for the dashboard,
the mini-dash and recovery. It must never slow a game.

---

## 0. Hardware facts (checked, and one correction to the brief)

- **The Pi 400's Wi-Fi chip is a CYW43456 (BCM4345 rev 9), not a CYW43455.**
  Evidence:
  - Raspberry Pi's `firmware-nonfree` (trixie) has
    `brcmfmac43456-sdio.raspberrypi,400.{bin,txt,clm_blob}`, and no `,400`
    file for 43455.
  - Red Hat bug 2513587, from a Pi 400 Rev 1.0, logs:
    `using brcm/brcmfmac43456-sdio for chip BCM4345/9`.
  - Circle's chip table maps `0x4345 rev 9` to the 43456 files and
    `rev 6` to the 43455 files.

  The two are the same silicon family, with the same SDIO/backplane/SDPCM
  protocol, so one driver serves both. The firmware **files differ**, and so
  do their **licences** (§2) and **features** (§3). The driver reads the chip
  revision at probe time and loads the matching set. This costs nothing, and
  it also covers Pi 4B/CM4 boards if we ever care.
- **Bus.** SDIO 4-bit on the **legacy EMMC controller** (Arasan,
  SDHCI-compatible; ARM `PERIPHERAL_BASE + 0x300000`, the DT's `mmcnr`,
  GIC SPI 126). It is routed through **GPIO 34–39, ALT3**, with pulls
  `<none, up, up, up, up, up>` (34 = CLK, 35 = CMD, 36–39 = DAT0–3), as in
  `bcm2711-rpi-ds.dtsi` `sdio_pins`. The game-card slot uses EMMC2/SPI, so
  this controller is free for Wi-Fi.
- **Power.** `WL_ON` is line 1 of the firmware GPIO expander (`expgpio`,
  `bcm2711-rpi-400.dts` line names `BT_ON, WL_ON, …`). It is driven through
  the mailbox tag SET_GPIO_STATE `0x00038041`, GPIO `128 + 1`. `BT_ON`
  (line 0) stays low because we don't use Bluetooth.
- **Antenna/RF:** fixed on the board. The nvram `.txt` file carries the
  calibration, and the `.clm_blob` carries the regulatory tables.

## 1. Bare-metal approaches and prior art

| Source | What it is | Licence | Usable in our GPL-2.0-only kernel? |
|---|---|---|---|
| **Circle `addon/wlan`** (rsta2/circle) | Bare-metal C++. Its `ether4330.c` and `emmc.c` are **Richard Miller's Plan 9 bcm driver**, wrapped in a p9 compat layer (`p9*.cpp`). WPA comes from a **host `wpa_supplicant`** (a hostap fork in a submodule): the driver passes EAPOL (ethertype 0x888e) up to it. It supports 43430/43436/43455/**43456**, so it runs on a Pi 400. Its firmware Makefile fetches the blobs from RPi-Distro `firmware-nonfree` at build time and never commits them. | Circle's own files (`bcm4343.cpp`, `p9*.cpp`) are **GPL-3.0-or-later**. Its `Plan9License` file says the Plan 9 parts are under **GPL-2.0** (the Berkeley/Alcatel-Lucent release). | **We can't copy Circle's own GPL-3 code** into a GPL-2.0-only kernel. We **may** use the Plan 9 originals (`ether4330.c`, `emmc.c`). |
| **Plan 9 / 9front `ether4330.c`, `emmc.c`** (bcm port, R. Miller) | The original of Circle's driver: about 2,700 lines of C that cover SDIO, backplane, firmware/nvram/CLM download, SDPCM/BCDC ioctls, scan, join and WEP/WPA keys. Plan 9's `aux/wpa` does the WPA handshake in user space. | GPL-2.0 (UC Berkeley release) or **MIT** (Plan 9 Foundation 2021 relicence; 9front is MIT). | **Yes.** This is the best starting point: plain C, small, and already proven on 43455/43456. |
| **Linux brcmfmac** (`drivers/net/wireless/broadcom/brcm80211/brcmfmac`) | The reference for the full SDIO bus (`sdio.c`, `bcmsdh.c`), chip handling (`chip.c`), firmware features (`feature.c`, which detects the firmware supplicant through the `sup_wpa` iovar) and the cfg80211 glue (SAE, PMF, keys). | **ISC** (permissive). | **Yes**, to read and to port pieces from. It is too big to port whole, and much of it is Linux plumbing. |
| **hostap `wpa_supplicant`** | A complete host supplicant: WPA2-PSK, WPA3-SAE (including H2E), PMF. | **BSD-3-Clause**. | **Yes.** It is large, though: Circle's port needs an OS shim, threads and timers. We'd lift only `sae.c`, `wpa_common.c` and the crypto. |
| **Embassy `cyw43`** (Rust) and **Infineon `cyw43-driver`** (Pico W) | Drivers for CYW43439 over **gSPI**, not SDIO. Their ioctl/iovar/event layer is the same BCDC protocol and makes a clean reference. Both use the **firmware supplicant** (`sup_wpa`, `wsec_pmk`) because the 43439 firmware has it. | Embassy: MIT/Apache-2.0. `cyw43-driver`: its own licence, free only on RP2040/RP2350 (**not usable**). | Embassy: yes, read under MIT. |
| **Infineon WHD** (wifi-host-driver) | Infineon's official RTOS host driver for SDIO/SPI. | **Apache-2.0**. | **No.** The FSF holds Apache-2.0 incompatible with GPL-**2.0**-only. Read it for facts only, and copy nothing. |
| **Ultibo** (FreePascal bare-metal) | Has a Pi Wi-Fi driver. | LGPL-2.1 with a static-link exception. | Licence-compatible but written in Pascal: reference only. Not checked in detail. |

| **Emu68 `WiFiPi.device`** (michalsc, PiStorm; §1a) | Bare-metal SANA-2 driver for Pi 3/Zero 2/4/CM4, plain C, about 8,700 lines. It covers SDIO on the legacy EMMC, chip bring-up, firmware/CLM upload, escan, join and `wsec_key`. WPA is done by the **host**: `sup_wpa=0`, and EAPOL is passed up. | **No LICENSE file**; GitHub shows none. Only `mbox.c` carries an MPL-2.0 header. The OpenBSD `bwfm` headers it includes are ISC. Emu68 itself is MPL-2.0. | **Reference only**, for the files without a licence header (all rights reserved by default). MPL-2.0 files *could* be combined with GPL-2.0 (MPL §3.3 lists GPL-2.0 as a Secondary Licence), but we don't need to. The ISC `bwfm` headers are usable. |
| **OpenBSD `bwfm`** (`sys/dev/ic/bwfm.c`, `sys/dev/sdio/if_bwfm_sdio.c`) and net80211 | Patrick Wildt's compact rewrite of brcmfmac: SDIO, chip, BCDC, and a host 4-way handshake through net80211 (`ieee80211_pae_input.c`). | **ISC** (driver) and BSD (net80211). | **Yes.** It is the cleanest copyable source, and the base of Emu68's register headers. |

**Recommendation (rev 2).** Write our own C driver (GPL-2.0) in
`src/kernel/wifi_*.c`. `build.sh` already compiles every `src/kernel/*.c`, so
no build edit is needed.
- **Base:** port the copyable pieces from **OpenBSD `bwfm` (ISC)** and the
  **Plan 9 `ether4330.c` (GPL-2/MIT)**.
- **Cross-checks:** **brcmfmac (ISC)**, and **Emu68's `WiFiPi.device`** as a
  reference that is already proven on BCM2711, but copy no code from it.
- **Style:** our own polled, single-threaded lwIP model replaces the RTOS
  tasks.
- **SDHCI side:** reuse what `src/kernel/emmc2.c` already learned on this SoC
  (32-bit-only register access, bounded waits).

### 1a. What Emu68 (PiStorm) changes

The user pointed at Emu68's working Wi-Fi. Studied from
`github.com/michalsc/WiFiPi.device`, last pushed 2025-12-30.

**It confirms the design:**
- The **host does WPA**. `unit.c` sets `sup_wpa = 0`, and EAPOL (0x888e)
  frames go up to the SANA-2 stack. AmigaOS's Wireless Manager runs the
  handshake and hands the keys back through `S2_SETKEY`, which ends in
  `wsec_key`. This matches §3: our own small supplicant takes the Wireless
  Manager's place.
- **The same bring-up recipe works on BCM2711** (`init.c`):
  1. `GPFSEL3` (GPIO 30–39) set to ALT3 for 34–39;
  2. BCM2711 pull register `0xEC` set to pull-up on 35–39;
  3. mailbox clock 1 (EMMC) enabled and its rate read;
  4. ext GPIO `128+1` (WL_ON) toggled 0 → 1;
  5. SDHCI in **PIO**, 10-bit clock divider (normal clock, then 4-bit bus via
     CCCR 7), block size 512 for F2 and 64 for F1.

  The 32 kHz GPCLK2 code is `#if 0`: the Pi 4 doesn't need it.
- Firmware is matched on DT model + chip id + rev mask, the same idea as our
  rev 6 / rev 9 check. Its CM4 table holds 43455 (rev mask 0x0040) and
  **43456 (rev mask 0xffb0)**.

**What it adds:**
- `bus:txglom` is set to 0 before the firmware starts, then `bus:txglom=1`
  and `txglomalign=4` once it runs. `roam_off=1` lets the host choose the AP.
  The event mask is set before `escan`.
- The join path parses the RSN/WPA IEs, then sets `wsec`, `wpa_auth` and
  `mfp` (PSK, PSK-SHA256, SAE). A tidy model for `wl_join()`.
- **A risk note:** Emu68's model table has **no `raspberrypi,400` entry**
  (only 4-model-b and CM4), so Emu68 Wi-Fi on a Pi 400 is unconfirmed. The
  43456 is proven on CM4 boards. We key on chip id/rev, not on the DT model.
- Its bundled `brcmfmac43456-sdio.bin` is an older build (495,898 bytes)
  than RPi-Distro's current one (593,869 bytes). If the current blob
  misbehaves, that older blob is a known-good fallback to try.

**What it doesn't change:** the licence route (copy nothing from it), the
lwIP integration, or the UX.

## 2. Firmware blobs and their licences

Files per chip (sizes from RPi-Distro `firmware-nonfree`, trixie branch):

| Chip (Pi) | Firmware | nvram | CLM | Licence |
|---|---|---|---|---|
| **43456** (Pi 400) | `brcmfmac43456-sdio.bin` (593,869 B), version **7.45.96.252** "…-mfp-…-extsae-…-rpi" | `brcmfmac43456-sdio.txt` (2,053 B) | `brcmfmac43456-sdio.clm_blob` (7,163 B) | **Synaptics** Wireless Connectivity Devices EULA (binary distribution) |
| **43455** (Pi 4B, CM4, 500) | `cyfmac43455-sdio-standard.bin` (616,233 B, **7.45.286**) or `-minimal.bin` (548,728 B, **7.45.241**) | `brcmfmac43455-sdio.txt` (2,074 B) | `cyfmac43455-sdio.clm_blob` (2,676 B) | **Cypress** (now Infineon) Wireless Connectivity Devices EULA; Debian's tag is `binary-redist-Cypress` |

The `,400`/`,4-model-b` names are symlinks to these files. We'd store them on
the key under their chip names.

**What the licences allow** (both EULAs say the same in this respect;
full text is in `debian/copyright` of `firmware-nonfree`):
- Allowed: you may "reproduce and distribute the Software in **object code
  form only**, solely for use in connection with [Synaptics | Cypress]
  integrated circuit products". That is exactly our use: unmodified blobs,
  loaded into the Wi-Fi chip.
- Forbidden: modifying, reverse engineering, and using the software for
  anything else. There is no fee and no notice requirement beyond not
  removing notices. Ship the licence text next to the blobs anyway, as
  Debian does.
- An oddity: the "Proprietary Rights" clause also says "you may not … (ii)
  copy the Software" except where the agreement allows otherwise. The grant
  above is that permission. Debian, Raspberry Pi OS and Circle all
  redistribute these files on this basis.
- The `.txt` nvram files are Broadcom/Linaro board data, and Debian lists
  them under the same Cypress terms.

**GPL interaction.** The blobs run on the Wi-Fi chip's own Cortex-R4, not on
our CPU. Shipped as **separate files** that the driver loads (Linux's model),
they are mere aggregation and don't touch our GPL-2.0 licence. **Embedding them
in `kernel8.img`/`boot.img` as C arrays is murkier**, so we won't.

**Where they live:**
- **Not in git** (either repo). The licence would allow it, but keeping
  non-free blobs out of our GPL/MIT repos is cleaner, and it is what Circle
  does. The build fetches them from a **pinned RPi-Distro commit** and checks
  their sha256.
- On the core key: `/system/firmware/wlan/` holds the files above, plus
  `LICENCE.synaptics`, `LICENCE.cypress` and a `manifest.json` (names,
  sha256, source commit). Note that this is **outside `boot.img`**: recovery
  must reach Wi-Fi even when no dashboard is installed, so the blobs can't
  live in a shell package, and they shouldn't be inside the kernel image.
- Updates come as a small **system package** from the default store
  (`org.pinstant.firmware.wlan`, with a new `type: "firmware"` or reusing
  `type: "os"` handling; 🟧E/🟨C decide). It is verified the same way as the
  OS package. The store redistributes the files unmodified with the licence
  text, which the EULA allows. The user decides whether we host them at all
  (§11: decided, our store hosts them).
- The `mkbootdrive.py` core-key build (🟧E) copies them in. Without them,
  Wi-Fi is simply "not available" and ethernet still works.

## 3. WPA2 / WPA3-PSK: firmware supplicant or host?

The **firmware build tags** (the feature list in each blob's version string)
answer this, and they differ by chip:

| Firmware | `idsup` (in-dongle supplicant, `sup_wpa`) | `extsae` (host-driven SAE) | `mfp` (802.11w PMF) |
|---|---|---|---|
| 43456 7.45.96.252 (**Pi 400**) | **no** | yes | yes |
| 43455 standard 7.45.286 | **no** | yes | yes |
| 43455 minimal 7.45.241 | yes | no | yes |

So **on the Pi 400 the firmware can't do the WPA2 4-way handshake itself.**
The 43439 drivers (Pico W) depend on the firmware supplicant, which this
firmware lacks. At bring-up we confirm this through the `cap` iovar, the
runtime truth that brcmfmac's `feature.c` also uses. We use `sup_wpa=1` with
`wsec_pmk` **if** a future blob reports `idsup`; otherwise we use the host
path:

- **WPA2-PSK (v1): a small host supplicant of our own**, about 800–1,200
  lines in `src/wifi/wpa.c`.
  - EAPOL-Key 4-way handshake and group-key handshake for AKM 2 (PSK, with
    CCMP), and AKM 6 (PSK-SHA256) where the AP requires PMF.
  - Crypto: PRF/HMAC-SHA1, HMAC-SHA256, AES key unwrap (RFC 3394), CCMP
    keys, plus PBKDF2-HMAC-SHA1 to turn a passphrase into the PMK. We need
    SHA1/HMAC/AES (small, permissive, or written fresh); `src/lib/sha256.c`
    already exists.
  - Keys go to the firmware with `WLC_SET_KEY` (`wsec_key`), the same as
    Plan 9 `ether4330.c` and hostap's driver_nl80211 do through brcmfmac.
  - References: Plan 9 `aux/wpa.c` (MIT) and hostap `wpa.c` (BSD).
  - This also handles the common **WPA2/WPA3 transition** networks, which
    accept WPA2-PSK clients.
- **WPA3-SAE-only networks (later phase):** the firmware has `extsae`. The
  host runs SAE commit/confirm (P-256 ECC, hunting-and-pecking plus H2E)
  through the firmware's external-auth events and management-frame TX, then
  runs the same 4-way handshake with PMF mandatory. Sources:
  - hostap `sae.c` (BSD);
  - EC math from **BearSSL** (MIT; also our likely TLS library, see
    `src/lib/http.h` "TLS transport can slot in later") or mbedTLS (dual
    Apache-2.0 **or GPL-2.0-or-later**, which is fine).
  
  The effort is real (§9). WPA3-only home networks are still uncommon.
- Out of scope: **802.1X/Enterprise, WEP, open networks with captive
  portals.** Open networks without a portal work for free.

## 4. lwIP integration: a second netif

Today: `src/net/net.c` (🟩B) runs one `netif` (`nif`, GENET), `NO_SYS=1`,
polled from `net_poll()` on the main loop; `netif_set_default(&nif)`;
`dhcp_start`. The Wi-Fi interface follows the same pattern:

- `src/wifi/wifi_netif.c` adds a second `struct netif` (name `wl`,
  MTU 1500, `NETIF_FLAG_ETHARP | ETHERNET | BROADCAST | IGMP`, so mDNS works)
  with `ethernet_input`.
  - `linkoutput` copies the pbuf chain into the SDIO TX bounce buffer behind
    the 4-byte BDC header and sends it on SDPCM channel 2 (data), honouring
    the firmware's TX credit window.
  - RX: SDPCM data frames lose their BDC header, go into a `PBUF_POOL` pbuf,
    and then to `netif->input`.
  - Control (channel 0: ioctl/iovar) and events (channel 1: `WLC_E_*`) stay
    inside the driver.
- **Link state:** `netif_set_link_up/down` follows the join/deauth events.
  DHCP runs per netif (lwIP supports that). The lease and IP go to
  `net_status`.
- **Default route:** ethernet when GENET has an IP, else Wi-Fi. It switches
  on netif status callbacks; open sockets on the old interface are allowed to
  fail (the dashboard retries downloads already; `http.c` supports resume).
  lwIP picks the output netif per route. Because both are usually on the same
  /24, the default netif decides, which is what we want.
- **Memory:** both netifs share the pool (`PBUF_POOL_SIZE 768`, `MEM_SIZE
  512K`). Wi-Fi's real throughput (about 30–90 Mbit/s on 5 GHz over SDIO) is
  below the GPIO-routed GENET's, so the current sizes are enough. Driver
  memory: about 64 KB for SDIO bounce buffers plus about 16 KB for the scan
  table. The firmware is streamed from FatFs in chunks, never held whole.
- **Hooks needed in `src/net/` (🟩B owns it; I edit nothing there).** These
  are proposed as PLATFORM_PLAN lines for 🟩B to accept or reshape:
  1. `net_netif_register(struct netif *n, int kind)`: net.c owns DHCP, the
     default-route policy, mDNS and the status for every netif. `kind` =
     `NET_IF_ETH | NET_IF_WIFI`.
  2. `net_poll()` calls a weak `wifi_poll()` (no-op when not linked in), the
     same way it services GENET.
  3. `struct net_status` gains (appended) `iface` (which one is the default),
     `wifi_state`, `ssid[33]`, `rssi`, `channel`.
  4. `remote.c`'s LAN-only source check must accept the Wi-Fi netif's subnet
     too, and its file API must **refuse to serve `system/wifi.json`** (§5).
     That is 🟩B's file, so I only raise it here.
- In the ABI, `struct pin_net_info` is size-versioned (`size` in/out), so new
  fields can be appended after `_reserved` without breaking anyone:
  `iface_kind`, `wifi_state`, `ssid[33]`, `rssi_dbm`. `pin_shell_net_info`
  (0.8) gains the same. `PIN_EV_NET_CHANGED` (49) already exists to signal
  changes.

## 5. Config storage: `system/wifi.json`

```json
{
  "schema": 1,
  "country": "GB",
  "enabled": true,
  "networks": [
    { "ssid": "MyHome",
      "pmk": "9f1c…64 hex chars…",
      "security": "wpa2-psk",
      "hidden": false,
      "priority": 0,
      "added": "2026-12-05T17:00:00Z",
      "last_ok": "2026-12-05T17:02:11Z" }
  ]
}
```

- **The PSK is stored as the derived key (PMK), not the passphrase. This is
  feasible for WPA2.** PMK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32
  bytes), the same as `wpa_passphrase` gives. It takes about 10–30 ms on an
  A72, or is done by the writer (§6a). The firmware/host handshake needs only
  the PMK.
- What hashing buys and doesn't: someone who reads the key can still join
  *that* network, because the PMK is the network credential. They can't
  recover the passphrase, which people often reuse elsewhere. There is no real
  encryption, because there is no hardware secret store on a removable key.
  Say so in the UI ("Your Wi-Fi key is stored on the system key").
- **The catch:** WPA3-SAE needs the **passphrase**, not the PMK. For a future
  WPA3-only network the entry would need `"sae_password"`, or the user types
  it again. Decided: PMK only (§11).
- An optional `"passphrase"` field is accepted **on input only**: a writer
  that can't run PBKDF2 can put it there. The console converts it to `pmk` on
  first read and rewrites the file without it (atomic temp + rename, the same
  as `system/` files today). Unknown members are kept on rewrite (the
  `remote.json` rule).
- `country`: an ISO alpha-2 code for the CLM regulatory domain. It is
  required for legal channel/power limits. Default: the writer's choice, else
  `"XX"` (world-safe: passive scan only on restricted channels, conservative
  power).
- The file is never logged, never sent off the console, refused by the remote
  tools file API, and never committed to any repo.

## 6. Setup UX

**User decision (coordinator, 2026-12-05):** Wi-Fi setup lives in the
**kernel's mini-dash** (the Home-key system overlay, §6c), not in any
dashboard. It looks the same under every dashboard and in recovery, and
dashboard styling never touches it. Dashboards only **link** to it.

### 6a. Pre-filled when the core key is made

- `mkbootdrive.py` (🟧E) gains `--wifi-ssid`, `--wifi-pass` (or a prompt)
  and `--country`. It computes the PMK locally and writes `system/wifi.json`.
  The passphrase never touches disk.
- **Download page:** if the page offers "add your Wi-Fi now", the PBKDF2 must
  run **in the browser** (WebCrypto `PBKDF2`/SHA-1), and the page writes
  `wifi.json` into the image/zip **client-side**. The SSID and passphrase
  must never reach our server. If the page can't build the image client-side,
  it offers a small `wifi.json` download for the user to drop onto the key
  instead (the key is FAT32, so any PC can write it). 🟨C owns the page; this
  is a constraint for them.

### 6b. In the mini-dash: network picker and on-screen keyboard

- **Where the code lives:** a kernel "system UI" module, `src/kernel/sysui/`:
  - `sysui.c`: the page stack, focus, input mapping and drawing helpers;
  - `sysui_wifi.c`: the Wi-Fi page;
  - `sysui_osk.c`: the on-screen keyboard.
  
  It is CPU-drawn with the same design-system primitives and
  `recovery_font.h` faces as `recovery.c`, so the mini-dash, recovery and
  this page all look alike.
- **One renderer, two hosts:**
  1. **Mini-dash:** drawn into a CPU buffer that the HVS shows as the
     overlay's own plane, above whatever runs. The game/dashboard GL state is
     never touched (§6c). The current `hvs_set_overlay()` planes are opaque
     XRGB. A panel-shaped opaque plane works as is; a translucent scrim
     needs an ARGB plane variant in `hvs.c`.
  2. **Recovery:** drawn full-screen into the recovery framebuffer.
- **Today the mini-dash itself doesn't exist.** `loader_overlay_toggle()` in
  `loader.c` is a stub that pauses and resumes. The Wi-Fi page needs the
  overlay framework (plane, input routing, page stack) first. Who builds it is
  Decided: 🟫G builds it (§11).
- **Page flow:**
  1. **Wi-Fi** shows a status row with a toggle (on/off), the current
     network, signal, IP, and "Forget".
  2. **Networks** is the scan list: one row per SSID with the strongest BSS
     first, then signal bars, a lock icon, and "WPA3 only, not supported yet"
     rows dimmed. Scanning uses `escan` and refreshes every 10 s while the
     page is open; a scan takes about 2–4 s across 2.4 + 5 GHz.
  3. **"Other network…"** handles a hidden SSID through the keyboard.
  4. Picking a secured network opens the **passphrase field + on-screen
     keyboard**, with "Show password" on by default (a TV in a living room;
     typing errors are the main failure).
  5. **Connect** shows progress (associating, then handshake, then DHCP, then
     a store reachability check), then success or a plain-language error:
     wrong password (4-way handshake MIC fail), network not found, no IP
     address, internet unreachable.
- **On-screen keyboard:** a QWERTY grid with layers (abc / ABC / 123 / symbols)
  plus space, backspace, ←/→ and done.
  - **Gamepad:** D-pad/stick moves, A types, B backspaces, X toggles shift,
    Y switches layer, Start = done; LB/RB move the cursor.
  - **Keyboard:** physical typing goes straight into the field, while the
    arrows and Enter still drive the grid. Physical typing needs a **keyboard
    layout**: HID usages are positions, not characters, and Pi 400 units ship
    with country layouts (UK/US/DE/FR/ES/IT/JP/Nordic…). 
    Decided: US layout for now (§11).
  - Paste isn't possible, so "Show password" plus a large monospace field
    matter.
- **Country** appears on first setup, preselected from the timezone setting
  when there is one.
- **How dashboards open it:** a new appended ABI entry,
  `int sys_open_page(uint32_t page)`, with `PIN_SYSPAGE_WIFI = 1` (and room
  for others: display, audio, controllers…).
  - Any program may call it (it only opens kernel UI that the user then
    drives), but shells are the expected callers.
  - The caller receives `PIN_EV_PAUSED` while it is open, then `RESUMED`
    and, if anything changed, `PIN_EV_NET_CHANGED`.
  - libpinshell wraps it as `pin_shell_open_system_page(PIN_SHELL_PAGE_WIFI)`
    (pin_shell.h 0.8, 🟪D/🟧E). The dashboard's Settings › Network shows only
    the status (`pin_shell_net`) and an "Open Wi-Fi settings" button. It
    never draws a picker.
  - The ABI table is owned by 🟧E/🟦A (append-only), and pin_shell.h by
    🟪D. These are proposals for them.

### 6c. Recovery: automatic, plus ethernet as the zero-config fallback

- Recovery starts the network as now. **Ethernet with a cable needs nothing:**
  DHCP and the download start as today.
- **Wi-Fi with `wifi.json`:** recovery shows "Connecting to MyHome…" in its
  `RECOVERY_DL_OFFLINE` state (the existing `status`/`status_sub` lines),
  then downloads as normal.
- **Opening the picker automatically.** Recovery opens the same mini-dash
  Wi-Fi page by itself when all of these hold:
  - there is no ethernet link after about 3 s;
  - Wi-Fi hardware and firmware are present;
  - `wifi.json` is missing, **or** every saved network failed (not found, or
    wrong password), **or** there is still no IP after about 20 s.

  Closing the page returns to recovery, which then retries the download. A
  "Wi-Fi settings" button stays on the recovery screen in every case.
  `recovery_state_t` grows an appended `net` block (iface, ssid, state), and
  `recovery_frame()` gains the button. 🟪D/🟧E own that file; this is a
  proposal.
- **No firmware on the key** (an old or hand-made key): Wi-Fi isn't
  available, and recovery says "Connect an ethernet cable, or remake the key
  with Wi-Fi" plus the remote-tools IP (if any) as today.

## 7. Boot time and game-speed impact

**Rule: zero Wi-Fi work on the game's frame budget unless the game asked for
`net`.**

- **Boot:** Wi-Fi bring-up is **never on the boot path.** The kernel starts
  `wifi_start()` as a background state machine after the system drive mounts
  (the firmware lives on the key) and runs it from `net_poll()` in small time
  slices (≤ 1 ms per call). The boot screen, then the dashboard, appear
  exactly as fast as today. Expected background timeline, to be measured:

  | Step | Time |
  |---|---|
  | `WL_ON` power-up | ~150 ms |
  | SDIO enumeration | ~50 ms |
  | Firmware upload (~600 KB over 4-bit SDIO, PIO, 25–50 MHz) | ~100–250 ms |
  | HT clock + firmware boot | ~100 ms |
  | CLM load | ~20 ms |
  | Directed scan on the last-known channel (~0.1 s; full scan ~2–4 s) | 0.1–4 s |
  | Join + 4-way handshake | ~0.2–0.5 s |
  | DHCP (faster with lease reuse) | ~0.3–2 s |
  | **Total: online about 1–3 s after the key mounts** | |

  Ethernet stays as fast as now. When a cable has link **and** `wifi.json`
  is absent, Wi-Fi isn't even powered.
- **In games:** the kernel is single-core and polled (`netabi_pump()` calls
  `net_poll()` per ABI pump). Policy:
  - **Game without `net` permission** (all today): `wifi_poll()` returns at
    once. The firmware stays **associated in power-save (PM2)** with its own
    keep-alives. It queues and drops received frames by itself, and nothing
    runs on the ARM. The cost is one predicted-not-taken branch per pump.
    When the dashboard or mini-dash comes back, the driver drains the backlog
    and renews DHCP if needed. If the AP dropped us meanwhile, a fast
    reconnect on the known channel takes about 0.5 s.
  - **Game with `net`** (later): Wi-Fi service has a hard per-frame time
    budget (for example ≤ 250 µs, the same as `remote_poll_ingame`). Work is
    gated on the SDIO card-interrupt bit, a single MMIO read, so an idle link
    costs well under 1 µs per frame.
  - **Opening the mini-dash pauses the game,** so the Wi-Fi page may use as
    much CPU as it likes then.
  - The user decides between associated power-save and fully off during games
    (decided: associated PM2, §11).
- **Not interrupt-driven at first.** The Wi-Fi IRQ (GIC SPI 126) could later
  wake a polled worker. Parking Wi-Fi on a spare core (cores 1–3 are idle in
  the spin table) is a later option if `net` games ever need sustained
  throughput. Not needed for v1.

## 8. Driver structure (rev 2)

`build.sh` compiles every `src/kernel/*.c`, so the driver lives there and
needs no build edits. It is always built (no build switch since 2026-12-05);
at run time it needs the firmware files on the key. The lwIP glue has to
compile with the net group's include paths, so it goes in `src/net/` once 🟩B
agrees (§4 hooks).

```
src/kernel/wifi_sdio.[ch]  legacy EMMC (Arasan SDHCI) as an SDIO host: GPIO34-39 ALT3 +
                           pulls, mailbox EMMC clock + WL_ON, CMD0/5/3/7, CMD52, CMD53
                           byte + block mode, 4-bit, card-IRQ status bit, PIO
wifi_chip.[ch]             backplane window, chip id/rev, EROM core scan, core reset
                           (ARM CR4, SOCRAM/TCM), firmware + nvram upload, HT clock, KSO
wifi_bcdc.[ch]             SDPCM framing, sequence/credit flow, BCDC ioctl/iovar, events
wifi.[ch]                  public API + state machine: power -> fw -> CLM/country ->
                           scan -> join -> keys -> up; PM2, reconnect; time-sliced from
                           wifi_kernel_frame()
wifi_wpa.[ch]              EAPOL 4-way + group handshake, PRF/PBKDF2 (later: SAE)
wifi_crypto.[ch]           SHA1, HMAC-SHA1/256, AES-128 + key unwrap (RFC 3394)
wifi_cfg.[ch]              system/wifi.json read/write, passphrase -> PMK conversion
src/net/wifi_netif.c       (🟩B's dir, by agreement) lwIP netif glue (§4)
src/kernel/sysui*.[ch]     mini-dash framework (overlay plane, pages, input), Wi-Fi page,
                           on-screen keyboard (§6b)
tools/wifi-firmware/       fetch.py: pinned RPi-Distro commit + sha256 -> system/firmware/wlan
```

## 9. Phased implementation plan

Estimates are in agent working days, including on-Pi debugging. The Pi
hardware lock is shared, so calendar time will be longer.

| Phase | Scope | Est. | Exit test |
|---|---|---|---|
| **W0** | Fetch and pin the firmware (build script, sha256, licence files), add it to `mkbootdrive`, and lay out `system/firmware/wlan/`. | 0.5–1 | The core key has the files; a checksum test passes. |
| **W1** | SDIO host on the legacy EMMC: `WL_ON` through the mailbox, enumerate, CMD52/53, 4-bit, read the chip id/rev (expect 0x4345 rev 9). | 2–4 | The boot log prints the chip id/rev and CIS. |
| **W2** | Chip bring-up: backplane, core reset, firmware + nvram upload, HT clock, F2 up, BCDC ioctl, `ver`, `cap`, CLM load, country, MAC. | 4–7 | The log shows the firmware version string and `cap` (this confirms §3's idsup/extsae table). |
| **W3** | Scan + join an **open** test AP, the lwIP `wl` netif, DHCP, ping/HTTP. Needs 🟩B's net.c hooks (§4). | 3–5 | Recovery downloads the dashboard over an open AP. |
| **W4** | **WPA2-PSK** host handshake + GTK rekey, PMF-capable (AKM 6), `wifi.json` read/convert/write, default-route policy, reconnect. | 3–5 | Joins a WPA2 home AP and a WPA2/WPA3 transition AP; survives a rekey and an AP reboot. |
| **W5** | System UI: `sysui` framework (if the mini-dash doesn't exist yet), the Wi-Fi page, the OSK (pad + keyboard), recovery auto-open, the `sys_open_page` ABI + `pin_shell` 0.8 wrapper. | 5–8 (+3–5 for the overlay framework) | A no-ethernet core key in a fresh home reaches the dashboard using only a gamepad. |
| **W6** | Game-time policy (PM2, poll gating), boot-time measurement, power-off/suspend paths, robustness (DFS channels, hidden SSIDs, wrong password, out of range), and docs. | 3–5 | Frame-time A/B in a game with Wi-Fi associated shows no difference; timings are recorded. |
| **W7** (later) | WPA3-SAE via `extsae` + mandatory PMF; optional 43455/Pi 4B testing. | 5–10 | Joins a WPA3-only AP. |

**Wi-Fi v1 (W0–W6): about 21–35 agent-days of work, plus 3–5 days for the
mini-dash framework** if nobody has built it by then. Most of the variance is
in W1/W2 hardware bring-up.

**Risks:**
1. **Bring-up on undocumented silicon.** The Arasan-on-BCM2711 SDIO quirks
   and the HT-clock/KSO sequence are known to Linux and Plan 9 but are not
   documented anywhere. The Red Hat bug shows the "HT Avail timeout"
   failure mode when the firmware or sequence is wrong. **Mitigation:**
   follow Plan 9's sequence step by step, and log every register stage
   through klog / remote tools.
2. **No firmware supplicant on the 43456.** Recorded in the build tags and
   to be confirmed through `cap` in W2. The host WPA2 code is required, which
   is already planned.
3. **WPA3-only networks** won't work until W7. The UI must say so clearly.
4. **Regulatory:** the country must be right. A wrong code can be illegal
   (channels/power). Mitigation: `XX` default plus explicit choice.
5. **Firmware licence/hosting:** decided (§11). Our store hosts the
   unmodified blobs with their EULA text, and `core.zip` includes them.
   They stay out of git.
6. **Hardware lock contention** with the other agents. W1–W2 need many short
   boot cycles; the remote-tools `deploy-os` path cuts that cost.
7. **Shared code owners:** net.c (🟩B), the ABI (🟧E/🟦A), recovery and
   pin_shell (🟪D), the core-key tool (🟧E), the download page (🟨C). Every
   hook is listed above as a proposal for the owner.
8. **Keyboard layouts** for physical typing (US only for now, §11).

## 10. Sources

- RPi-Distro `firmware-nonfree` (trixie): `debian/added-firmware/{brcm,cypress}/*4345*`
  and `debian/copyright` (Synaptics and Cypress EULAs). The firmware feature
  tags come from the version strings inside the blobs, read 2026-12-05.
- Circle `addon/wlan`: `ether4330.c`, `emmc.c`, `Plan9License`,
  `firmware/Makefile`, `.gitmodules` (hostap); licence GPL-3.0.
- Raspberry Pi Linux `rpi-6.12.y`: `bcm2711-rpi-400.dts` (expgpio line
  names), `bcm2711-rpi-ds.dtsi` (`mmcnr`, `sdio_pins`).
- Red Hat bugzilla 2513587 (Pi 400 = BCM4345/9 = 43456).
- Linux `brcmfmac` (ISC): `feature.c` (`sup_wpa` → FWSUP), `sdio.c`, `chip.c`.
- Infineon community thread on SAE offload/`extsae` on CYW43455.
- In this repo: `PLATFORM_PLAN.md` §3a, §6b, §6c, §6d; `src/net/net.[ch]`,
  `lwipopts.h`, `net_abi.c`; `src/kernel/loader.c` (overlay stub), `hvs.h`,
  `recovery.h`, `pin_abi.h`, `src/ui/pin_shell.h`.

## 11. Decisions (user, 2026-12-05)

1. **Wi-Fi is not a blocker.** The core key ships with ethernet first; Wi-Fi
   follows as an OS update.
2. **Firmware:** our store hosts it, unmodified, with its licence text, as a
   system package. It also goes in `core.zip`.
3. **`wifi.json` keeps only the derived key (PMK).** WPA3-only networks, when
   they come (W7), will ask for the password again.
4. **During games:** the radio stays associated in the chip's power-save mode
   (PM2), with zero host polling.
5. **Coordinator defaults** (not objected to):
   - WPA3-only waits for W7.
   - Country is asked during first setup, preselected from the
     timezone/locale, with `XX` as the fallback.
   - US physical keyboard layout plus the on-screen keyboard; a layout
     setting comes later.
   - 🟫G builds the mini-dash overlay framework.

## 12. Status (2026-12-05 evening)

- **W1–W2 work on hardware.** On the Pi 400, firmware 7.45.96.252 is ready about 0.7–0.85 s after power-on. Bring-up is polled within a per-frame budget: the power, HT, ALP and F2 waits are polled, and the firmware is written in 2 KB pieces with a 3 ms budget and read in 4 KB pieces, each read taking at most 1.7 ms. When it finishes, it logs the slowest frame of each step. The remaining one-off cost is FatFs `f_open` on the USB key, which took about 26 ms in one frame.
- **The mini-dash works on hardware.** Home opens the panel over the dashboard, the Wi-Fi page scans (`escan`), and the panel closes again.
  - The scan found 9 networks, with signal strength and padlock icons.
  - The Wi-Fi netif `w0` is registered with net.c.
- **Not yet tested on hardware:**
  - Joining an open network (W3). The code path is: SET_SSID, then the LINK event, then the netif link comes up, and net.c starts DHCP.
  - The WPA2-PSK supplicant (W4, `wifi_wpa.c`): 4-way handshake, group rekey, keys installed through `wsec_key`, our RSN IE taken from `assoc_req_ies`.
  - The crypto passes known-answer tests in `test/wifi_crypto_test.c`: SHA-1, PBKDF2 against IEEE vectors, PRF from annex J, AES-128, and RFC 3394 unwrap.
- **Still to do:**
  - Store `wifi.json` (PMK per SSID) and auto-join at boot.
  - Expose the new fields to the ABI (🟧E).
  - Measure frame cost fairly against a release build. The 18:30 run was disturbed: someone else's key presses launched Quake during the locked slot.

### 12a. Update (2026-12-05 night, 🟫G)

- **WPA2 join, remembered networks and join at boot work on hardware**
  (712d379). The home AP is WPA2/WPA3 transition mode on channel 11.
- **`system/wifi.json` as implemented** (`src/kernel/wifi_store.c`): a
  smaller format than §5. Unknown members aren't kept on rewrite yet.
  ```json
  {"version":1,"enabled":true,"country":"GB","last":"MyHome","networks":[
   {"ssid":"MyHome","security":"wpa2","pmk":"<64 hex>"},
   {"ssid":"Cafe","security":"open"}]}
  ```
  - At most 8 networks, most recent first.
  - Before a save that changes the file, the previous good file is copied
    to `wifi.json.bak`.
  - A save that would write identical bytes is skipped, so a boot join or a
    rejoin doesn't rewrite the key each time.
  - A load that finds `wifi.json` missing, empty, cut short or not a JSON
    object uses the `.bak`.
  - Host tests: `sh test/wifi_store_host/run.sh`.
- **The AP dropped us 20–40 s after joining** (`deauth 6/7`: class-3 frame
  from a non-associated station). Changes so far:
  - `roam_off=1` and `bcn_timeout=4` are now set before joining, as §1
    always said and as brcmfmac does with roaming off.
  - Rejoin with backoff after any unexpected link loss, and for the boot
    join: 1, 2, 5, 10 and 30 s, then every 60 s. The mini-dash shows
    "Reconnecting to …".
  - A resent 4-way message 3/4 is answered again, but the keys are not
    reinstalled (that would reset the packet numbers).
  - Diagnostics, public fields only:
    - every EAPOL-Key frame after the 4-way (info, lengths);
    - group-key handling;
    - EAPOL frames from another sender;
    - the deauth sender, uptime and RSSI;
    - the ROAM, MIC_ERROR and BCNLOST events.
- **Mini-dash:**
  - A Wi-Fi On/Off switch (saved as `"enabled"`; off leaves the chip
    unpowered).
  - A remembered network joins with its stored key, without asking for the
    password. It asks again only after a wrong-key failure (4-way MIC).
  - Menu on a saved or connected network opens Disconnect and "Forget this
    network".
  - The country is saved in `wifi.json` and applied at boot.
