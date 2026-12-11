# Direct debug navigation

The existing developer-mode remote service (paired PC tokens, TCP 7800) accepts
`POST /v1/debug/navigate`. It uses the same authentication and developer-mode
gate as the other remote controls. No unauthenticated launch route is added.

```json
{"target":"app","id":"org.pinstant.fixel-plow"}
```

Dashboard targets: `dashboard.home`, `dashboard.games`, `dashboard.emulated`,
`dashboard.apps`, `dashboard.store`, `dashboard.settings`, and
`dashboard.settings.{storage,account,stores,network,engines,system,theme,screensaver}`.
`dashboard.details` requires an installed app ID. `app` requires an installed
playable ID. Other targets accept no ID. IDs are 1–64 ASCII letters, digits,
dots, underscores or hyphens (not `.` or `..`).

Overlay targets: `overlay.home` / `overlay.game`, `overlay.apps`,
`overlay.status`, `overlay.devices`, `overlay.settings`, `overlay.wifi`,
`overlay.close`. These
operate on the current kernel-owned overlay, including while a game runs.
They never select an action inside a page or enter text. Dashboard targets
require the dashboard foreground (an idle screensaver is woken). A running
game, modal app, system overlay, pending launch, storage migration or old shell
can reject the request instead of terminating an app. This avoids data loss.

A successful response is `{"ok":true,"accepted":true,"serial":N}`; N=0 for
an immediate system-overlay operation. For dashboard operations a bounded
one-shot mailbox delivers the command to the trusted shell at the next normal
frame boundary, using optional private `PDN1` ABI (no public ABI1 table
change). It expires after 5 seconds and is cleared whenever a shell is newly
loaded. The shell performs normal UI navigation or its normal launch/resume
path, including suspend prompts and auto-update cancellation. Acceptance is
not a guarantee an app completed loading; check `pinctl status --brief` and
logs. No key/pad/mouse events are synthesized.

Tools: `pinctl launch ID` requests direct launch; `pinctl launch ID --defer`
retains the older deferred idle-loop behavior. `pinctl ui --list` lists valid
screens, and `pinctl ui dashboard.details ID` opens installed details.
