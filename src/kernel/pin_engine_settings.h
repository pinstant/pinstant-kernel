/* Pinstant engine settings, optional PES1 side table. SPDX-License-Identifier: MIT
 *
 * An engine declares its settings in its manifest ("settings": [...]); the
 * player changes them from the mini-dash (Home > Engine settings) and
 * the OS keeps the values per engine. The engine reads them here. An OS
 * without this table returns NULL from get_abi(PIN_ENGINE_SETTINGS_ABI, ...):
 * use the defaults from your manifest (the SDK helpers in pin_engine.h do).
 * Same file as the SDK's include/pinstant/pin_engine_settings.h. */
#ifndef PIN_ENGINE_SETTINGS_H
#define PIN_ENGINE_SETTINGS_H
#include <stdint.h>
#define PIN_ENGINE_SETTINGS_ABI 0x50455331u /* PES1 */
struct pin_engine_settings_api {
    uint32_t abi_major,abi_minor,size,reserved;
    /* The value of setting id as text: "true"/"false" (toggle), the option
     * value (choice), a decimal integer (range). Copies it NUL-terminated
     * (cut to len-1) and returns its full length; PIN_E_NOENT if the running
     * engine has no such setting, PIN_E_ACCES if the caller is not an engine
     * running in the game slot. */
    int (*get)(const char *id,char *buf,uint32_t len);
    /* Changes whenever the player changes a setting: compare with the last
     * value you saw, once per frame, and re-read what you use. While the
     * mini-dash's Engine settings page is open, your main loop keeps running
     * (paused, with neutral input, as for a live contextual tab): keep
     * presenting so a change shows behind the panel. */
    uint32_t (*generation)(void);
};
#endif
