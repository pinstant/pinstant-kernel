// engset.h - engine settings: an engine's manifest declares a few settings
// ("settings": [...], docs/engine-settings.md), the mini-dash edits them
// (sysui_engset.c), the OS keeps the values per engine in
// sys:/system/config/engine-settings/<engine id>.json and the engine reads
// them through the PES1 side table (pin_engine_settings.h).
// GPL-2.0-or-later.
#ifndef ENGSET_H
#define ENGSET_H

#include <stddef.h>
#include <stdint.h>

#define ENGSET_MAX      8            // settings per engine
#define ENGSET_OPTS     8            // options per choice
#define ENGSET_ID_MAX   24           // ids and values, with the NUL
#define ENGSET_LABEL    48
#define ENGSET_OPT_LABEL 32
#define ENGSET_RANGE_STEPS 1000      // (max - min) / step at most

enum { ENGSET_TOGGLE = 1, ENGSET_CHOICE, ENGSET_RANGE };

struct engset_opt { char value[ENGSET_ID_MAX], label[ENGSET_OPT_LABEL]; };
struct engset_def {
    char id[ENGSET_ID_MAX], label[ENGSET_LABEL];
    int type, nopt;
    struct engset_opt opt[ENGSET_OPTS];
    int32_t min, max, step;
    char def[ENGSET_ID_MAX];         // the default, as a value string
};
// Values are strings: "true" / "false", a choice's option value, a range's
// decimal integer.
struct engset {
    char engine[72];
    int n;
    struct engset_def d[ENGSET_MAX];
    char val[ENGSET_MAX][ENGSET_ID_MAX];
};

// ---- pure (host-tested) ----------------------------------------------------
// The manifest's "settings" array. 0 = fine (n may be 0: no "settings");
// -1 = invalid, err says why and out->n is 0. Values start at the defaults.
int  engset_parse_manifest(const char *js, size_t len, struct engset *out, char *err, size_t es);
// flags: ENGSET_GAME = a game's manifest: no "settings" of its own, only the
// standard ones its "dynamic_resolution" adds (an engine gets those too).
#define ENGSET_GAME 1
int  engset_parse_manifest_ex(const char *js, size_t len, struct engset *out, char *err, size_t es, int flags);
// Is v a valid value for d (a range value must be on a step).
int  engset_value_ok(const struct engset_def *d, const char *v);
// The values file: entries that match a setting and are valid replace its
// value; anything else is ignored. 0 = parsed, -1 = not JSON.
int  engset_parse_values(const char *js, size_t len, struct engset *s);
int  engset_format_values(const struct engset *s, char *out, size_t n);   // length, -1 if it doesn't fit
int  engset_find(const struct engset *s, const char *id);                // index, -1
// A choice's option index for the current value (0 if not found).
int  engset_choice_index(const struct engset *s, int i);
// Display text of setting i's value ("On", the option label, the number).
void engset_value_text(const struct engset *s, int i, char *out, size_t n);
// Step setting i: toggle flips; choice / range move by dir (-1 / +1) and stop
// at the ends. Returns 1 if the value changed.
int  engset_step(struct engset *s, int i, int dir);

// ---- the running engine (foreground) ---------------------------------------
// The settings of the engine in the game slot, loaded on first use for that
// engine id (also after a resume from the card). NULL = none declared.
const struct engset *engset_current(void);
int  engset_load(const char *engine_id, const char *engine_dir);   // n, or -1
int  engset_load_ex(const char *engine_id, const char *engine_dir, int flags);   // a game: ENGSET_GAME, its folder
// The screensaver slot's engine: its settings read-only (fresh = read again).
int  engset_get_ro(const char *engine_id, const char *engine_dir, int fresh, const char *id, char *buf, size_t len);
void engset_unload(void);                 // writes a change first
int  engset_get(const char *engine_id, const char *id, char *buf, size_t len);   // length, PIN_E_*
int  engset_set(int i, const char *v);    // 1 changed, 0 same, -1 invalid
int  engset_change(int i, int dir);       // engset_step on the live set; 1 changed
uint32_t engset_generation(void);         // bumps on every change
void engset_poll(void);                   // deferred save, from the foreground pump

// The mini-dash's Engine settings page is open: the game runs cooperatively
// (as with a live contextual tab) so a change shows behind the panel.
int  sysui_engset_open(void);

#endif
