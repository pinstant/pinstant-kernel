// wifi_store.c - remembered Wi-Fi networks (system/wifi.json) and join-at-boot.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// docs/wifi-design.md: only the derived key is kept, never the passphrase:
//   {"version":1,"enabled":true,"country":"GB","last":"<ssid>","networks":[
//     {"ssid":"<ssid>","security":"wpa2","pmk":"<64 hex>"},
//     {"ssid":"<ssid>","security":"open"}]}
// On the system key (1:/system/wifi.json) when it is mounted, else on the game
// card (/pinstant/system/wifi.json). The remote tools refuse this path.
//
// Robustness: every save that changes the file first copies the previous
// good file to wifi.json.bak; a load that finds wifi.json missing, empty,
// cut short or not JSON uses the .bak instead. A save that would write the
// same bytes is skipped (a rejoin or a boot join must not rewrite the key
// every time: fewer writes, fewer chances for a power cut mid-write).
//
// Writes happen once per change, in S_UP context (normally while the
// mini-dash is open and the game paused); reads happen at boot, on a rejoin
// and when the mini-dash asks.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "wifi.h"
#ifdef WIFI_STORE_HOST
#include "wifi_store_host.h"                 // test/wifi_store_test.c: files in a temp dir
#else
#include "kernel.h"
#include "dbg.h"
#include "storage_int.h"
#include "sysdrive.h"
#include "../fatfs/ff.h"
#endif
#include "wifi_crypto.h"
#include "../lib/json.h"

#define WS_MAX 8
struct wsnet { char ssid[33]; int wpa2; char pmk[65]; };
static struct wsnet nets[WS_MAX];
static int n_nets, enabled = 1;
static char last[33], country[3];

#define WREF __attribute__((weak))
WREF int sysdrive_mounted(void);

static int on_key(void) { return sysdrive_mounted && sysdrive_mounted(); }
static const char *path(void) { return on_key() ? "1:/system/wifi.json" : "/pinstant/system/wifi.json"; }
static const char *bak_path(void) { return on_key() ? "1:/system/wifi.json.bak" : "/pinstant/system/wifi.json.bak"; }

static void slog(const char *a, const char *b)
{
    char l[80];
    snprintf(l, sizeof l, "wifi: %s%s", a, b ? b : "");
    dbg_log(l);
}

static void clear(void)
{
    memset(nets, 0, sizeof nets);                // keys stay on disk only
    n_nets = 0; enabled = 1;
    last[0] = 0; country[0] = 0;
}

static int valid_cc(const char *c)
{
    return c[0] >= 'A' && c[0] <= 'Z' && c[1] >= 'A' && c[1] <= 'Z' && !c[2];
}

static int is_hex64(const char *p)
{
    if (strlen(p) != 64) return 0;
    for (; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F'))) return 0;
    return 1;
}

// Parse a whole file into the tables. 0 ok, -1 not a wifi.json (not JSON,
// cut short, not an object): the caller tries the .bak. A good file with a
// bad entry keeps the good entries.
static int parse(const char *js, size_t n)
{
    clear();
    if (!n) return -1;
    int max = (int)(n / 2) + 32;
    json_tok_t *t = malloc(sizeof *t * (size_t)max);
    int nt = t ? json_parse(js, n, t, max) : -1;
    if (nt <= 0 || t[0].type != JSON_OBJ) { free(t); return -1; }
    json_get_str(js, t, nt, 0, "last", last, sizeof last);
    char cc[4] = "";
    if (json_get_str(js, t, nt, 0, "country", cc, sizeof cc) == 0 && valid_cc(cc)) memcpy(country, cc, 3);
    int en = json_obj_get(js, t, nt, 0, "enabled"), b = 1;
    if (en >= 0 && json_bool(js, &t[en], &b) == 0) enabled = b != 0;
    int a = json_obj_get(js, t, nt, 0, "networks");
    if (a >= 0 && t[a].type == JSON_ARR)
        for (int i = 0; i < t[a].size && n_nets < WS_MAX; i++) {
            int o = json_arr_get(t, nt, a, i);
            if (o < 0 || t[o].type != JSON_OBJ) continue;
            struct wsnet *e = &nets[n_nets];
            char sec[16] = "";
            memset(e, 0, sizeof *e);
            if (json_get_str(js, t, nt, o, "ssid", e->ssid, sizeof e->ssid) || !e->ssid[0]) continue;
            json_get_str(js, t, nt, o, "security", sec, sizeof sec);
            e->wpa2 = !strcmp(sec, "wpa2");
            if (!e->wpa2 && strcmp(sec, "open")) { memset(e, 0, sizeof *e); continue; }
            if (e->wpa2 && (json_get_str(js, t, nt, o, "pmk", e->pmk, sizeof e->pmk) || !is_hex64(e->pmk))) {
                memset(e, 0, sizeof *e);
                continue;
            }
            n_nets++;
        }
    free(t);
    return 0;
}

// The main file's bytes as we last read or wrote them. Only this code writes
// wifi.json (the remote tools refuse the path), so after the first read the
// "connected -> remember (unchanged)" path and the joins never touch the
// disk: a frame on Wi-Fi housekeeping stays short. Keyed by path (the system
// drive can change).
static char *fc, fc_path[48];
static size_t fc_n;
static void fc_set(const char *p, const char *d, size_t n)
{
    if (fc) { wc_wipe(fc, fc_n); free(fc); fc = 0; fc_n = 0; fc_path[0] = 0; }
    if (!d || strlen(p) >= sizeof fc_path) return;
    fc = malloc(n ? n : 1);
    if (!fc) return;
    memcpy(fc, d, n);
    fc_n = n;
    strcpy(fc_path, p);
}
static char *read_file(const char *p, size_t *n)
{
    int main_file = !strcmp(p, path());
    if (main_file && fc && !strcmp(fc_path, p)) {
        char *c = malloc(fc_n ? fc_n : 1);
        if (c) { memcpy(c, fc, fc_n); *n = fc_n; }
        return c;
    }
    char *d = st_read_file(p, 16 * 1024, n);
    if (main_file && d) fc_set(p, d, *n);
    return d;
}

#ifdef WIFI_STORE_HOST
void wifi_store_drop_cache(void) { fc_set("", 0, 0); }
#endif

static int load_one(const char *p)
{
    size_t n = 0;
    char *js = read_file(p, &n);
    if (!js) return -1;                          // missing (or unreadable)
    int r = parse(js, n) ? -2 : 0;               // -2: there, but not a usable wifi.json
    wc_wipe(js, n);
    free(js);
    return r;
}

// 0 loaded wifi.json, 1 loaded wifi.json.bak, -1 neither exists, -2 neither
// usable. On < 0 the tables are empty (defaults).
static int load(void)
{
    int r = load_one(path());
    if (r == 0) return 0;
    int rb = load_one(bak_path());
    if (rb == 0) {
        slog(r == -1 ? "wifi.json missing, using wifi.json.bak" : "wifi.json unreadable, using wifi.json.bak", 0);
        return 1;
    }
    clear();
    if (r == -2 || rb == -2) slog("wifi.json and wifi.json.bak unreadable", 0);
    return r == -2 || rb == -2 ? -2 : -1;
}

static int save(void)
{
    size_t cap = 320 + WS_MAX * 220;
    char *b = malloc(cap), e[80];             // e: json_escape adds the quotes
    if (!b) return -1;
    size_t k = 0;
    json_escape(e, sizeof e, last);
    k += (size_t)snprintf(b + k, cap - k, "{\"version\":1,\"enabled\":%s,", enabled ? "true" : "false");
    if (country[0]) k += (size_t)snprintf(b + k, cap - k, "\"country\":\"%s\",", country);
    k += (size_t)snprintf(b + k, cap - k, "\"last\":%s,\"networks\":[", e);
    for (int i = 0; i < n_nets; i++) {
        json_escape(e, sizeof e, nets[i].ssid);
        if (nets[i].wpa2)
            k += (size_t)snprintf(b + k, cap - k, "%s\n {\"ssid\":%s,\"security\":\"wpa2\",\"pmk\":\"%s\"}", i ? "," : "", e, nets[i].pmk);
        else
            k += (size_t)snprintf(b + k, cap - k, "%s\n {\"ssid\":%s,\"security\":\"open\"}", i ? "," : "", e);
    }
    k += (size_t)snprintf(b + k, cap - k, "]}\n");
    // The file as it is now: unchanged -> no write; a good one -> the .bak.
    size_t on = 0;
    char *old = read_file(path(), &on);
    int r = 0;
    if (old && on == k && !memcmp(old, b, k)) r = 1;            // nothing to do
    else {
        if (!on_key()) f_mkdir("/pinstant/system");
        else f_mkdir("1:/system");
        if (old) {
            struct wsnet *sv = malloc(sizeof nets);              // parse() clobbers the tables
            if (sv) {
                memcpy(sv, nets, sizeof nets);
                int sn = n_nets, se = enabled;
                char sl[33], sc[3];
                memcpy(sl, last, sizeof sl); memcpy(sc, country, sizeof sc);
                int good = parse(old, on) == 0;
                memcpy(nets, sv, sizeof nets); n_nets = sn; enabled = se;
                memcpy(last, sl, sizeof sl); memcpy(country, sc, sizeof sc);
                if (good) st_write_atomic(bak_path(), old, on);
                wc_wipe(sv, sizeof nets);
            }
            free(sv);
        }
        r = st_write_atomic(path(), b, k);
        if (r == 0) fc_set(path(), b, k);
        else fc_set("", 0, 0);                                  // unknown state: read it next time
    }
    if (old) { wc_wipe(old, on); free(old); }
    wc_wipe(b, k);
    free(b);
    return r;                                    // 0 written, 1 unchanged, else FatFs error
}

static void saved(const char *what, uint64_t t, int r)
{
    char b[48];
    if (r == 1) snprintf(b, sizeof b, " (unchanged)");
    else if (r) snprintf(b, sizeof b, " (save failed %d)", r);
    else snprintf(b, sizeof b, " (saved in %u ms)", (unsigned)((read_cntpct() - t) * 1000 / read_cntfrq()));
    slog(what, b);
}

// Joined successfully: remember it (most recent first) and make it "last".
void wifi_store_remember(const char *ssid, int wpa2, const uint8_t pmk[32])
{
    if (!ssid || !ssid[0]) return;
    load();
    struct wsnet e;
    memset(&e, 0, sizeof e);
    snprintf(e.ssid, sizeof e.ssid, "%s", ssid);
    e.wpa2 = wpa2;
    if (wpa2) for (int i = 0; i < 32; i++) snprintf(e.pmk + 2 * i, 3, "%02x", pmk[i]);
    int j = 0;
    while (j < n_nets && strcmp(nets[j].ssid, ssid)) j++;
    if (j == n_nets && n_nets == WS_MAX) j = WS_MAX - 1;   // drop the oldest
    if (j == n_nets) n_nets++;
    memmove(&nets[1], &nets[0], sizeof nets[0] * (size_t)j);
    nets[0] = e;
    snprintf(last, sizeof last, "%s", ssid);
    uint64_t t = read_cntpct();
    saved("remembered", t, save());
    memset(&e, 0, sizeof e);
    clear();
}

// Forget one network (the mini-dash's "Forget"); clears "last" if it was it.
// 0 forgotten, -1 not remembered.
int wifi_store_forget(const char *ssid)
{
    load();
    int r = -1;
    for (int i = 0; i < n_nets; i++)
        if (!strcmp(nets[i].ssid, ssid)) {
            memmove(&nets[i], &nets[i + 1], sizeof nets[0] * (size_t)(n_nets - i - 1));
            n_nets--;
            memset(&nets[n_nets], 0, sizeof nets[0]);
            if (!strcmp(last, ssid)) last[0] = 0;
            saved("forgot a network", read_cntpct(), save());
            r = 0;
            break;
        }
    clear();
    return r;
}

int wifi_store_known(const char *ssid)
{
    load();
    int k = 0;
    for (int i = 0; i < n_nets; i++) if (!strcmp(nets[i].ssid, ssid)) k = 1;
    clear();
    return k;
}

// The remembered SSIDs (no keys), most recent first: how many.
int wifi_store_names(char out[][33], int max)
{
    load();
    int n = 0;
    for (int i = 0; i < n_nets && n < max; i++) memcpy(out[n++], nets[i].ssid, 33);
    clear();
    return n;
}

// Join with the stored key: 0 started, -1 not remembered, -2 wifi_join refused.
int wifi_store_join(const char *ssid)
{
    load();
    int r = -1;
    for (int i = 0; i < n_nets; i++)
        if (!strcmp(nets[i].ssid, ssid)) {
            r = wifi_join(nets[i].ssid, nets[i].wpa2 ? nets[i].pmk : "") ? -2 : 0;
            break;
        }
    clear();
    return r;
}

// Settings kept with the networks.
static void set_and_save(const char *what, void (*f)(const void *), const void *arg)
{
    load();
    f(arg);
    saved(what, read_cntpct(), save());
    clear();
}
// The saved country ("" when wifi.json has none): 0 and out set, -1 none.
int wifi_store_get_country(char out[3])
{
    load();
    int r = country[0] ? 0 : -1;
    if (!r) memcpy(out, country, 3);
    clear();
    return r;
}

static void put_cc(const void *a) { memcpy(country, a, 3); }
static void put_en(const void *a) { enabled = *(const int *)a; }

int wifi_store_set_country(const char *cc)
{
    if (!cc || !valid_cc(cc)) return -1;
    set_and_save("country saved", put_cc, cc);
    return 0;
}

void wifi_store_set_enabled(int on)
{
    on = on != 0;
    set_and_save(on ? "Wi-Fi on, saved" : "Wi-Fi off, saved", put_en, &on);
}

int wifi_store_enabled(void)
{
    load();
    int e = enabled;
    clear();
    return e;
}

// The driver is up: apply the saved country, then join the last network
// (wifi.c keeps retrying with backoff until it connects).
void wifi_store_autojoin(void)
{
    int r = load();
    if (country[0] && wifi_set_country(country) == 0) slog("country ", country);
    if (r < 0 || !last[0]) { slog(r == -2 ? "no usable wifi.json" : "no remembered network", 0); clear(); return; }
    int k = 0;
    for (int i = 0; i < n_nets; i++) if (!strcmp(nets[i].ssid, last)) k = 1;
    if (k) { slog("joining remembered ", last); wifi_rejoin_start(last); }
    else slog("last network not in the list", 0);
    clear();
}
