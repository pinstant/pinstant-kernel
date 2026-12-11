// Deferred foreground settings I/O; no filesystem work under NET/USB.
// GPL-2.0-or-later.
#include "../lib/json.h"
#include "inputdev.h"
#include "storage_int.h"
#include "subsystem_guard.h"
#include "sysdrive.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SETTINGS SYS_DRV "/system/config/input-devices.json"
#define SETTINGS_MAX 24576
#define SETTINGS_TOKENS 1280
void inputdev_settings_poll(void) {
#ifndef HOST
  if (spin_live && (smp_core_id() != 1 || spin_held_by_me(L_NET) ||
                    spin_held_by_me(L_FS) || spin_held_by_me(L_USB)))
    return;
#endif
  static uint32_t loaded_drive, written;
  static int loaded, busy;
  static uint64_t checked;
  if (busy)
    return;
  uint64_t now = st_ms();
  if (checked && now - checked < 1000)
    return;
  checked = now; // Even an unchanged setting only inspects the drive once/s.
  if (!sysdrive_mounted())
    return;
  uint32_t drive = sysdrive_generation();
  if (loaded && drive != loaded_drive) {
    loaded = 0;
    written = 0;
  }
  if (loaded && inputdev_settings_generation() == written)
    return;
  busy = 1;
  checked = now;
  if (!loaded) {
    size_t len = 0;
    char *js = st_read_file(SETTINGS, SETTINGS_MAX, &len);
    if (js) {
      json_tok_t *tok = malloc(sizeof *tok * SETTINGS_TOKENS);
      if (tok) {
        int n = json_parse(js, len, tok, SETTINGS_TOKENS);
        int arr = n > 0 ? json_obj_get(js, tok, n, 0, "devices") : -1;
        if (arr >= 0 && tok[arr].type == JSON_ARR)
          for (int i = 0; i < tok[arr].size && i < INPUTDEV_MAX; i++) {
            int obj = json_arr_get(tok, n, arr, i);
            struct input_device d = {0};
            int64_t id = 0, player = 0, kind = 0, source = -1;
            if (json_get_str(js, tok, n, obj, "key", d.key, sizeof d.key) < 0 ||
                json_get_int(js, tok, n, obj, "id", &id) ||
                json_get_int(js, tok, n, obj, "player", &player) ||
                json_get_int(js, tok, n, obj, "kind", &kind) ||
                json_get_int(js, tok, n, obj, "source", &source))
              continue;
            if (id < 1 || id > 65535 || player < 1 || player > 8 || kind < 1 ||
                kind > 3 || (source != IDEV_USB && source != IDEV_BT))
              continue;
            d.id = (uint32_t)id;
            d.player = (int)player;
            d.kind = (int)kind;
            d.source = (int)source;
            int64_t speed=0;
            if (kind == IDEV_PAD && !json_get_int(js,tok,n,obj,"touch_speed",&speed) && speed>=INPUT_TOUCH_MIN && speed<=INPUT_TOUCH_MAX)
              d.touch_speed=(int)speed;
            int64_t v = 0;
            if (!json_get_int(js, tok, n, obj, "auto", &v)) d.player_auto = v == 1;
            if (!json_get_int(js, tok, n, obj, "mouse_speed", &v) && v >= 0 && v <= 1000) d.mouse_speed = (int)v;
            if (!json_get_int(js, tok, n, obj, "button_layout", &v) && v >= 0 && v <= 2) d.pad_layout = (int)v;
            if (!json_get_int(js, tok, n, obj, "kbd_layout", &v) && v >= 0 && v < INPUT_KBD_N) d.kbd_layout = (int)v;
            inputdev_restore(&d);
          }
        free(tok);
      }
      free(js);
    }
    loaded = 1;
    loaded_drive = drive;
  }
  uint32_t gen = inputdev_settings_generation();
  struct input_device *dev = malloc(sizeof *dev * INPUTDEV_MAX);
  char *js = malloc(SETTINGS_MAX);
  if (dev && js) {
    int count = inputdev_list(dev, INPUTDEV_MAX, 1),
        n = snprintf(js, SETTINGS_MAX, "{\"version\":1,\"devices\":[");
    int first = 1;
    for (int i = 0; i < count; i++)
      if (dev[i].source != IDEV_VIRTUAL &&
          (!strncmp(dev[i].key, "usb:", 4) || !strncmp(dev[i].key, "bt:", 3))) {
        char key[160];
        json_escape(key, sizeof key, dev[i].key);
        n += snprintf(
            js + n, SETTINGS_MAX - (size_t)n,
            "%s{\"key\":%s,\"id\":%u,\"player\":%d,\"kind\":%d,\"source\":%d,\"touch_speed\":%d,"
            "\"auto\":%d,\"mouse_speed\":%d,\"button_layout\":%d,\"kbd_layout\":%d}",
            first ? "" : ",", key, dev[i].id, dev[i].player, dev[i].kind,
            dev[i].source,dev[i].touch_speed,dev[i].player_auto,dev[i].mouse_speed,
            dev[i].pad_layout,dev[i].kbd_layout);
        first = 0;
        if (n >= SETTINGS_MAX - 320)
          break;
      }
    n += snprintf(js + n, SETTINGS_MAX - (size_t)n, "]}\n");
    f_mkdir(SYS_DRV "/system/config");
    if (n > 0 && n < SETTINGS_MAX &&
        st_write_atomic(SETTINGS, js, (size_t)n) == 0)
      written = gen;
  }
  free(dev);
  free(js);
  busy = 0;
}
