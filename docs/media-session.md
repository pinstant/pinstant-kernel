# The OS media session ("Now Playing")

Status: ABI rc12 (SDK 5105abc, `pin_media.h`), kernel side in `src/kernel/media.c`
(host test `test/media/run.sh`). Agent H. The mini-dash card is 🟪D's (sysui.c).

## Why

The user: "the background player feels like its a general OS level system, and next/pause etc
feel like controls that should just be in the minidash when its running, no matter what app is
driving it."

So music is not a private feature of one app. Any app that plays something (normally the
**background instance** of a microapp, docs/modal-apps.md "Background ticks") registers a
**media session**. The OS shows the active session as a **Now Playing card in the mini-dash**
and sends the app **commands** (play, pause, next, previous, seek, stop) from the card,
from media keys, and from the app's own UI instance. This is the same idea as the system media
controls on phones and PCs.

## The model

- **A session belongs to a program.** It holds the title, artist and album, ARGB art (up to
  128 x 128), duration, position, state (playing, paused, buffering), queue position
  and length, and capabilities (`CAN_PAUSE`, `CAN_NEXT`, `CAN_PREV`, `CAN_SEEK`).
  The kernel copies all of it. The position is stored with the time of the update, and readers
  get it **extrapolated to now** while the state is PLAYING, so nobody needs to update it every
  frame. Once a second, or on any change, is plenty.
- **One active session.** The active session is the one that most recently started playing.
  If none is playing, it is the most recently updated one. When a session starts playing while
  another app's session is playing, the OS sends the other one PAUSE (source OS), the way one
  phone app pausing another works. Up to 4 sessions exist at once.
- **It ends** when its app sets state STOPPED or calls `media_session_end`, or when the program
  exits (`abi_teardown` → `media_owner_gone`).
- **Commands go to an app, not to a program.** Each app id has an **inbox** of up to 16
  commands. An app's background instance has no event loop (`event_poll` returns 0 in ticks),
  so it **polls** `media_command_take` in its tick. A program with an event loop also gets
  `PIN_EV_MEDIA_COMMAND` (value = commands waiting) at its pause points.
  - A newer SEEK replaces one that is still queued.
  - A full inbox returns `PIN_E_AGAIN` to the sender, so nothing is lost silently.
- **CUSTOM commands** are the only app-defined part. A program may send one only to its
  **own app**, with up to 1024 bytes of data. This is how a microapp's UI instance hands its
  background instance something bigger than a button press ("play this queue": server, container
  id, start index). The inbox exists from the first `media_command_take`, so the UI can reach the
  background instance before anything plays. There are 4 inboxes; an app without a session can
  lose its inbox to a newer app (the least recently used goes), and gets it back on its next
  take.

## ABI (rc12, entries 141..145)

```c
int media_session_update(const struct pin_media_info *info);   /* create / update yours; STOPPED ends it */
int media_session_end(void);
int media_session_get(uint32_t which, struct pin_media_status *out);   /* PIN_MEDIA_ACTIVE / PIN_MEDIA_OWN_APP */
int media_command(uint32_t cmd, int64_t arg, const void *data, uint32_t len);
int media_command_take(struct pin_media_cmd *out, void *data, uint32_t cap);   /* 1 = one, 0 = none */
```

| Call | Who | Notes |
|---|---|---|
| `media_session_update` | any program | `info->size` must be `sizeof`. Art pointer NULL keeps the last art; `PIN_MEDIA_F_ART_CLEAR` drops it. `PIN_E_INVAL` for art over 128 x 128 or outside the program. `PIN_E_NOMEM`: 4 sessions exist already. |
| `media_session_get` | any program | `out->size`, `art_out` and `art_cap` (pixels) are inputs. `art_w`/`art_h` are always filled; the art is copied only if it fits. `art_serial` changes when the art does, so a UI copies it only then. `PIN_E_NOENT`: no session. |
| `media_command` | shells; the session's own app | Standard commands go to the active session. A shell's commands have source `OS`, the app's own have `APP`. Anyone else gets `PIN_E_ACCES` (a game can't pause your music). |
| `media_command_take` | the app (any instance) | `out->len` is the **whole** CUSTOM size even when it is more than `cap`: `len > cap` means it was cut. |

Commands (`PIN_MEDIA_CMD_*`): PLAY 1, PAUSE 2, TOGGLE 3, NEXT 4, PREV 5, SEEK 6 (arg = ms), STOP 7,
VOLUME 8 (arg 0..65536), CUSTOM 16.

Sources (`pin_media_cmd.source`):

| Source | Value | Meaning |
|---|---|---|
| `PIN_MEDIA_SRC_OS` | 0 | the mini-dash card, a shell, or the OS pausing you because another app started playing |
| `PIN_MEDIA_SRC_APP` | 1 | the app's own other instance (its UI) |
| `PIN_MEDIA_SRC_KEY` | 2 | a media key or the pad shortcut. Apps may show a small "from the keyboard" hint, or ignore it. |

Events:
- `PIN_EV_MEDIA_COMMAND` 54: value = commands waiting. Sent to the program at its pause point when
  its app's inbox grows.
- `PIN_EV_MEDIA_CHANGED` 55: value = the new serial. Sent to shells and to the player's own app's
  front program when the active session changes, and once more when the last session ends.

## The background-instance rules that make this work

These are kernel changes made with this design (bgsched.c, guest.c, audio.c, abi.c).

1. **Background instances get audio.** Their ABI table (`bgsched.c table_build`) now has
   146 entries and passes through:
   - the rc11 mixer (127..140);
   - the UDP deep queues (120..122);
   - the media session (141..145).
   With no events in a tick, a background player polls `audio_voice_state`; its new fields
   `marks_played` and `last_mark` (rc12, formerly padding) tell it when a `PIN_MARK_TRACK`
   boundary has played. Microapp UI instances (guest.c) get the media session entries too,
   but no audio.
2. **Music keeps its ticks under any overlay** (the user's answer). While a background instance
   has a voice playing or starting (`ax_owner_playing`), it keeps its 2 ms tick every 10 frames
   when the mini-dash, a microapp's UI, a modal app or a screensaver is up:
   - presents by guests and screensavers run a music-only round (`bg_round(1, ...)`);
   - the mini-dash's paused loop (abi.c) calls `bgsched_overlay_frame()` at most once per
     refresh period. The program underneath is paused there, so the whole frame counts as
     headroom.
   Without music the old rule stands: no background ticks under overlays.
3. **The overlay mute leaves background music alone.** The mini-dash, guests, screensavers and
   the app watcher call `audio_mute(1)` to silence the paused program. Voices of background
   instances (`audio_owner_unmuted`, which is `bgsched_is_bg`) are now mixed at the master
   volume instead, in both the ring mix and `late_mix`. Host test: `streams_test`'s
   `test_overlay_mute`.

## Keys

- **Keyboard media keys:**
  - The kernel maps the usages that boot-protocol keyboards send in the keyboard page:
    0xE8 → TOGGLE, 0xE9 → STOP, 0xEA → PREV, 0xEB → NEXT. These are Linux's `hid-input`
    meanings.
  - Consumer-page keys from any USB or Bluetooth keyboard or remote (a separate interface, or
    another report ID; `hidkeys.c`): 0xCD → TOGGLE, 0xB7 → STOP, 0xB6 → PREV, 0xB5 → NEXT.
  - Both go through `volkeys.c` (`media_keys`, every foreground frame, also with the mini-dash
    open) to the active session, as the mini-dash's buttons do. Source `KEY`; never delivered
    to programs as key events. No session: nothing happens.
  - The Pi 400's own keyboard has no media keys.
  - Remote testing: `pinctl key playpause|nexttrack|prevtrack|stop|mute|volumeup|volumedown`
    presses the consumer-page key on a remote-owned device (`pinctl key 0xe8` the keyboard
    page's).
- **The volume card** (`toast_volume`): Volume keys and the pad shortcut's LT / RT show it.
  While something plays, its second line says what: "Artist - Title", folded to the panel
  fonts, a long artist cut so the title shows (`volkeys_np_line`).
- **Pad shortcut** (the user's choice; `src/kernel/padmedia.c`, host test `test/padmedia/run.sh`).
  With **Start + Select held**: RB → NEXT, LB → PREV, A → TOGGLE, LT / RT → VOLUME down / up by
  1/16. The volume repeats while the trigger is held: after 400 ms, then every 150 ms. Source
  `KEY`.
  - **Only while a media session exists.** Otherwise pad events pass untouched.
  - **The game sees none of the combo.**
    - A Start or Select press is held back for 120 ms in case its partner follows.
    - Alone, it reaches the game after the window. A tap is delivered as down + up at the
      release, and another button pressed meanwhile flushes it first, so the order is kept.
    - Once both are down, their releases and the combo buttons are swallowed, and the trigger
      axes are hidden until the combo ends (then they catch up).
    - If Start was held longer than the window, the game has seen it; the combo still works.
  - It's a filter between gamepad.c and the program's queue (abi.c `poll_input`). homekey.c
    (Guide) is unchanged.

## The mini-dash card (🟪D)

Kernel API, no ABI needed: `media_get(0, &st, now_us)` with `st.size`, `st.art_out` and
`st.art_cap` set, and `media_send(0, 1, PIN_MEDIA_SRC_OS, cmd, arg, 0, 0)`. `media_serial()`
changes on any change; 0 means no session, so no card.
- Show the card on the home page whenever `media_serial() != 0`.
- Cover art, title, artist and album sit above the elapsed time, seek bar and duration. The bottom strip holds Previous, Media volume, Play/Pause, Visualiser and Next. The centre icon indicates playback state. On the seek bar, Left and Right seek by ten seconds if supported.
- The speaker fills from the bottom with the Media level. Select it to show the white level line, then use Up and Down. Confirm or Back restores the speaker. The seek bar stays visible. Play/Pause uses the accent during playback. Next is disabled at the last position of a known queue. Streams without a known queue use the player’s Next capability. All media sessions share one mixer gain, stored in `audio.media_volume` from 0 to 65536 independently of the master volume. Mute is temporary. The OS handles `PIN_MEDIA_CMD_VOLUME` directly and returns the gain in status. A player publishes its session and plays at unity. No volume capability or handler is required.
- The visualiser opens the preferred installed music visualiser or another installed visualiser if the preference is off or missing. Input restores the foreground program. The button sends no playback command. Control hints stay in the footer.
- Redraw when the serial changes, and once a second for the position while PLAYING.

## The first user

PinstantDLNA (repo `pinstant-dlna`), the DLNA/UPnP music player:
- its background instance owns discovery, the queue, fetching and the encoded stream, and is
  the session;
- its UI instance browses servers and sends "play this queue" as a CUSTOM command, then reads
  the session for its now-playing view.
