// engset.c - engine settings (engset.h, docs/engine-settings.md): the
// manifest's "settings", the stored values and the running engine's set.
// GPL-2.0-or-later.
#include "engset.h"
#include "pin_abi.h"
#include "../lib/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- manifest ------------------------------------------------------------------
static int err_(char *err, size_t es, const char *msg, int idx)
{
    if (err && es) {
        if (idx >= 0) snprintf(err, es, "settings[%d]: %s", idx, msg);
        else snprintf(err, es, "settings: %s", msg);
    }
    return -1;
}

// ids and option values: 1..23 of a-z 0-9 _ -, starting with a letter or digit.
static int token_ok(const char *s)
{
    size_t n = strlen(s);
    if (!n || n >= ENGSET_ID_MAX || s[0] == '_' || s[0] == '-') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

// A JSON string that fits (len < cap) and is not empty.
static int get_text(const char *js, const json_tok_t *t, int n, int obj, const char *key, char *out, size_t cap)
{
    int v = json_obj_get(js, t, n, obj, key);
    if (v < 0 || t[v].type != JSON_STR) return -1;
    int l = json_str(js, &t[v], out, cap);
    return l <= 0 || (size_t)l >= cap ? -1 : 0;
}

static int get_i32(const char *js, const json_tok_t *t, int n, int obj, const char *key, int32_t *out)
{
    int64_t v;
    if (json_get_int(js, t, n, obj, key, &v) || v < -1000000000LL || v > 1000000000LL) return -1;
    *out = (int32_t)v;
    return 0;
}

int engset_value_ok(const struct engset_def *d, const char *v)
{
    if (!d || !v) return 0;
    if (d->type == ENGSET_TOGGLE) return !strcmp(v, "true") || !strcmp(v, "false");
    if (d->type == ENGSET_CHOICE) {
        for (int k = 0; k < d->nopt; k++) if (!strcmp(d->opt[k].value, v)) return 1;
        return 0;
    }
    if (d->type == ENGSET_RANGE) {
        const char *p = v;
        if (*p == '-') p++;
        if (!*p || strlen(v) > 11) return 0;
        for (; *p; p++) if (*p < '0' || *p > '9') return 0;
        long x = strtol(v, 0, 10);
        return x >= d->min && x <= d->max && (x - d->min) % d->step == 0;
    }
    return 0;
}

// "dynamic_resolution": true or {"default": bool, "min": 25..100 in steps of 5}
// adds the standard settings "dynres" (toggle) and "dynres_min" (range, %),
// docs/engine-settings.md. 0 = added or absent, -1 = invalid (err says why).
static int add_dynres(const char *js, const json_tok_t *t, int n, int root, struct engset *out, char *err, size_t es)
{
    int v = json_obj_get(js, t, n, root, "dynamic_resolution");
    if (v < 0) return 0;
    int on = 0, b = 0;
    int64_t mn = 50;
    if (t[v].type == JSON_BOOL && json_bool(js, &t[v], &b) == 0) { if (!b) return 0; }   // false: not added
    else if (t[v].type == JSON_OBJ) {
        int d = json_obj_get(js, t, n, v, "default"), m = json_obj_get(js, t, n, v, "min");
        if (d >= 0 && json_bool(js, &t[d], &on)) return err_(err, es, "dynamic_resolution: \"default\" is true or false", -1);
        if (m >= 0 && (json_int(js, &t[m], &mn) || mn < 25 || mn > 100 || mn % 5))
            return err_(err, es, "dynamic_resolution: \"min\" is 25..100 in steps of 5", -1);
    } else return err_(err, es, "dynamic_resolution is true or an object", -1);
    if (engset_find(out, "dynres") >= 0 || engset_find(out, "dynres_min") >= 0)
        return err_(err, es, "dynamic_resolution: \"dynres\" / \"dynres_min\" are declared as well", -1);
    if (out->n + 2 > ENGSET_MAX) return err_(err, es, "dynamic_resolution adds two settings: at most 6 others", -1);
    struct engset_def *d = &out->d[out->n];
    memset(d, 0, 2 * sizeof *d);
    snprintf(d[0].id, sizeof d[0].id, "dynres");
    snprintf(d[0].label, sizeof d[0].label, "Dynamic resolution");
    d[0].type = ENGSET_TOGGLE;
    snprintf(d[0].def, sizeof d[0].def, "%s", on ? "true" : "false");
    snprintf(d[1].id, sizeof d[1].id, "dynres_min");
    snprintf(d[1].label, sizeof d[1].label, "Lowest resolution (%%)");
    d[1].type = ENGSET_RANGE;
    d[1].min = 25; d[1].max = 100; d[1].step = 5;
    snprintf(d[1].def, sizeof d[1].def, "%ld", (long)mn);
    snprintf(out->val[out->n], sizeof out->val[0], "%s", d[0].def);
    snprintf(out->val[out->n + 1], sizeof out->val[0], "%s", d[1].def);
    out->n += 2;
    return 0;
}

int engset_parse_manifest(const char *js, size_t len, struct engset *out, char *err, size_t es)
{
    return engset_parse_manifest_ex(js, len, out, err, es, 0);
}

int engset_parse_manifest_ex(const char *js, size_t len, struct engset *out, char *err, size_t es, int flags)
{
    memset(out, 0, sizeof *out);
    if (err && es) err[0] = 0;
    if (!js || !len) return 0;
    int max = 4096;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    if (!t) return err_(err, es, "out of memory", -1);
    int n = json_parse(js, len, t, max), rc = 0;
    if (n <= 0 || t[0].type != JSON_OBJ) { free(t); return err_(err, es, "the manifest is not a JSON object", -1); }
    int root = 0;
    int m = json_obj_get(js, t, n, 0, "manifest");          // a pin.json: the manifest is one level down
    if (m >= 0 && t[m].type == JSON_OBJ) root = m;
    int sa = (flags & ENGSET_GAME) ? -1 : json_obj_get(js, t, n, root, "settings");   // a game: only the standard ones
    if (sa < 0) goto dynres;
    if (t[sa].type != JSON_ARR) { rc = err_(err, es, "must be an array", -1); goto out; }
    if (t[sa].size > ENGSET_MAX) { rc = err_(err, es, "at most 8 settings", -1); goto out; }
    for (int i = 0; i < t[sa].size; i++) {
        int e = json_arr_get(t, n, sa, i);
        struct engset_def *d = &out->d[i];
        char ty[12];
        if (e < 0 || t[e].type != JSON_OBJ) { rc = err_(err, es, "must be an object", i); goto out; }
        if (get_text(js, t, n, e, "id", d->id, sizeof d->id) || !token_ok(d->id)) { rc = err_(err, es, "\"id\": 1-23 of a-z 0-9 _ -", i); goto out; }
        for (int k = 0; k < i; k++) if (!strcmp(out->d[k].id, d->id)) { rc = err_(err, es, "\"id\" repeats an earlier one", i); goto out; }
        if (get_text(js, t, n, e, "label", d->label, sizeof d->label)) { rc = err_(err, es, "\"label\": 1-47 bytes", i); goto out; }
        if (get_text(js, t, n, e, "type", ty, sizeof ty)) { rc = err_(err, es, "\"type\" missing", i); goto out; }
        int dv = json_obj_get(js, t, n, e, "default");
        if (!strcmp(ty, "toggle")) {
            d->type = ENGSET_TOGGLE;
            int b = 0;
            if (dv >= 0 && json_bool(js, &t[dv], &b)) { rc = err_(err, es, "a toggle's \"default\" is true or false", i); goto out; }
            snprintf(d->def, sizeof d->def, "%s", b ? "true" : "false");
        } else if (!strcmp(ty, "choice")) {
            d->type = ENGSET_CHOICE;
            int oa = json_obj_get(js, t, n, e, "options");
            if (oa < 0 || t[oa].type != JSON_ARR || t[oa].size < 2 || t[oa].size > ENGSET_OPTS) { rc = err_(err, es, "a choice needs 2-8 \"options\"", i); goto out; }
            for (int k = 0; k < t[oa].size; k++) {
                int o = json_arr_get(t, n, oa, k);
                struct engset_opt *op = &d->opt[k];
                if (o < 0 || t[o].type != JSON_OBJ || get_text(js, t, n, o, "value", op->value, sizeof op->value) || !token_ok(op->value) ||
                    get_text(js, t, n, o, "label", op->label, sizeof op->label)) {
                    rc = err_(err, es, "each option needs \"value\" (1-23 of a-z 0-9 _ -) and \"label\" (1-31 bytes)", i); goto out;
                }
                for (int j = 0; j < k; j++) if (!strcmp(d->opt[j].value, op->value)) { rc = err_(err, es, "an option value repeats", i); goto out; }
            }
            d->nopt = t[oa].size;
            snprintf(d->def, sizeof d->def, "%s", d->opt[0].value);
            if (dv >= 0) {
                char v[ENGSET_ID_MAX];
                if (t[dv].type != JSON_STR || json_str(js, &t[dv], v, sizeof v) < 0) { rc = err_(err, es, "a choice's \"default\" is one of its option values", i); goto out; }
                snprintf(d->def, sizeof d->def, "%s", v);
            }
        } else if (!strcmp(ty, "range")) {
            d->type = ENGSET_RANGE;
            d->step = 1;
            if (get_i32(js, t, n, e, "min", &d->min) || get_i32(js, t, n, e, "max", &d->max) || d->min >= d->max) { rc = err_(err, es, "a range needs integer \"min\" < \"max\"", i); goto out; }
            if (json_obj_get(js, t, n, e, "step") >= 0 && (get_i32(js, t, n, e, "step", &d->step) || d->step <= 0)) { rc = err_(err, es, "\"step\" is a positive integer", i); goto out; }
            if (((int64_t)d->max - d->min) % d->step || ((int64_t)d->max - d->min) / d->step > ENGSET_RANGE_STEPS) { rc = err_(err, es, "max - min must be a multiple of step, at most 1000 steps", i); goto out; }
            int32_t x = d->min;
            if (dv >= 0) {
                int64_t v;
                if (json_int(js, &t[dv], &v) || v < d->min || v > d->max) { rc = err_(err, es, "a range's \"default\" is an integer from min to max", i); goto out; }
                x = (int32_t)v;
            }
            snprintf(d->def, sizeof d->def, "%ld", (long)x);
        } else { rc = err_(err, es, "\"type\" is toggle, choice or range", i); goto out; }
        if (!engset_value_ok(d, d->def)) { rc = err_(err, es, "\"default\" is not one of its values", i); goto out; }
        snprintf(out->val[i], sizeof out->val[i], "%s", d->def);
        out->n = i + 1;
    }
dynres:
    rc = add_dynres(js, t, n, root, out, err, es);
out:
    free(t);
    if (rc) { out->n = 0; return rc; }
    return 0;
}

// ---- values ------------------------------------------------------------------
int engset_find(const struct engset *s, const char *id)
{
    if (!s || !id) return -1;
    for (int i = 0; i < s->n; i++) if (!strcmp(s->d[i].id, id)) return i;
    return -1;
}

int engset_parse_values(const char *js, size_t len, struct engset *s)
{
    json_tok_t t[128];
    if (!js || !len) return -1;
    int n = json_parse(js, len, t, 128);
    if (n <= 0 || t[0].type != JSON_OBJ) return -1;
    int vo = json_obj_get(js, t, n, 0, "values");
    if (vo < 0 || t[vo].type != JSON_OBJ) return 0;
    for (int i = 0; i < s->n; i++) {
        int v = json_obj_get(js, t, n, vo, s->d[i].id);
        if (v < 0) continue;
        char buf[ENGSET_ID_MAX];
        int b;
        int64_t x;
        if (t[v].type == JSON_BOOL && json_bool(js, &t[v], &b) == 0) snprintf(buf, sizeof buf, "%s", b ? "true" : "false");
        else if (t[v].type == JSON_NUM && json_int(js, &t[v], &x) == 0) snprintf(buf, sizeof buf, "%lld", (long long)x);
        else if (t[v].type != JSON_STR || json_str(js, &t[v], buf, sizeof buf) >= (int)sizeof buf || buf[0] == 0) continue;
        if (engset_value_ok(&s->d[i], buf)) snprintf(s->val[i], sizeof s->val[i], "%s", buf);
    }
    return 0;
}

int engset_format_values(const struct engset *s, char *out, size_t n)
{
    int k = snprintf(out, n, "{\n  \"version\": 1,\n  \"values\": {");
    for (int i = 0; i < s->n && k > 0 && (size_t)k < n; i++) {
        const struct engset_def *d = &s->d[i];
        int str = d->type == ENGSET_CHOICE;
        k += snprintf(out + k, n - (size_t)k, "%s\n    \"%s\": %s%s%s", i ? "," : "", d->id, str ? "\"" : "", s->val[i], str ? "\"" : "");
    }
    if (k > 0 && (size_t)k < n) k += snprintf(out + k, n - (size_t)k, "%s}\n}\n", s->n ? "\n  " : "");
    return k > 0 && (size_t)k < n ? k : -1;
}

int engset_choice_index(const struct engset *s, int i)
{
    const struct engset_def *d = &s->d[i];
    for (int k = 0; k < d->nopt; k++) if (!strcmp(d->opt[k].value, s->val[i])) return k;
    return 0;
}

void engset_value_text(const struct engset *s, int i, char *out, size_t n)
{
    const struct engset_def *d = &s->d[i];
    if (d->type == ENGSET_TOGGLE) snprintf(out, n, "%s", strcmp(s->val[i], "true") ? "Off" : "On");
    else if (d->type == ENGSET_CHOICE) snprintf(out, n, "%s", d->opt[engset_choice_index(s, i)].label);
    else snprintf(out, n, "%s", s->val[i]);
}

int engset_step(struct engset *s, int i, int dir)
{
    if (!s || i < 0 || i >= s->n) return 0;
    struct engset_def *d = &s->d[i];
    char v[ENGSET_ID_MAX];
    if (d->type == ENGSET_TOGGLE) snprintf(v, sizeof v, "%s", strcmp(s->val[i], "true") ? "true" : "false");
    else if (d->type == ENGSET_CHOICE) {
        int k = engset_choice_index(s, i) + (dir < 0 ? -1 : 1);
        if (k < 0 || k >= d->nopt) return 0;
        snprintf(v, sizeof v, "%s", d->opt[k].value);
    } else {
        long x = strtol(s->val[i], 0, 10) + (dir < 0 ? -d->step : d->step);
        if (x < d->min || x > d->max) return 0;
        snprintf(v, sizeof v, "%ld", x);
    }
    if (!strcmp(v, s->val[i])) return 0;
    snprintf(s->val[i], sizeof s->val[i], "%s", v);
    return 1;
}

// ---- the running engine ------------------------------------------------------
// Only the foreground touches `live`; other cores read nothing of it.
static struct engset live;
static int live_loaded;                      // live.engine names the engine (n may be 0)
static uint32_t generation, written;

const struct engset *engset_current(void) { return live_loaded && live.n ? &live : 0; }
uint32_t engset_generation(void) { return __atomic_load_n(&generation, __ATOMIC_ACQUIRE); }
static void bump(void) { __atomic_add_fetch(&generation, 1, __ATOMIC_RELEASE); }

int engset_get(const char *engine_id, const char *id, char *buf, size_t len)
{
    if (!engine_id || !live_loaded || strcmp(engine_id, live.engine)) return PIN_E_NOENT;
    int i = engset_find(&live, id);
    if (i < 0) return PIN_E_NOENT;
    size_t l = strlen(live.val[i]);
    if (buf && len) snprintf(buf, len, "%s", live.val[i]);
    return (int)l;
}

int engset_set(int i, const char *v)
{
    if (!live_loaded || i < 0 || i >= live.n || !engset_value_ok(&live.d[i], v)) return -1;
    if (!strcmp(live.val[i], v)) return 0;
    snprintf(live.val[i], sizeof live.val[i], "%s", v);
    bump();
    return 1;
}

int engset_change(int i, int dir)
{
    if (!live_loaded || !engset_step(&live, i, dir)) return 0;
    bump();
    return 1;
}

#ifdef HOST
// Host tests load from memory (engset_load_text) and save to a buffer.
char engset_host_saved[2048];
int engset_load_text(const char *engine_id, const char *manifest, const char *values)
{
    struct engset s;
    char err[96];
    engset_unload();
    if (engset_parse_manifest(manifest, manifest ? strlen(manifest) : 0, &s, err, sizeof err)) s.n = 0;
    if (values) engset_parse_values(values, strlen(values), &s);
    snprintf(s.engine, sizeof s.engine, "%s", engine_id);
    live = s; live_loaded = 1; written = engset_generation();
    return s.n;
}
static void save_now(void)
{
    if (live_loaded && live.n && written != engset_generation() &&
        engset_format_values(&live, engset_host_saved, sizeof engset_host_saved) > 0)
        written = engset_generation();
}
int  engset_load(const char *engine_id, const char *engine_dir) { (void)engine_dir; return engset_load_text(engine_id, 0, 0); }
int  engset_load_ex(const char *engine_id, const char *engine_dir, int flags) { (void)flags; return engset_load(engine_id, engine_dir); }
#else
#include "storage_int.h"
#include "subsystem_guard.h"
#include "sysdrive.h"
#define ENGSET_DIR SYS_DRV "/system/config/engine-settings"

static void path_for(char *o, size_t n, const char *engine_id) { snprintf(o, n, "%s/%s.json", ENGSET_DIR, engine_id); }

static void save_now(void)
{
    if (!live_loaded || !live.n || written == engset_generation() || !sysdrive_mounted()) return;
    char js[1024], path[160];
    uint32_t g = engset_generation();
    int n = engset_format_values(&live, js, sizeof js);
    path_for(path, sizeof path, live.engine);
    f_mkdir(SYS_DRV "/system/config");
    f_mkdir(ENGSET_DIR);
    if (n > 0 && st_write_atomic(path, js, (size_t)n) == 0) { written = g; st_log("engset: %s saved", live.engine); }
}

// The declared settings of <dir>/manifest.json with the stored values.
static void read_set(struct engset *s, const char *id, const char *dir, int flags)
{
    char path[200], err[96];
    size_t len = 0;
    snprintf(path, sizeof path, "%s/manifest.json", dir ? dir : "");
    char *js = dir ? st_read_file(path, 256 * 1024, &len) : 0;
    if (engset_parse_manifest_ex(js, js ? len : 0, s, err, sizeof err, flags)) st_log("engset: %s: %s (ignored)", id, err);
    free(js);
    if (s->n && sysdrive_mounted()) {
        path_for(path, sizeof path, id);
        js = st_read_file(path, 4096, &len);
        if (js) engset_parse_values(js, len, s);
        free(js);
    }
    snprintf(s->engine, sizeof s->engine, "%s", id);
}

int engset_load_ex(const char *engine_id, const char *engine_dir, int flags)
{
    if (!engine_id || !engine_id[0]) return -1;
    if (live_loaded && !strcmp(live.engine, engine_id)) return live.n;
    engset_unload();
    struct engset s;
    read_set(&s, engine_id, engine_dir, flags);
    live = s;
    live_loaded = 1;
    written = engset_generation();
    if (s.n) st_log("engset: %s has %d settings", engine_id, s.n);
    return s.n;
}
int engset_load(const char *engine_id, const char *engine_dir) { return engset_load_ex(engine_id, engine_dir, 0); }

// A screensaver run by an engine reads its engine's settings but cannot open
// the mini-dash: a read-only copy, read again at each start (`fresh`).
static struct engset ro;
static int ro_loaded;
int engset_get_ro(const char *engine_id, const char *engine_dir, int fresh, const char *id, char *buf, size_t len)
{
    if (!engine_id || !engine_id[0]) return PIN_E_NOENT;
    if (fresh || !ro_loaded || strcmp(ro.engine, engine_id)) {
        read_set(&ro, engine_id, engine_dir, 0);
        ro_loaded = 1;
    }
    int i = engset_find(&ro, id);
    if (i < 0) return PIN_E_NOENT;
    if (buf && len) snprintf(buf, len, "%s", ro.val[i]);
    return (int)strlen(ro.val[i]);
}
#endif

void engset_unload(void)
{
    if (!live_loaded) return;
    save_now();
    live_loaded = 0;
    memset(&live, 0, sizeof live);
}

void engset_poll(void)
{
#ifndef HOST
    if (spin_live && (smp_core_id() != 1 || spin_held_by_me(L_NET) ||
                      spin_held_by_me(L_FS) || spin_held_by_me(L_USB)))
        return;
#endif
    save_now();
}
