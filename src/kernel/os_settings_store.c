// os_settings_store.c - deferred foreground file I/O for os_settings.h
// (the pattern of inputdev_store.c): sys:/system/config/os-settings.json.
// GPL-2.0-or-later.
#include "os_settings.h"
#include "storage_int.h"
#include "subsystem_guard.h"
#include "sysdrive.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OS_SETTINGS_PATH SYS_DRV "/system/config/os-settings.json"
#define OS_SETTINGS_MAX  4096

void os_settings_poll(void)
{
#ifndef HOST
    if (spin_live && (!smp_on_fg_core() || spin_held_by_me(L_NET) ||
                      spin_held_by_me(L_FS) || spin_held_by_me(L_USB)))
        return;
#endif
    static uint32_t loaded_drive, written;
    static int loaded, busy;
    static uint64_t checked;
    if (busy) return;
    uint64_t now = st_ms();
    if (checked && now - checked < 1000) return;
    checked = now ? now : 1;                  // at most one look at the drive per second
    if (!sysdrive_mounted()) return;
    uint32_t drive = sysdrive_generation();
    if (loaded && drive != loaded_drive) loaded = 0;      // another system key: its file, unless the user chose since
    uint32_t gen = os_settings_generation();
    if (loaded && (gen == written || !os_settings_stored())) return;
    busy = 1;
    if (!loaded) {
        loaded = 1;
        loaded_drive = drive;
        size_t len = 0;
        char *js = st_read_file(OS_SETTINGS_PATH, OS_SETTINGS_MAX, &len);
        struct os_settings s;
        os_settings_defaults(&s, 0);
        // A choice made before the key mounted wins over the file (and is
        // saved below). A corrupt file is ignored: defaults until a choice.
        if (js && os_settings_parse(js, len, &s) == 0 && os_settings_adopt_loaded(&s))
            written = gen = os_settings_generation();
        free(js);
        os_settings_load_done();                       // a volume chosen before this is kept, and saved
        gen = os_settings_generation();
    }
    if (os_settings_stored() && gen != written) {
        struct os_settings s;
        char js[1024];
        os_settings_get(&s);
        int n = os_settings_format(&s, js, sizeof js);
        f_mkdir(SYS_DRV "/system/config");
        if (n > 0 && st_write_atomic(OS_SETTINGS_PATH, js, (size_t)n) == 0) written = gen;
    }
    busy = 0;
}
