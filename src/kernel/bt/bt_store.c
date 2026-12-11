// bt_store.c - paired devices table and bt.json (see bt_store.h). GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bt_store.h"
#include "../../lib/json.h"

static void wipe(void *p, size_t n) { volatile uint8_t *b = p; while (n--) *b++ = 0; }

void bts_init(struct bts *s) { wipe(s, sizeof *s); s->enabled = 1; }

void bts_addr_str(const uint8_t a[6], char out[18])
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
}

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

int bts_addr_parse(const char *s, uint8_t a[6])
{
    if (strlen(s) != 17) return -1;
    for (int i = 0; i < 6; i++) {
        int h = hexv(s[3 * i]), l = hexv(s[3 * i + 1]);
        if (h < 0 || l < 0 || (i < 5 && s[3 * i + 2] != ':')) return -1;
        a[5 - i] = (uint8_t)(h << 4 | l);
    }
    return 0;
}

static int hex_parse(const char *s, uint8_t *k, int n)
{
    if (strlen(s) != (size_t)(2 * n)) return -1;
    for (int i = 0; i < n; i++) {
        int h = hexv(s[2 * i]), l = hexv(s[2 * i + 1]);
        if (h < 0 || l < 0) return -1;
        k[i] = (uint8_t)(h << 4 | l);
    }
    return 0;
}
static int key_parse(const char *s, uint8_t k[16]) { return hex_parse(s, k, 16); }

int bts_parse(struct bts *s, const char *js, size_t n)
{
    bts_init(s);
    if (!n) return -1;
    int max = (int)(n / 2) + 32;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int nt = t ? json_parse(js, n, t, max) : -1;
    if (nt <= 0 || t[0].type != JSON_OBJ) { free(t); return -1; }
    int en = json_obj_get(js, t, nt, 0, "enabled"), b = 1;
    if (en >= 0 && json_bool(js, &t[en], &b) == 0) s->enabled = b != 0;
    int arr = json_obj_get(js, t, nt, 0, "devices");
    if (arr >= 0 && t[arr].type == JSON_ARR)
        for (int i = 0; i < t[arr].size && s->n < BTS_MAX; i++) {
            int o = json_arr_get(t, nt, arr, i);
            if (o < 0 || t[o].type != JSON_OBJ) continue;
            struct bts_dev *d = &s->d[s->n];
            char as[24] = "", ks[40] = "";
            int64_t kt = 0, last = 0, le = 0;
            wipe(d, sizeof *d);
            if (json_get_str(js, t, nt, o, "addr", as, sizeof as) || bts_addr_parse(as, d->addr) ||
                json_get_str(js, t, nt, o, "key", ks, sizeof ks) || key_parse(ks, d->key) ||
                json_get_int(js, t, nt, o, "key_type", &kt) || kt < 0 || kt > 16) {
                wipe(d, sizeof *d); wipe(ks, sizeof ks);
                continue;
            }
            wipe(ks, sizeof ks);
            d->key_type = (uint8_t)kt;
            if (json_get_int(js, t, nt, o, "le", &le) == 0 && le >= 1 && le <= 2) {   // LE: EDIV and Rand too
                char es[8] = "", rs[24] = "";
                if (json_get_str(js, t, nt, o, "ediv", es, sizeof es) || hex_parse(es, d->ediv, 2) ||
                    json_get_str(js, t, nt, o, "rand", rs, sizeof rs) || hex_parse(rs, d->rnd, 8)) { wipe(d, sizeof *d); continue; }
                d->le = (uint8_t)le;
            } else if (kt > 8) { wipe(d, sizeof *d); continue; }
            json_get_str(js, t, nt, o, "name", d->name, sizeof d->name);
            json_get_str(js, t, nt, o, "kind", d->kind, sizeof d->kind);
            if (json_get_int(js, t, nt, o, "last", &last) == 0) d->last = last;
            if (bts_find(s, d->addr)) { wipe(d, sizeof *d); continue; }        // duplicate: the first wins
            s->n++;
        }
    free(t);
    return 0;
}

size_t bts_format(const struct bts *s, char *out, size_t cap)
{
    size_t k = 0;
    char tmp[128];
#define PUT(...) do { int w_ = snprintf(out ? out + (k < cap ? k : cap) : 0, k < cap ? cap - k : 0, __VA_ARGS__); if (w_ > 0) k += (size_t)w_; } while (0)
    PUT("{\"version\":1,\"enabled\":%s,\"devices\":[", s->enabled ? "true" : "false");
    for (int i = 0; i < s->n; i++) {
        const struct bts_dev *d = &s->d[i];
        char as[18], ks[33];
        bts_addr_str(d->addr, as);
        for (int j = 0; j < 16; j++) snprintf(ks + 2 * j, 3, "%02x", d->key[j]);
        PUT("%s\n {\"addr\":\"%s\",", i ? "," : "", as);
        json_escape(tmp, sizeof tmp, d->name);
        PUT("\"name\":%s,", tmp);
        json_escape(tmp, sizeof tmp, d->kind);
        PUT("\"kind\":%s,\"key\":\"%s\",\"key_type\":%u,", tmp, ks, d->key_type);
        if (d->le) {
            char es[5], rs[17];
            for (int j = 0; j < 2; j++) snprintf(es + 2 * j, 3, "%02x", d->ediv[j]);
            for (int j = 0; j < 8; j++) snprintf(rs + 2 * j, 3, "%02x", d->rnd[j]);
            PUT("\"le\":%u,\"ediv\":\"%s\",\"rand\":\"%s\",", d->le, es, rs);
            wipe(es, sizeof es); wipe(rs, sizeof rs);
        }
        PUT("\"last\":%lld}", (long long)d->last);
        wipe(ks, sizeof ks);
    }
    PUT("]}\n");
#undef PUT
    return k;
}

struct bts_dev *bts_find(struct bts *s, const uint8_t addr[6])
{
    for (int i = 0; i < s->n; i++) if (!memcmp(s->d[i].addr, addr, 6)) return &s->d[i];
    return 0;
}

static void to_front(struct bts *s, int i)
{
    struct bts_dev t = s->d[i];
    memmove(&s->d[1], &s->d[0], sizeof s->d[0] * (size_t)i);
    s->d[0] = t;
    wipe(&t, sizeof t);
}

struct bts_dev *bts_remember(struct bts *s, const uint8_t addr[6], const uint8_t key[16], uint8_t key_type)
{
    struct bts_dev *d = bts_find(s, addr);
    if (!d) {
        if (s->n == BTS_MAX) { wipe(&s->d[BTS_MAX - 1], sizeof s->d[0]); s->n--; }
        d = &s->d[s->n++];
        wipe(d, sizeof *d);
        memcpy(d->addr, addr, 6);
    }
    memcpy(d->key, key, 16);
    d->key_type = key_type;
    d->le = 0;                    // Classic; the LE glue fills le / ediv / rnd after this
    to_front(s, (int)(d - s->d));
    return &s->d[0];
}

void bts_set_info(struct bts *s, const uint8_t addr[6], const char *name, const char *kind, int64_t last)
{
    struct bts_dev *d = bts_find(s, addr);
    if (!d) return;
    if (name) snprintf(d->name, sizeof d->name, "%s", name);
    if (kind) snprintf(d->kind, sizeof d->kind, "%s", kind);
    if (last) d->last = last;
}

int bts_forget(struct bts *s, const uint8_t addr[6])
{
    struct bts_dev *d = bts_find(s, addr);
    if (!d) return -1;
    int i = (int)(d - s->d);
    memmove(&s->d[i], &s->d[i + 1], sizeof s->d[0] * (size_t)(s->n - i - 1));
    s->n--;
    wipe(&s->d[s->n], sizeof s->d[0]);
    return 0;
}
