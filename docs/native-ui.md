# Native UI (PUI1)

`<pinstant/pin_native_ui.h>` exposes optional kernel-owned visual controls and
text entry. This is an extension to the stable application ABI, not a new
required ABI1 table size. An older kernel returns NULL from `pin_native_ui_get()`;
apps should keep a fallback or explain that native UI needs a newer OS.

## Rendering

The app supplies its own layout and input/focus handling, and submits a bounded
list of semantic items. **The OS draws the widget shapes, typefaces, focus
rings, colours and theme.** A future OS renderer redesign updates already
compiled apps on their next render, without relinking. Apps can combine native
controls with their own graphics and present through their existing display API.

```c
#include <pinstant/pin_gfx.h>
#include <pinstant/pin_native_ui.h>

const struct pin_native_ui_api *ui = pin_native_ui_get();
struct pin_fb fb;
if (ui && pin_fb_init(&fb, 1280, 720) == 0) {
    struct pin_ui_item items[] = {
        { .type=PIN_UI_TITLE, .x=64, .y=40, .w=1152, .h=90,
          .label="Example", .value="Native Pinstant menu" },
        { .type=PIN_UI_BUTTON, .flags=PIN_UI_F_FOCUSED|PIN_UI_F_PRIMARY,
          .x=64, .y=160, .w=360, .h=72, .label="Play" },
    };
    struct pin_ui_frame frame = {
        .size=sizeof frame, .width=fb.width, .height=fb.height,
        .stride=fb.pitch, .pixels=fb.pixels, .flags=PIN_UI_FRAME_CLEAR,
        .items=items, .count=sizeof items/sizeof items[0],
    };
    if (ui->render(&frame)==0) pin_fb_present(&fb);
}
```

Types: title, panel, button, row, field, toggle, label, status, progress,
separator. Focus, primary, disabled, on, danger, muted are semantic flags;
progress `amount` is 0–1000. The fixed-size UTF-8/ASCII label/value strings must
be NUL-terminated; the current OS typeface coverage determines available glyphs.
A frame supports up to 64 items, dimensions up to 1920×1080, stride in pixels.
Frame `CLEAR` fills with the current theme background, otherwise existing pixels
are preserved. Input structs and pixel memory must belong to the foreground
app; a scanout BO owned by that app is allowed. The kernel snapshots descriptors
for the duration of the call. The renderer does not present or take input and
must be called on the foreground app's main thread, not from a background tick.
Re-render when changing UI, and on resume/theme-sensitive redraws. During a system overlay or pending text session, retain the last completed native frame rather than switching to a legacy renderer. Continue normal frame heartbeat/presentation; a render refusal can be temporary. For frequent redraws, render into cached owned memory and copy finished rows into the scanout BO.

## Text fields and the system keyboard

When the user activates a semantic field, call `ui->text_open` with a bounded
initial string. The OS supplies the editable field, physical keyboard typing,
controller navigation, confirm/cancel and on-screen keyboard. A physical USB or
Bluetooth keyboard counts; virtual remote input does not. With no physical
keyboard the grid opens automatically. With a keyboard, the compact text entry
panel can reveal the grid using the controller shortcut shown in the hints;
`PIN_UI_TEXT_FORCE_KEYBOARD` opens it immediately, useful for a gamepad field
activation or explicit Keyboard action. `PIN_UI_TEXT_SECRET` masks the field.

```c
struct pin_ui_text_request q = {
    .size=sizeof q, .max_len=127,
    .title="Host address", .prompt="Enter a PC address or name", .initial=""
};
/* Optional: q.flags |= PIN_UI_TEXT_FORCE_KEYBOARD; */
if (ui->text_open(&q)==0) {
    /* On subsequent normal app frames, after the overlay is closed: */
    struct pin_ui_text_result result = { .size=sizeof result };
    int state = ui->text_take(&result);
    /* 0 = pending/no result; 1 = confirmed; 2 = cancelled; <0 = error. */
}
```

The text session pauses the foreground app using the normal system overlay.
There is one active session and no application callback into the kernel;
results belong to the opening app, and owner teardown/cancel wipes temporary
text. Native rendering works for foreground guests as well as games. A text
session cannot replace an already-active system overlay (including the
underlying mini-dash of a nested microapp) in PUI1: it returns busy rather
than corrupting the parent UI. Standalone games and apps support text entry.
MoonStream v5 is the first production adopter shipped with these native menus.
