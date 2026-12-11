# Stream server: can the console stream its own screen?

Feasibility note (⬜H, 2026-12-05). The user asked: "since cpu 0 will be the arbiter of the final
image, would it be possible to offer an OS level moonlight/vnc/custom server?"

Short answer: **yes, in stages.** A low-rate debug view is cheap and could come first. A real
remote-play stream needs the SMP split (a core that is not the game's) and either the
VideoCore H.264 encoder or a light codec (MJPEG or tile diffs). GameStream (Moonlight)
compatibility is possible but is the most work, and it raises a licensing question.

Estimates in this note are from published figures and our own code, not measured on our Pi
unless it says so.

## 1. Getting the picture

The kernel builds the HVS display list itself (`hvs.c`): the game's plane plus overlays (the
mini-dash, toasts, the debug log). So "the final image" exists only inside the HVS, on its way to
HDMI. There are two ways to get a copy of it:

- **Recompose in software** from the same plane buffers the display list points at. We know every
  plane's buffer, format, position and scale. This costs one read of each plane per streamed
  frame plus a scale: at 720p and 30 fps that is roughly 0.1–0.3 GB/s of memory traffic. Cost:
  nothing for the HVS, some CPU on the streaming core. It also lets us leave private overlays
  (PIN entry, toasts) out of the stream.
- **HVS writeback (TXP, "transposer")** on the BCM2711: the HVS composes a second time into
  memory instead of a display. Linux drives it (`vc4_txp.c`, GPL-2.0) as a writeback connector on
  its own HVS channel. We would duplicate the display list to that channel each streamed frame.
  - Gains: an exact copy, with no CPU spent composing.
  - Costs: extra HVS and memory bandwidth (a 1080p RGBA write is 8 MB per frame, about
    0.25 GB/s at 30 fps), plus one more register block to bring up.
  - Feasible: register-level documentation exists in the Linux driver.

Recommendation: recompose in software first (no new hardware), and keep TXP for later if the
copy must be exact.

## 2. Encoding options

| Option | 720p | 1080p | Bitrate | Notes |
|---|---|---|---|---|
| VideoCore H.264 encoder (firmware, via VCHIQ/MMAL) | 60 fps | 30 fps (official Pi 4 rating) | 5–20 Mbit/s | Almost no CPU. No HEVC encode. No open register docs. |
| Software H.264 (x264 `ultrafast`, NEON), one A72 core at 1.8 GHz | ~15–25 fps | ~5–10 fps | 5–15 Mbit/s | Too slow for remote play on one core. |
| MJPEG (libjpeg-turbo-class NEON), one core | ~60 fps | ~25–40 fps | 30–80 Mbit/s | Simple and robust. Browsers show it natively. Heavy on Wi-Fi. |
| Tile diff + LZ4/zstd (VNC/RFB style), one core | static UI: hundreds of fps; full-motion game: poor | same | ~0 when idle, huge for games | Ideal for the dashboard and debugging, bad for games. |

- **VideoCore encoder.** The encoder is driven by the firmware, through the VCHIQ message
  interface with MMAL (or OpenMAX) on top. There are no register docs, but the Linux VCHIQ driver
  and the MMAL client library are open (GPL-2.0/BSD and BSD-3 respectively). So a bare-metal port
  is possible: a VCHIQ transport over the mailbox and shared memory, then the
  `vc.ril.video_encode` component. This is a sizable spike (comparable to the rpivid one), and it
  depends on firmware behaviour we can't see. It is the only way to get 1080p at Moonlight-like
  bitrates without burning a core.
- **MJPEG on Wi-Fi.** At 1080p30 MJPEG needs 40–80 Mbit/s. The Pi is on Wi-Fi only now. So for
  MJPEG plan on 720p, adaptive quality, or Ethernet.

## 3. Protocols

- **Custom low-latency protocol, for our own viewer:**
  - transport: UDP, with frames as packets (H.264 NAL units or JPEG/tile slices) and a little FEC
    or NACK;
  - input back over the same session, into the virtual input path (`docs/virtual-input.md`,
    f2f706b) so games see a normal pad or keyboard;
  - audio as Opus (libopus, BSD), or PCM on a LAN.
  - The cheapest viewer is a **browser page**:
    - MJPEG or WebCodecs H.264 for video, a WebSocket for input;
    - nothing to install on a PC or phone, which also suits agents.
- **VNC/RFB.** Standard clients exist everywhere (tile diff, zlib/ZRLE/Tight encodings). It is
  good for the dashboard, settings and remote help, and poor for games. RFB itself is a public
  spec (RFC 6143), so there is no licence issue.
- **GameStream (the Moonlight clients).** This needs:
  - HTTPS pairing with a PIN (client certificates, AES);
  - RTSP setup, an ENet control channel and RTP video with Reed-Solomon FEC;
  - H.264 or HEVC video, and Opus audio.

  Moonlight's polish (phone, TV and PC clients, controllers, adaptive bitrate) is the attraction.
  Without the VideoCore encoder (H.264 only, 1080p30) it isn't worth doing.

  **Licensing:**
  - Sunshine (the open server) and `moonlight-common-c` are GPL-3.0. Our kernel is GPL-2.0, so
    their code can't go into the kernel.
  - The options are a clean-room server from the protocol (no Sunshine code), or a server that is
    a separate GPL-3.0 program (like MoonStream) talking to the kernel through an ABI for capture
    and encode.
  - The user needs to choose (see Questions).

## 4. Cost to games

- **Today (one core): no real stream.** Everything the encoder does comes out of the game's frame
  time. We just measured the audio pump being starved for about 50 ms by the single-core frame
  loop. A stream server would make that worse. Only a low-rate debug view (stage 0) is acceptable
  on one core.
- **After SMP (`docs/smp-design.md`): core 0 is the OS, and cores 1–3 run the game.** A stream
  server needs about one core for MJPEG or tile diffs, or almost none with the VideoCore encoder
  (core 0 only feeds it).
  - For most of our games (single-threaded emulators and ports), taking core 3 for streaming
    costs nothing.
  - For a game that uses three cores it costs a core, so the server should run only on request.
- **Memory bandwidth:** capture plus encode at 720p30 uses about 0.3–0.5 GB/s of the Pi 4's few
  GB/s. That is noticeable for GPU-heavy games, and is a reason to prefer 720p and the hardware
  encoder.
- **Heat:** one more busy core. The Pi 400's heatsink copes with sustained load, but watch for
  `throttled`.

## 5. Security

- **Off by default.** Turned on in Settings, with a visible "streaming" indicator on screen
  whenever anyone is watching.
- **Pairing like pinctl:** a PIN shown on the TV, then a per-device token, which can be revoked
  from Settings.
- **Encryption:** the stream carries the user's screen and input injection, so encrypt the
  session (ChaCha20-Poly1305 or AES-GCM; both are cheap with NEON or the A72 crypto extensions).
- **Scope:** LAN only at first. Reaching it over the internet (NAT traversal or a relay) is a
  separate decision.
- **Two permission levels:** view-only (screen sharing, agents watching) and control (input
  injection). Input is the dangerous one.
- **Privacy:** PIN and password screens and toasts are left out of the stream (one reason to
  recompose in software).

## 6. Use cases

- **Remote play:** a game on the TV, played from a phone or PC in another room. Needs stage 2
  or 3.
- **Screen sharing:** show the dashboard or a game to someone else, or help a family member.
  Stage 1.
- **Agents' remote debugging:** a live view at a few fps, plus input, instead of polling
  `pinctl shot`. Agents could watch a test run as it happens and see transient glitches. Stage 0
  already gives most of this.

## 7. Recommended staged plan

| Stage | What | Needs | Rough size |
|---|---|---|---|
| **0** (now, single core) | `pinctl watch`: an authenticated MJPEG endpoint (`/v1/screen.mjpeg`) at 1–5 fps and 640x360–720p, recomposed in software. Rate-limited, and only while asked for. | pinctl auth (exists) and a JPEG encoder | ~1–2 days |
| **1** (after SMP stage 2) | A custom stream on a spare core: MJPEG and tile diffs at 720p30, with input through virtual input and a browser viewer. Paired like pinctl, encrypted. | SMP, virtual input (landed) | ~1–2 weeks |
| **2** | A VideoCore H.264 encoder spike (VCHIQ + MMAL bare-metal port). If it works: H.264 720p60/1080p30 in the custom stream. | A firmware-interface spike | ~2–3 weeks, uncertain |
| **3** (optional) | GameStream-compatible server, so stock Moonlight clients work. | Stage 2, plus a licence decision | ~3–4 weeks |

Each stage is useful on its own, and stage 0 directly helps the agents working on the console
today.

## Questions for the user

1. Which clients matter most for remote play: stock **Moonlight** apps (stage 3), a **browser**
   page (no install), or our own viewer?
2. If GameStream compatibility is wanted, should the server be a separate **GPL-3.0 program**
   (like MoonStream), or a **clean-room** implementation inside the GPL-2.0 kernel?
3. Remote play on the LAN only, or over the internet too? Internet access needs a relay or NAT
   traversal, and a stricter security review.
4. Is it acceptable for streaming to take one of the game's cores after SMP, with the server off
   unless a stream is running?
5. Should stage 0 (a live debug view for agents through pinctl) go ahead now?

## Stage 0/1 as built: the browser viewer (⬜H, 2026-12-06)

The user chose the **browser** client. v1 is in the kernel's remote service:

- **URL:** `http://<console-ip>:7800/view`, LAN only, like the rest of the remote service.
- **Auth:** the page is static, with no secrets. It opens a WebSocket at `/v1/view`, and its first
  message is `auth <token>`, checked like pinctl's `Authorization` header (a browser cannot set
  headers on a WebSocket).
  - Use the token pinctl keeps in `pinctl.json`, or pair the browser with the code on the TV (the
    page calls `/v1/pair/start` and `/v1/pair`).
  - The token stays in the browser's localStorage. It never goes into a URL and is never logged.
- **Picture (`src/net/view.c`):**
  - every HVS plane is blended bottom to top straight into the stream size (640/960/1280 wide,
    16:9), nearest-neighbour;
  - only the source rows that are used are read, a span at a time with 16-byte loads;
  - then JPEG (`src/net/jpegenc.c`, baseline 4:2:0, quality 20–90).
- **Flow control:** one viewer at a time. Frames are made only while it is connected and has acked
  (at most 3 in flight), up to its frame-rate cap. A slow link or browser just lowers the rate.
- **Cost:**
  - the work runs in the front program's **spare time**: at each present, before the flip
    (`bgsched_present`), `view_present()` gets the time left to the next vblank and works until
    2 ms before it. The program only waits for the latch then, so its flip is never late;
  - the encoder is vectorised (NEON on the Pi: AAN DCT on whole rows, 4-lane colour conversion);
    and the capture does no cache maintenance;
  - when nobody flips steadily (an idle dashboard), or no frame got out for a second (a game with
    no spare time), the remote service's slice does it instead, inside a token bucket: a CPU share
    (10/25/40 %, chosen on the page) of wall time, at most 2 ms at once;
  - with `USE_SMP` and core 3 up, the whole frame is made on core 3 instead;
  - `view:` log lines every 10 s give frames, kB per frame and compose/encode times.
- **Input:** keyboard (HID usages from `KeyboardEvent.code`), mouse (absolute on the picture, or
  relative with pointer lock; buttons and wheel), and pad (the browser Gamepad API's standard
  mapping, or the on-screen pad). All go through the same remote virtual devices as `/v1/input`.
  Leaving the page or the tab releases everything.
- **Not in v1:**
  - audio (v2: Opus or PCM over the same WebSocket from the kernel mixer's output);
  - the vdec video plane (YUV), so MoonStream's picture is not shown;
  - encryption beyond the LAN;
  - a "being watched" indicator on the TV.
- **v1.1, viewer codes (no TV needed):**
  - `POST /v1/view/code` (needs a paired token; `pinctl view` will call it) returns a one-time
    8-digit code, valid 2 minutes: `{"ok":true,"code":"12345678","expires_s":120,"path":"/view"}`;
  - the page's "Pair with a code" takes it and calls `POST /v1/view/pair` `{"code":...}` (open, 5
    tries per code, then the code is cancelled), which returns a **viewer token**
    (`"scope":"view"`);
  - viewer tokens open `/v1/view` only, and live in RAM (4 slots, the oldest replaced): a reboot
    signs the browser out, and a new `pinctl view` signs it back in. They never touch the paired-PC
    token list;
  - an empty code falls back to the TV pairing (`/v1/pair/start`);
  - tokens are never put in URLs, which end up in browser history.
- **Host tests:** `test/view/build.sh` (encoder decoded by PIL, compositing, budget slices, credits,
  input messages).
