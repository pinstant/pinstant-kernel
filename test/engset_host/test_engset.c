// test_engset.c - engine settings (engset.c) on the host: run.py.
#include <stdio.h>
#include <string.h>
#include "../../src/kernel/engset.h"
#include "../../src/kernel/pin_abi.h"

int engset_load_text(const char *engine_id, const char *manifest, const char *values);
extern char engset_host_saved[];
int sysui_engset_open(void) { return 0; }
static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static const char *GOOD =
    "{\"id\":\"org.x.engine\",\"settings\":["
    "{\"id\":\"scale\",\"label\":\"Scaling\",\"type\":\"choice\",\"options\":[{\"value\":\"pixel\",\"label\":\"Pixel perfect\"},{\"value\":\"fit\",\"label\":\"Fit screen\"}],\"default\":\"fit\"},"
    "{\"id\":\"show_fps\",\"label\":\"Show FPS\",\"type\":\"toggle\",\"default\":true},"
    "{\"id\":\"volume\",\"label\":\"Volume\",\"type\":\"range\",\"min\":0,\"max\":100,\"step\":10,\"default\":80}]}";

static int bad(const char *settings, const char *why)
{
    char js[1024], err[96];
    struct engset s;
    snprintf(js, sizeof js, "{\"settings\":%s}", settings);
    int r = engset_parse_manifest(js, strlen(js), &s, err, sizeof err);
    if (r == 0) printf("FAIL: accepted (%s): %s\n", why, settings);
    else if (s.n) printf("FAIL: n left set (%s)\n", why);
    return r != 0 && !s.n;
}

static void dynres(void)
{
    struct engset s;
    char err[96];
    const char *eng = "{\"settings\":[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\"}],\"dynamic_resolution\":{\"default\":true,\"min\":60}}";
    CHECK(engset_parse_manifest(eng, strlen(eng), &s, err, sizeof err) == 0 && s.n == 3, "dynamic_resolution adds two settings after the engine's");
    CHECK(!strcmp(s.d[1].id, "dynres") && s.d[1].type == ENGSET_TOGGLE && !strcmp(s.val[1], "true"), "dynres: a toggle, its default");
    CHECK(!strcmp(s.d[2].id, "dynres_min") && s.d[2].type == ENGSET_RANGE && s.d[2].min == 25 && s.d[2].max == 100 &&
          s.d[2].step == 5 && !strcmp(s.val[2], "60"), "dynres_min: 25..100 by 5, its default");
    const char *game = "{\"settings\":[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\"}],\"dynamic_resolution\":true}";
    CHECK(engset_parse_manifest_ex(game, strlen(game), &s, err, sizeof err, ENGSET_GAME) == 0 && s.n == 2 &&
          !strcmp(s.d[0].id, "dynres") && !strcmp(s.val[0], "false") && !strcmp(s.val[1], "50"), "a game: only the standard ones, defaults off / 50");
    const char *none = "{\"dynamic_resolution\":false}";
    CHECK(engset_parse_manifest(none, strlen(none), &s, err, sizeof err) == 0 && s.n == 0, "false: nothing added");
    const char *bad1 = "{\"dynamic_resolution\":{\"min\":33}}", *bad2 = "{\"dynamic_resolution\":\"on\"}";
    const char *bad3 = "{\"settings\":[{\"id\":\"dynres\",\"label\":\"D\",\"type\":\"toggle\"}],\"dynamic_resolution\":true}";
    CHECK(engset_parse_manifest(bad1, strlen(bad1), &s, err, sizeof err) != 0 && s.n == 0, "min off a step: refused");
    CHECK(engset_parse_manifest(bad2, strlen(bad2), &s, err, sizeof err) != 0, "a string: refused");
    CHECK(engset_parse_manifest(bad3, strlen(bad3), &s, err, sizeof err) != 0, "dynres declared twice: refused");
    char seven[1024];
    int k = snprintf(seven, sizeof seven, "{\"dynamic_resolution\":true,\"settings\":[");
    for (int i = 0; i < 7; i++) k += snprintf(seven + k, sizeof seven - k, "%s{\"id\":\"s%d\",\"label\":\"S\",\"type\":\"toggle\"}", i ? "," : "", i);
    snprintf(seven + k, sizeof seven - k, "]}");
    CHECK(engset_parse_manifest(seven, strlen(seven), &s, err, sizeof err) != 0, "7 + 2 settings: refused");
    CHECK(engset_load_text("org.x.e2", eng, "{\"values\":{\"dynres\":false,\"dynres_min\":75}}") == 3, "loads with values");
    char v[24];
    CHECK(engset_get("org.x.e2", "dynres", v, sizeof v) == 5 && !strcmp(v, "false"), "stored dynres");
    CHECK(engset_get("org.x.e2", "dynres_min", v, sizeof v) == 2 && !strcmp(v, "75"), "stored dynres_min");
    engset_unload();
}

int main(void)
{
    struct engset s;
    char err[96];
    dynres();
    CHECK(engset_parse_manifest(GOOD, strlen(GOOD), &s, err, sizeof err) == 0 && s.n == 3, "a good manifest parses");
    CHECK(!strcmp(s.val[0], "fit") && !strcmp(s.val[1], "true") && !strcmp(s.val[2], "80"), "values start at the defaults");
    CHECK(engset_parse_manifest("{\"id\":\"a\"}", 10, &s, err, sizeof err) == 0 && s.n == 0, "no settings: fine, none");
    const char *pinjson = "{\"manifest\":{\"settings\":[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\"}]}}";
    CHECK(engset_parse_manifest(pinjson, strlen(pinjson), &s, err, sizeof err) == 0 && s.n == 1 && !strcmp(s.val[0], "false"), "a pin.json's manifest; toggle default false");
    const char *nodef = "{\"settings\":[{\"id\":\"c\",\"label\":\"C\",\"type\":\"choice\",\"options\":[{\"value\":\"a\",\"label\":\"A\"},{\"value\":\"b\",\"label\":\"B\"}]},"
                        "{\"id\":\"r\",\"label\":\"R\",\"type\":\"range\",\"min\":-5,\"max\":5}]}";
    CHECK(engset_parse_manifest(nodef, strlen(nodef), &s, err, sizeof err) == 0 && !strcmp(s.val[0], "a") && !strcmp(s.val[1], "-5"), "defaults: first option, min");

    int ok = 1;
    ok &= bad("{}", "not an array");
    ok &= bad("[1]", "element not an object");
    ok &= bad("[{\"label\":\"A\",\"type\":\"toggle\"}]", "no id");
    ok &= bad("[{\"id\":\"Bad\",\"label\":\"A\",\"type\":\"toggle\"}]", "upper-case id");
    ok &= bad("[{\"id\":\"a_very_long_identifier_x\",\"label\":\"A\",\"type\":\"toggle\"}]", "id too long");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"a\",\"label\":\"B\",\"type\":\"toggle\"}]", "duplicate id");
    ok &= bad("[{\"id\":\"a\",\"type\":\"toggle\"}]", "no label");
    ok &= bad("[{\"id\":\"a\",\"label\":\"\",\"type\":\"toggle\"}]", "empty label");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"slider\"}]", "unknown type");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\",\"default\":\"yes\"}]", "toggle default a string");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"choice\",\"options\":[{\"value\":\"x\",\"label\":\"X\"}]}]", "one option");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"choice\",\"options\":[{\"value\":\"x\",\"label\":\"X\"},{\"value\":\"x\",\"label\":\"Y\"}]}]", "repeated option");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"choice\",\"options\":[{\"value\":\"x\",\"label\":\"X\"},{\"value\":\"y\"}]}]", "option without label");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"choice\",\"options\":[{\"value\":\"x\",\"label\":\"X\"},{\"value\":\"y\",\"label\":\"Y\"}],\"default\":\"z\"}]", "choice default not an option");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":5,\"max\":5}]", "min = max");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":0,\"max\":10,\"step\":3}]", "max - min not a multiple of step");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":0,\"max\":10,\"step\":0}]", "step 0");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":0,\"max\":5000}]", "too many steps");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":0,\"max\":10,\"step\":2,\"default\":3}]", "range default off a step");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"range\",\"min\":0,\"max\":10,\"default\":11}]", "range default past max");
    ok &= bad("[{\"id\":\"a\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"b\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"c\",\"label\":\"A\",\"type\":\"toggle\"},"
              "{\"id\":\"d\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"e\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"f\",\"label\":\"A\",\"type\":\"toggle\"},"
              "{\"id\":\"g\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"h\",\"label\":\"A\",\"type\":\"toggle\"},{\"id\":\"i\",\"label\":\"A\",\"type\":\"toggle\"}]", "nine settings");
    CHECK(ok, "invalid manifests are refused");

    // the values file: valid entries win, the rest is ignored
    CHECK(engset_load_text("org.x.engine", GOOD,
          "{\"version\":1,\"values\":{\"scale\":\"pixel\",\"show_fps\":\"maybe\",\"volume\":35,\"other\":1}}") == 3, "load");
    char v[24];
    CHECK(engset_get("org.x.engine", "scale", v, sizeof v) == 5 && !strcmp(v, "pixel"), "a stored choice is used");
    CHECK(engset_get("org.x.engine", "show_fps", v, sizeof v) == 4 && !strcmp(v, "true"), "a bad stored toggle keeps the default");
    CHECK(engset_get("org.x.engine", "volume", v, sizeof v) == 2 && !strcmp(v, "80"), "a range value off a step keeps the default");
    CHECK(engset_get("org.x.engine", "nope", v, sizeof v) == PIN_E_NOENT, "an unknown id is NOENT");
    CHECK(engset_get("org.y.other", "scale", v, sizeof v) == PIN_E_NOENT, "another engine's id is NOENT");
    CHECK(engset_get("org.x.engine", "scale", v, 3) == 5 && !strcmp(v, "pi"), "a short buffer is cut, full length returned");

    // changes, the generation, the save
    uint32_t g = engset_generation();
    CHECK(engset_change(2, 1) == 1 && engset_get("org.x.engine", "volume", v, sizeof v) > 0 && !strcmp(v, "90"), "range up a step");
    CHECK(engset_change(2, 1) == 1 && engset_change(2, 1) == 0, "range stops at max");
    CHECK(engset_change(0, -1) == 0 && engset_change(0, 1) == 1, "choice stops at the first option, moves on");
    CHECK(engset_set(1, "false") == 1 && engset_set(1, "false") == 0 && engset_set(1, "nah") == -1, "set: changed, same, invalid");
    CHECK(engset_generation() == g + 4, "every change bumps the generation once");
    engset_poll();
    CHECK(strstr(engset_host_saved, "\"scale\": \"fit\"") && strstr(engset_host_saved, "\"show_fps\": false") && strstr(engset_host_saved, "\"volume\": 100"), "saved");
    char saved[2048];
    snprintf(saved, sizeof saved, "%s", engset_host_saved);
    CHECK(engset_load_text("org.x.engine", GOOD, saved) == 3 &&
          engset_get("org.x.engine", "volume", v, sizeof v) > 0 && !strcmp(v, "100") &&
          engset_get("org.x.engine", "scale", v, sizeof v) > 0 && !strcmp(v, "fit"), "the saved file round-trips");
    engset_unload();
    CHECK(!engset_current() && engset_get("org.x.engine", "scale", v, sizeof v) == PIN_E_NOENT, "unloaded: none");

    printf(fails ? "%d check(s) FAILED\n" : "all checks passed\n", fails);
    return fails != 0;
}
