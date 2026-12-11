# Contextual mini-dash tabs (PCT1)

`<pinstant/pin_context_tab.h>` adds an optional owner-scoped panel to the system
mini-dash. It is not a separate installed microapp: the parent supplies semantic
rows, the OS supplies the tab, scrolling, focus, input and visual style. Games and
fullscreen apps can use it. No package manifest change or secondary executable
is required; the tab only appears for the currently running parent. A parent
without PCT1 or without a publication shows the ordinary Game / Apps / Status /
Devices strip. Menus are not shown for parked, suspended or exited parents.

```c
#include <pinstant/pin_context_tab.h>
const struct pin_context_tab_api *tabs = pin_context_tab_get();
if (tabs) {
    struct pin_context_tab t = { .size=sizeof t, .title="My game", .count=2,
        .rows={{.type=PIN_CONTEXT_INFO,.label="Session",.value="Running"},
               {.id=1,.type=PIN_CONTEXT_ACTION,.label="Return to title"}} };
    tabs->publish(&t);
}
// In the app's regular frame loop after input update:
if (tabs) {
    struct pin_context_event e={.size=sizeof e};
    if (tabs->take(&e)==1 && e.id==1) { /* return to title safely */ }
}
```

One tab, maximum 16 rows, 23-byte caption, 63-byte labels and values (NUL
terminated). INFO rows are read-only (ID zero); ACTION and TOGGLE rows need
unique nonzero IDs. DISABLED rows are not actionable; ON describes a toggle's
current state; DANGER marks destructive actions. The OS copies and validates the
snapshot and owns the display/input; no code pointers, storage aliases or callback
entry into the app. Publish updated snapshots on state changes and at a modest
cadence for telemetry. The pending action is a single-use event (id, desired
value), retained across snapshot updates. Selecting an action closes the panel
so the parent can handle it at its next safe frame. Revalidate current state
before carrying out actions. `clear()` removes the tab; owner teardown does too.

## Session keepalive (opt-in)

By default the parent still pauses cooperatively while any mini-dash page is open.
Only applications that need ongoing work, such as a streaming client, should set
`PIN_CONTEXT_TAB_F_LIVE`. While this flag is registered the kernel performs one
system-overlay iteration per ordinary yield/present call and returns, retaining
OS input ownership, audio mute and native worker pause. Other apps retain old
blocking behavior. The parent must continue yielding/presenting, and must
suppress its own input/actions whenever `is_open()` is true; handle PAUSED /
RESUMED as well to clear held or queued input safely. The parent may continue
processing its session and drawing video below the OS panel. No background
callbacks or app code executed by the kernel. Clear the live flag when the
session ends; while the overlay is open publication may retain LIVE but cannot
switch to blocking mid-iteration. Take queued actions only once the overlay
closes. The separate ordinary nested microapp model is unchanged.

MoonStream v6 is the first adopter: its tab displays stream stats while streaming
and a Disconnect action, and menu-context settings when outside a stream. Pad
forwarding cannot be enabled mid-stream and remains Off by default. Older kernels
return NULL from `pin_context_tab_get()`; the ordinary native/fullscreen menus
remain available.
