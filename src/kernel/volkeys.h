// volkeys.h - the keyboard's volume keys (Volume Up / Down / Mute: consumer
// page 0xE9 / 0xEA / 0xE2 from any USB or Bluetooth keyboard or remote via
// hidkeys.c, and keyboard page 0x80 / 0x81 / 0x7F from boot keyboards).
//
// They set the master volume (os_settings "audio.volume", applied with
// audio_set_master) unless a program that is not a game is playing
// something that lasts (a stream or a looping sound, or its media session
// says PLAYING): then they set that program's volume. Several playing: the
// one that started last. All media sessions share the OS Media gain,
// including mute. A non-media program has its own mixer gain.
// Programs never see these keys.
// GPL-2.0-or-later.
#ifndef VOLKEYS_H
#define VOLKEYS_H
#include <stddef.h>
#include <stdint.h>

enum { VK_UP, VK_DOWN, VK_MUTE, VK_N };
#define VK_STEP       5         // percent per press
#define VK_REPEAT_MS  400       // held: first repeat after
#define VK_RATE_MS    100       // ... then every
#define VK_STICKY_MS  3000      // presses this close together stay on one target

// ---- pure part (test/volkeys_host) ------------------------------------------
// Presses and levels -> actions (VK_*), with repeat for Up / Down held.
struct vk_keys { uint8_t held[VK_N]; uint32_t next[VK_N]; };
// presses: up->down edges since the last tick; down: held now. Writes at
// most max actions to acts, returns how many.
int  volkeys_keys_tick(struct vk_keys *k, uint32_t now_ms, const int presses[VK_N], const int down[VK_N],
                       uint8_t *acts, int max);
// One target's level. Up / Down unmute and step to the next multiple of
// VK_STEP (0..100); Mute toggles.
struct vk_level { int pct, muted; };
void volkeys_apply(struct vk_level *l, int act);
// Percent -> gain 0..65536: a square law, so the steps sound even
// (50 % = -12 dB, 5 % = -52 dB), 0 = silence.
uint32_t volkeys_gain(int pct);
// The target among n candidates: eligible (not a game, not the shell) and
// playing, with the largest `since` (when it started playing). -1 = none.
struct vk_cand { int eligible, playing; uint64_t since; };
int  volkeys_pick(const struct vk_cand *c, int n);
// The card's title: "Volume 60%", "Volume muted", "<name> \xC2\xB7 40%", "<name> \xC2\xB7 muted".
void volkeys_title(char *out, size_t n, const char *name, const struct vk_level *l);
// Keyboard page usages the OS takes (0x7F Mute, 0x80 Volume Up, 0x81 Volume Down): VK_* or -1.
int  volkeys_kbd_key(unsigned usage);
// The card's second line while something plays: "Artist - Title" (either
// alone if the other is empty, "" if both are), folded to what the panel
// fonts draw (volkeys_fold); an artist over VK_NP_ARTIST characters is cut
// with "..." so the title still shows. The card cuts the rest to its width.
#define VK_NP_ARTIST 28
void volkeys_np_line(char *out, size_t n, const char *artist, const char *title);
// UTF-8 -> the panel fonts' ASCII and middle dot (as sysui_media.c's card):
// accented Latin letters lose their accents, curly quotes and dashes go
// straight, anything else becomes '?'.
void volkeys_fold(char *out, size_t n, const char *in);

// The transport keys, also taken by the OS (never delivered): consumer page
// 0xCD play / pause, 0xB7 stop, 0xB6 previous, 0xB5 next (hidkeys.c, any
// USB or Bluetooth keyboard or remote), and boot keyboards' keyboard page
// 0xE8..0xEB in the same order (Linux's hid-input map). They go to the
// active media session (media.c) as the mini-dash's buttons do.
enum { MK_PLAY_PAUSE, MK_STOP, MK_PREV, MK_NEXT, MK_N };
int      volkeys_kbd_media(unsigned usage);     // keyboard page usage -> MK_* or -1
uint32_t volkeys_media_cmd(int mk);             // MK_* -> PIN_MEDIA_CMD_* (0 = none)

// ---- kernel part --------------------------------------------------------------
#ifndef VOLKEYS_HOST
void volkeys_usage(int hk, int down);              // hidkeys.c, any core: HK_VOL_UP / HK_VOL_DOWN / HK_MUTE
void volkeys_kbd_report(const unsigned char r[8]); // foreground: a boot keyboard report (levels of 0x7F..0x81, 0xE8..0xEB)
void volkeys_frame(void);                          // foreground, every frame: act, apply the master volume, transport keys
// The pad shortcut's volume (Start + Select + LT / RT, padmedia.c): step the
// active media session's volume (media_step_volume) and show the same card.
void volkeys_media_step(int32_t delta);
#endif

#endif
