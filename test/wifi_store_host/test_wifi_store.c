// test_wifi_store.c - host tests for src/kernel/wifi_store.c (system/wifi.json):
// missing, empty, cut-short and non-JSON files, the .bak fallback, skipped
// identical saves, country / enabled, forget, stored-key joins.
// GPL-2.0-or-later. Agent G. From the repo root:
//   sh test/wifi_store_host/run.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "wifi_store_host.h"
#include "../../src/kernel/wifi.h"

static char dir[256];
static int fails, writes, reads;
void wifi_store_drop_cache(void);       // wifi_store.c (WIFI_STORE_HOST): a "reboot" / files changed behind it
static char logbuf[8192];
static int key_logged;

// ---- the kernel, faked --------------------------------------------------------
uint64_t read_cntpct(void) { return 0; }
uint64_t read_cntfrq(void) { return 1000; }
void dbg_log(const char *s)
{
    if (strstr(s, "0102030405")) key_logged = 1;
    strncat(logbuf, s, sizeof logbuf - strlen(logbuf) - 2);
    strcat(logbuf, "\n");
}
int sysdrive_mounted(void) { return 1; }
int f_mkdir(const char *p) { (void)p; return 0; }

static void host_path(const char *p, char *out, size_t n)
{
    const char *b = strrchr(p, '/');
    snprintf(out, n, "%s/%s", dir, b ? b + 1 : p);
}

void *st_read_file(const char *path, size_t max, size_t *n)
{
    char hp[512]; host_path(path, hp, sizeof hp);
    reads++;
    FILE *f = fopen(hp, "rb");
    if (!f) return 0;
    char *b = malloc(max + 1);
    size_t got = fread(b, 1, max + 1, f);
    fclose(f);
    if (got > max) { free(b); return 0; }
    b[got] = 0;
    if (n) *n = got;
    return b;
}

int st_write_atomic(const char *path, const void *data, size_t n)
{
    char hp[512]; host_path(path, hp, sizeof hp);
    FILE *f = fopen(hp, "wb");
    if (!f) return 5;
    fwrite(data, 1, n, f);
    fclose(f);
    writes++;
    return 0;
}

static char joined_ssid[40], joined_pass[80], cc_set[4], rejoin_ssid[40];
static int joins;
int wifi_join(const char *ssid, const char *pass)
{
    snprintf(joined_ssid, sizeof joined_ssid, "%s", ssid);
    snprintf(joined_pass, sizeof joined_pass, "%s", pass ? pass : "(null)");
    joins++;
    return 0;
}
int wifi_set_country(const char *cc) { snprintf(cc_set, sizeof cc_set, "%s", cc); return 0; }
void wifi_rejoin_start(const char *ssid) { snprintf(rejoin_ssid, sizeof rejoin_ssid, "%s", ssid); }

// ---- helpers --------------------------------------------------------------------------
static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { fails++; printf("---- log:\n%s----\n", logbuf); }
}

static void reset(void)
{
    char p[512];
    snprintf(p, sizeof p, "%s/wifi.json", dir); unlink(p);
    snprintf(p, sizeof p, "%s/wifi.json.bak", dir); unlink(p);
    logbuf[0] = 0; joined_ssid[0] = joined_pass[0] = cc_set[0] = rejoin_ssid[0] = 0;
    writes = joins = 0;
    wifi_store_drop_cache();
}

static void put(const char *name, const char *text, long n)
{
    char p[512]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "wb");
    fwrite(text, 1, n < 0 ? strlen(text) : (size_t)n, f);
    fclose(f);
    wifi_store_drop_cache();
}

static char *get(const char *name)
{
    static char b[8192];
    char p[512]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return b;
}

static int logged(const char *s) { return strstr(logbuf, s) != 0; }
static void boot(void) { logbuf[0] = 0; rejoin_ssid[0] = 0; cc_set[0] = 0; wifi_store_drop_cache(); wifi_store_autojoin(); }

static const uint8_t PMK1[32] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                  17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32 };
#define PMK1_HEX "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"

int main(int argc, char **argv)
{
    snprintf(dir, sizeof dir, "%s", argc > 1 ? argv[1] : "/tmp");

    reset();
    boot();
    check(logged("no remembered network") && !rejoin_ssid[0], "no file: nothing to join");

    reset();
    wifi_store_remember("Home", 1, PMK1);
    char *m = get("wifi.json");
    check(m && strstr(m, PMK1_HEX) && strstr(m, "\"last\":\"Home\"") && strstr(m, "\"enabled\":true"), "remember writes wifi.json");
    check(!get("wifi.json.bak"), "first save: no .bak yet");
    boot();
    check(!strcmp(rejoin_ssid, "Home"), "boot joins the remembered network");

    int w0 = writes;
    logbuf[0] = 0;
    wifi_store_remember("Home", 1, PMK1);
    check(writes == w0 && logged("(unchanged)"), "same network again: no write");

    wifi_store_remember("Cafe", 0, 0);
    m = get("wifi.json");
    check(m && strstr(m, "\"last\":\"Cafe\"") && strstr(m, "\"security\":\"open\""), "second network saved");
    char *b = get("wifi.json.bak");
    check(b && strstr(b, "\"last\":\"Home\"") && !strstr(b, "Cafe"), ".bak holds the previous file");

    // cut short (power cut mid-write), empty, not JSON, missing: the .bak is used
    char full[4096]; snprintf(full, sizeof full, "%s", get("wifi.json"));
    put("wifi.json", full, (long)strlen(full) / 2);
    boot();
    check(!strcmp(rejoin_ssid, "Home") && logged("unreadable, using wifi.json.bak"), "cut-short wifi.json: .bak used");
    put("wifi.json", "", 0);
    boot();
    check(!strcmp(rejoin_ssid, "Home"), "empty wifi.json: .bak used");
    put("wifi.json", "\x00\x00\x00garbage", 10);
    boot();
    check(!strcmp(rejoin_ssid, "Home"), "binary garbage: .bak used");
    put("wifi.json", "[1,2,3]", -1);
    boot();
    check(!strcmp(rejoin_ssid, "Home"), "JSON but not an object: .bak used");
    { char p[512]; snprintf(p, sizeof p, "%s/wifi.json", dir); unlink(p); }
    boot();
    check(!strcmp(rejoin_ssid, "Home") && logged("missing, using wifi.json.bak"), "missing wifi.json: .bak used");

    // a save after a bad wifi.json keeps the good .bak
    put("wifi.json", full, (long)strlen(full) / 2);
    char bak_before[4096]; snprintf(bak_before, sizeof bak_before, "%s", get("wifi.json.bak"));
    wifi_store_remember("Cafe", 0, 0);
    check(!strcmp(get("wifi.json.bak"), bak_before), "bad wifi.json is not copied over the .bak");
    m = get("wifi.json");
    check(m && strstr(m, "Cafe") && strstr(m, "Home"), "rewritten from the .bak's networks + the new one");

    // both unusable
    put("wifi.json", "{\"version\":1,", -1);
    put("wifi.json.bak", "nope", -1);
    boot();
    check(!rejoin_ssid[0] && logged("no usable wifi.json"), "both bad: no join, says so");

    // the old format (before country / enabled) still loads
    reset();
    put("wifi.json", "{\"version\":1,\"last\":\"Home\",\"networks\":[\n {\"ssid\":\"Home\",\"security\":\"wpa2\",\"pmk\":\"" PMK1_HEX "\"}]}\n", -1);
    boot();
    check(!strcmp(rejoin_ssid, "Home") && !cc_set[0], "old format loads, no country applied");
    check(wifi_store_enabled() == 1, "old format: enabled");

    // stored-key joins
    check(wifi_store_join("Home") == 0 && !strcmp(joined_ssid, "Home") && !strcmp(joined_pass, PMK1_HEX), "join with the stored PMK");
    check(wifi_store_join("Nope") == -1, "unknown network: -1");

    // bad entries are dropped, good ones kept
    put("wifi.json", "{\"version\":1,\"last\":\"B\",\"networks\":["
        "{\"ssid\":\"A\",\"security\":\"wpa2\",\"pmk\":\"abc\"},"
        "{\"ssid\":\"Z\",\"security\":\"wpa2\",\"pmk\":\"zz02030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20\"},"
        "{\"ssid\":\"W\",\"security\":\"wep\"},"
        "{\"ssid\":\"B\",\"security\":\"open\"}]}", -1);
    check(!wifi_store_known("A") && !wifi_store_known("Z") && !wifi_store_known("W") && wifi_store_known("B"), "bad entries dropped, good kept");

    // country + enabled
    reset();
    wifi_store_remember("Home", 1, PMK1);
    check(wifi_store_set_country("gb") == -1 && wifi_store_set_country("G") == -1, "bad country refused");
    check(wifi_store_set_country("GB") == 0 && strstr(get("wifi.json"), "\"country\":\"GB\""), "country saved");
    boot();
    check(!strcmp(cc_set, "GB") && !strcmp(rejoin_ssid, "Home"), "boot applies the country, then joins");
    wifi_store_set_enabled(0);
    check(wifi_store_enabled() == 0 && strstr(get("wifi.json"), "\"enabled\":false"), "Wi-Fi off saved");
    wifi_store_remember("Home2", 1, PMK1);
    check(wifi_store_enabled() == 0 && strstr(get("wifi.json"), "\"country\":\"GB\""), "remember keeps off + country");
    wifi_store_set_enabled(1);
    check(wifi_store_enabled() == 1, "Wi-Fi on saved");

    // forget
    check(wifi_store_forget("Home2") == 0 && !wifi_store_known("Home2") && wifi_store_known("Home"), "forget one");
    m = get("wifi.json");
    check(m && strstr(m, "\"last\":\"\""), "forgetting the last network clears last");
    check(wifi_store_forget("Home2") == -1, "forget unknown: -1");
    boot();
    check(!rejoin_ssid[0], "no last: no boot join");

    // awkward SSIDs round-trip
    reset();
    const char *odd = "Al's \"Net\" \\ 5G";
    wifi_store_remember(odd, 0, 0);
    boot();
    check(!strcmp(rejoin_ssid, odd), "quotes and backslashes round-trip");

    // eight at most, oldest dropped
    reset();
    char nm[16];
    for (int i = 0; i < 10; i++) { snprintf(nm, sizeof nm, "N%d", i); wifi_store_remember(nm, 0, 0); }
    check(!wifi_store_known("N0") && !wifi_store_known("N1") && wifi_store_known("N2") && wifi_store_known("N9"), "eight kept, oldest dropped");

    // the in-memory copy: after one read, remember-unchanged and joins read nothing
    reset();
    wifi_store_remember("Home", 1, PMK1);
    boot();
    int r0 = reads, w1 = writes;
    wifi_store_remember("Home", 1, PMK1);
    wifi_store_join("Home");
    check(reads == r0 && writes == w1, "cached: remember (unchanged) and join without disk reads");
    wifi_store_remember("Cafe", 0, 0);
    m = get("wifi.json");
    check(writes == w1 + 2 && m && strstr(m, "Cafe") && reads == r0, "cached: a change is written (file + .bak), no reads");
    boot();
    check(!strcmp(rejoin_ssid, "Cafe"), "cached: what was written is what the next boot reads");

    // secrets never in the log
    check(!key_logged, "no key in any log line");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
