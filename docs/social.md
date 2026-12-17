# SOC1: social side table

`get_abi(PIN_SOCIAL_ABI /* "SOC1" */, size)` -> `struct pin_social_api`
(`src/kernel/pin_social.h`, the same ABI part as the SDK's
`include/pinstant/pin_social.h`; the SDK's docs/social.md is the guide).

- State: `src/kernel/social.c` (pure, host test `python test/social_host/run.py`):
  friends list (100), the game slot's "playing" line (63 bytes, cleared when a
  new program starts in the game slot), an outbox of 8 invites games queued,
  an inbox of 8 delivered invites (10 minutes, newest kept, an id is delivered
  once), and the ids games took.
- Callers (`abi.c`, `a_social_*`): `status` / `friends` anyone;
  `set_detail` / `invite` / `invite_take` the game slot only (the id is the
  program's); `publish` / `outgoing_take` / `deliver` / `taken_take` / `playing`
  only `org.pinstant.micro.social` in the micro or background slots.
- Served by `abi_get_abi`, `guest_get_abi` (microapp UI) and `bgsched_get_abi`
  (its background tick). Arguments are range-checked like the media calls
  (program memory or the tick's own stack).
- Nothing here touches the network or the account: the Social microapp does.

Open points: app ids are not reserved, so a sideloaded program with the
Social app's id could fill the table (it could equally read the account from
stores.json with "net", see syspolicy.h). Signing first-party ids is the fix
for both.

## Accepting an invite (launch from an invite)

SOC1 entry 11, `launch(invite_id)` (table size `16 + 8*11`; the SDK's
`pin_social_has(a, launch)` checks it). Only the Social app's window (a
first-party `org.pinstant.micro.social` in the microapp slot, not its
background tick) may call it.

1. The app delivers the invite (in case its tick hasn't yet) and calls
   `launch(id)`. The kernel flags the invite `PIN_SOCIAL_INV_ACCEPTED`,
   restarts its 10-minute life and checks the game (`games_launch_check`).
2. That game is in front (paused under the mini-dash): returns 1; the app
   closes, the panel closes, the game resumes and takes the invite.
3. Otherwise returns 0 and the app closes. `abi_social_after_micro` closes
   the panel; a game in front goes to the dashboard as on holding Home
   (frozen in RAM). Refused up front (`PIN_E_NOSUSPEND`) if that game can't
   be suspended (opted out, worker threads).
4. At the dashboard's next pause point (`abi_social_shell_frame`, not under
   the mini-dash, a screensaver or an install) `loader_make_room` moves the
   frozen game to the card, then the invited game starts with
   `--social-join` (or resumes from its snapshot). If the frozen game can't
   go to the card nothing is quit: a toast says "Couldn't join". A launch
   the dashboard doesn't reach within 60 s is dropped.

Games: on `--social-join`, at start-up and whenever the generation changes,
`pin_social_invite_take()`; an invite with `PIN_SOCIAL_INV_ACCEPTED` joins
without asking.

## Matchmaking: the "multiplayer" permission and MM tokens

Games get no permissions, except **`"multiplayer"`** (`PIN_PERM_MULTIPLAYER`,
store-reviewed). With it, and without `"net"`, a game may:

- use UDP (`net_udp_*`) to any address (peer-to-peer play);
- resolve exactly one name, the host of the store its matchmaking token is
  for, and open TCP only to the addresses that name resolved to, port 443
  (HTTPS to the store's `/api/v1/mm`);
- read `certs/cacert.pem` (to verify that HTTPS).

The per-program state (allowed addresses) lives in `abi.c` per slot, not in
`struct prog`. Apps get `"multiplayer"` too if they ask (they have `"net"`
anyway).

SOC1 entries 12-14 (table size `16 + 8*14`): the game calls
`mm_token(struct pin_social_mm *)`; the first call asks and returns 0. The
Social app's tick sees `mm_wanted(game)` (only for the multiplayer game in
front), fetches `POST /api/v1/mm/token` with the console's device token,
resolves the store's STUN servers (the game can't), and calls
`mm_put(game, &mm, ttl)`. The game's next `mm_token` returns 1 with the
token, the store URL and up to 4 STUN addresses. The token stays while that
game runs or is suspended; another game starting drops it. It is never
handed out with less than a minute left.
