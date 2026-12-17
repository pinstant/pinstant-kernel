// sysui_test.c - host harness for the mini-dash (src/kernel/sysui*.c): drives
// the pages with fake Wi-Fi state and key presses and writes the panel over a
// stand-in game frame as PPMs, so the layout can be checked without a Pi.
// Build + run (from the repo root): sh test/sysui/run.sh
// Writes build/sysui_*.ppm. Exit code 0 = all checks passed.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/kernel/sysui.h"
#include "../src/kernel/engset.h"
#include "../src/kernel/inputdev.h"
#include "../src/kernel/bt_manage.h"
#include "../src/kernel/wifi.h"
#include "../src/kernel/kbd.h"
#include "../src/kernel/media.h"
#include "../src/kernel/guest.h"
#include "../src/kernel/context_tab.h"
#include "../src/kernel/sysui_glass.h"
#include "../src/kernel/sysui_int.h"
static struct pin_context_tab fake_context;
static int fake_context_present;
static uint32_t context_selected,context_target;
const struct pin_context_tab *context_tab_visible(void){return fake_context_present?&fake_context:0;}
int context_tab_select(uint32_t id){
 if(!fake_context_present)return 0;
 for(unsigned n=0;n<fake_context.count;n++){
  const struct pin_context_row*r=&fake_context.rows[n];
  if(r->id==id && (r->type==PIN_CONTEXT_ACTION||r->type==PIN_CONTEXT_TOGGLE) && !(r->flags&PIN_CONTEXT_ROW_F_DISABLED)){
   context_selected=id;context_target=r->type==PIN_CONTEXT_TOGGLE?!(r->flags&PIN_CONTEXT_ROW_F_ON):1;return 1;
  }
 }
 return 0;
}

int context_tab_select_choice(uint32_t id,uint32_t index){
 if(!fake_context_present)return 0;
 for(unsigned n=0;n<fake_context.count;n++){const struct pin_context_row*r=&fake_context.rows[n];if(r->id==id&&r->type==PIN_CONTEXT_CHOICE&&!(r->flags&PIN_CONTEXT_ROW_F_DISABLED)&&index<pin_context_choice_count(r->value)){context_selected=id;context_target=index;return 1;}}
 return 0;
}
static int bt_scans,bt_actions,f_pair_prompt;
static struct bt_device_info fake_bt[8];static int fake_bt_n=2;
int bt_devices(struct bt_device_info *out,int max){int n=max<fake_bt_n?max:fake_bt_n;memcpy(out,fake_bt,(size_t)n*sizeof *out);return n;}
static int f_scanning,f_scan_live;   // f_scan_live: a started scan runs until the test ends it
int bt_devices_scan(void){bt_scans++;if(f_scan_live)f_scanning=1;return 0;}
int bt_devices_scanning(void){return f_scanning;}
static uint8_t bt_action_addr[6];
int bt_device_action(const uint8_t addr[6],int action){memcpy(bt_action_addr,addr,6);bt_actions=action;return 0;}
uint32_t bt_devices_notice(char *out,int max){if(max)out[0]=0;return 0;}
int bt_pair_prompt(char *out,int max){if(max)snprintf(out,(size_t)max,"%s",f_pair_prompt?"Type 123456 on the Bluetooth device":"");return f_pair_prompt;}
int usbhid_device_active(uint32_t id,int on){return inputdev_enable(id,on);}
int vinput_device_disconnect(uint32_t id){inputdev_disconnect(id);return 0;}

unsigned int host_keys;
static int fake_micro_n;
static int fake_tabs;
static int tab_micro_list(struct guest_micro_info *out, int max);
int guest_micro_list(struct guest_micro_info *out, int max)
{
    if (fake_tabs) return tab_micro_list(out, max);
    int n = fake_micro_n < max ? fake_micro_n : max;
    for (int k = 0; k < n; k++) {
        memset(&out[k], 0, sizeof out[k]);
        snprintf(out[k].id, sizeof out[k].id, "app.micro.%d", k);
        snprintf(out[k].title, sizeof out[k].title, k ? "Timer %d" : "DLNA Music", k);
        if (!k) { out[k].badge = 1; strcpy(out[k].badge_text, "Playing"); }
    }
    return n;
}
// fake_tabs: apps with their own mini-dash tabs (docs/minidash-tabs.md); 2 = those removed
static int tab_micro_list(struct guest_micro_info *out, int max)
{
    static const struct { const char *id, *title, *tab, *tab_title, *icon; int compact, hide; } a[] = {
        { "app.jellyfin", "Jellyfin Music", "media", "Films", "play", 1, 1 },
        { "app.timer", "Timer", "", "", "", 0, 0 },
        { "app.social", "Social", "social", "", "users", 1, 1 },
        { "app.dlna", "DLNA Music", "media", "", "", 1, 1 },
    };
    int n = 0;
    for (int k = 0; k < 4 && n < max; k++) {
        if (fake_tabs == 2 && a[k].tab[0]) continue;          // the tab apps were removed
        struct guest_micro_info *m = &out[n++];
        memset(m, 0, sizeof *m);
        strcpy(m->id, a[k].id); strcpy(m->title, a[k].title); strcpy(m->tab_id, a[k].tab);
        strcpy(m->tab_title, a[k].tab_title); strcpy(m->tab_icon, a[k].icon);
        m->tab_compact = a[k].compact; m->hide_from_apps = a[k].hide;
    }
    return n;
}

// ---- fake wifi.h --------------------------------------------------------------
static int f_state = WIFI_READY, f_busy, f_n, f_join_calls;
static char f_joined[33], f_cc[3] = "XX", f_last_pass[80];
static const struct wifi_bss f_nets[] = {
    { "Johnston Home", {0}, -48, 36, WIFI_SEC_WPA2 },
    { "Johnston Home 2.4", {0}, -61, 6, WIFI_SEC_WPA2_WPA3 },
    { "Cafe Guest", {0}, -70, 11, WIFI_SEC_OPEN },
    { "BT-7H2K9Q", {0}, -77, 1, WIFI_SEC_WPA2 },
    { "Old Router", {0}, -83, 6, WIFI_SEC_WEP },
    { "A very long network name, 32 ch", {0}, -88, 44, WIFI_SEC_WPA3 },
};
static int f_enabled = 1, f_auth_failed, f_store_joins, f_forgot;
static char f_rejoin[33], f_saved[2][33], f_store_cc[3];
static int f_nsaved;
void wifi_status(struct wifi_status *o)
{
    memset(o, 0, sizeof *o);
    o->state = f_enabled ? f_state : WIFI_OFF;
    strcpy(o->ssid, f_joined);
    o->auth_failed = (uint8_t)f_auth_failed;
    if (f_state == WIFI_ERROR) strcpy(o->error, "firmware didn't start (F2 timeout)");
}
int  wifi_enabled(void) { return f_enabled; }
void wifi_set_enabled(int on) { f_enabled = on; }
const char *wifi_rejoining(void) { return f_rejoin; }
int  wifi_store_names(char out[][33], int max)
{
    int n = 0;
    for (int i = 0; i < f_nsaved && n < max; i++) memcpy(out[n++], f_saved[i], 33);
    return n;
}
int  wifi_store_join(const char *ssid)
{
    f_store_joins++;
    strcpy(f_joined, ssid);
    f_state = WIFI_CONNECTING;
    return 0;
}
int  wifi_store_forget(const char *ssid)
{
    for (int i = 0; i < f_nsaved; i++)
        if (!strcmp(f_saved[i], ssid)) { f_forgot++; memmove(f_saved[i], f_saved[i + 1], 33 * (size_t)(f_nsaved - i - 1)); f_nsaved--; return 0; }
    return -1;
}
int  wifi_store_set_country(const char *cc) { memcpy(f_store_cc, cc, 2); return 0; }
const char *wifi_state_name(int s)
{
    static const char *n[] = { "off", "no hardware", "no firmware", "starting", "ready",
                               "scanning", "connecting", "connected", "error" };
    return s >= 0 && s <= WIFI_ERROR ? n[s] : "?";
}
int  wifi_scan_start(void) { if (f_state < WIFI_READY) return -1; f_busy = 1; return 0; }
int  wifi_scan_busy(void) { return f_busy; }
int  wifi_scan_count(void) { return f_n; }
int  wifi_scan_get(int i, struct wifi_bss *o) { if (i < 0 || i >= f_n) return -1; *o = f_nets[i]; return 0; }
int  wifi_join(const char *ssid, const char *pass)
{
    f_join_calls++;
    strcpy(f_last_pass, pass);
    strcpy(f_joined, ssid);
    f_state = WIFI_CONNECTING;
    return 0;
}
void wifi_leave(void) { }
const char *wifi_joined_ssid(void) { return f_state == WIFI_CONNECTED ? f_joined : ""; }
const char *wifi_country(void) { return f_cc; }
int  wifi_set_country(const char *cc) { memcpy(f_cc, cc, 2); return 0; }

// Fake system status for the Home page (src/kernel/sysui_sys.c on the Pi).
static struct sysui_sys f_sys = {
    .card = SYSUI_CARD_READY, .card_name = "", .card_size = 8053063680ull, .card_free = 6203551232ull,
    .sys_ok = 1, .sys_size = 3911188480ull, .sys_free = 3858759680ull,
    .net = SYSUI_NET_ETHERNET, .ip = "192.168.0.10",
    .n_acct = 2, .acct = { { "Pinstant Store", "mad ninja" }, { "Homebrew Hub", "player one" } },
    .utc_min = 29941611,                                  // 2026-12-05 18:51 UTC
};
void sysui_sys_info(struct sysui_sys *o) { *o = f_sys; }
#include "../src/kernel/guest.h"

static int f_pad_style = SYSUI_PAD_XBOX;
int sysui_pad_style(void) { return f_pad_style; }
// A Switch pad on its default Nintendo layout: confirm is the right-hand A.
int sysui_pad_swapped(void) { return f_pad_style == SYSUI_PAD_NINTENDO; }
static int f_input_pad = 1;                   // 1 = a pad was used last, 0 = a keyboard
int sysui_input_pad(void) { return f_input_pad; }
static int f_theme = -1;                       // -1 none (default), else GUEST_THEME_DARK / _LIGHT
static uint32_t f_accent = GUEST_ACCENT_DEFAULT;
int sysui_theme_info(struct guest_theme *t)
{
    if (f_theme < 0) return -1;
    guest_theme_derive((uint32_t)f_theme, f_accent, t);
    return 0;
}

// ---- harness ------------------------------------------------------------------------
#define SW 1920
#define SH 1080
#define SU_PW_TEST 640
static long t = 1000;
static int fails;

static const unsigned char none[8];
// One press + release; hid = the keyboard report while pressed (the kernel
// always passes kbd_report(), so the test does too).
static void step(unsigned keys, const unsigned char *hid)
{
    sysui_frame(t, keys, hid ? hid : none); t += 16;
    sysui_frame(t, 0, none); t += 16;                // release
}
static void press(unsigned k) { step(k, 0); }
// A on the focused Quit game row, then Quit game on its question (Cancel is first).
static int quit_game(void)
{
    int a = sysui_frame(t, K_USE, none); t += 16;
    if (a != SYSUI_ACT_NONE) return a;
    sysui_frame(t, 0, none); t += 16;
    step(K_DOWN, 0);
    a = sysui_frame(t, K_USE, none); t += 16;
    return a;
}
static void type(const char *s)
{
    for (; *s; s++) {
        unsigned char r[8] = { 0 };
        char c = *s;
        if (c >= 'a' && c <= 'z') r[2] = (unsigned char)(0x04 + c - 'a');
        else if (c >= 'A' && c <= 'Z') { r[0] = 0x02; r[2] = (unsigned char)(0x04 + c - 'A'); }
        else if (c >= '1' && c <= '9') r[2] = (unsigned char)(0x1E + c - '1');
        else if (c == '0') r[2] = 0x27;
        else if (c == ' ') r[2] = 0x2C;
        else if (c == '!') { r[0] = 0x02; r[2] = 0x1E; }
        else if (c == '\n') r[2] = 0x28;
        unsigned keys = (c == 'e' || c == 'E' || c == '\n') ? K_USE : c == ' ' ? K_FIRE : 0;   // as kbd.c does
        step(keys, r);
    }
}

// The stand-in game frame: a dim checkerboard, or (glass tests) a vivid one.
static int vivid;
static uint32_t frame_px(int i, int j)
{
    int chk = ((i / 60) ^ (j / 60)) & 1;
    if (vivid) return chk ? 0xF0C020u : (uint32_t)(0x2040 + (i * 200 / SW)) << 0 | (uint32_t)(j * 255 / SH) << 16;
    return (uint32_t)(chk ? 40 : 20) << 16 | (uint32_t)(60 + j * 60 / SH) << 8 | (uint32_t)(90 + i * 60 / SW);
}
#ifdef MDG_PARITY
// pgl mini (src/kernel/mdg.c): every shot drawn again through the GPU path
// (test/mdg/mdg_soft.c) must match the CPU's (blend rounding aside: 6 steps); a
// mismatch writes build/sysui_<name>_gpu.ppm.
#include "mdg.h"
void su_dirty(void);
static int parity_shots, parity_fail;
static void write_panel(const char *name, const uint32_t *px, int w, int h, int pitch);
static void parity(const char *name)
{
    static uint32_t cpu_px[SU_PW_TEST * SH];
    static int inited;
    if (!inited) { mdg_init(); inited = 1; }
    if (!sysui_active()) return;
    int x, y, w, h, p, d;
    mdg_set_enabled(0); su_dirty();
    const uint32_t *c = sysui_panel(SW, SH, &x, &y, &w, &h, &p, &d);
    for (int j = 0; j < h; j++) memcpy(cpu_px + j * w, c + j * (p / 4), (size_t)w * 4);
    mdg_set_enabled(1); su_dirty();
    const uint32_t *g = sysui_panel(SW, SH, &x, &y, &w, &h, &p, &d);
    uint32_t us; unsigned fr;
    int mode = sysui_panel_mode(&us, &fr);
    int over = 0, maxd = 0;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint32_t a = cpu_px[j * w + i], b = g[j * (p / 4) + i];
            int dd = 0;
            for (int k = 0; k < 24; k += 8) { int e = abs((int)(a >> k & 255) - (int)(b >> k & 255)); if (e > dd) dd = e; }
            if (dd > maxd) maxd = dd;
            if (dd > 6) over++;   // the CPU blends with >> 8: up to ~1 per layer, the pad glyphs stack a few
        }
    parity_shots++;
    if (mode != MDG_OK || over) {
        parity_fail++;
        printf("FAIL: GPU parity %s: mode %s, %d pixels off (max %d)\n", name, mdg_status_name(mode), over, maxd);
        char n2[100]; snprintf(n2, sizeof n2, "%s_gpu", name);
        write_panel(n2, g, w, h, p);
    }
    mdg_set_enabled(0); su_dirty();                   // the shot itself: the CPU's
}
static void write_panel(const char *name, const uint32_t *px, int w, int h, int pitch)
{
    char path[128];
    snprintf(path, sizeof path, "build/sysui_%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) { uint32_t c = px[j * (pitch / 4) + i]; unsigned char o[3] = { c >> 16, c >> 8, c }; fwrite(o, 1, 3, f); }
    fclose(f);
}
#else
static void parity(const char *name) { (void)name; }
#endif
static void shot(const char *name)
{
    int x, y, w, h, p, d;
    parity(name);
    const uint32_t *px = sysui_panel(SW, SH, &x, &y, &w, &h, &p, &d);
    static unsigned char img[SW * SH * 3];
    for (int j = 0; j < SH; j++)                         // stand-in game frame
        for (int i = 0; i < SW; i++) {
            unsigned char *o = img + (j * SW + i) * 3;
            uint32_t c = frame_px(i, j);
            o[0] = (unsigned char)(c >> 16); o[1] = (unsigned char)(c >> 8); o[2] = (unsigned char)c;
        }
    if (sysui_active())
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                uint32_t c = px[j * (p / 4) + i];
                unsigned char *o = img + ((y + j) * SW + x + i) * 3;
                o[0] = (unsigned char)(c >> 16); o[1] = (unsigned char)(c >> 8); o[2] = (unsigned char)c;
            }
    char path[128];
    snprintf(path, sizeof path, "build/sysui_%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); fails++; return; }
    fprintf(f, "P6\n%d %d\n255\n", SW, SH);
    fwrite(img, 1, sizeof img, f);
    fclose(f);
    printf("  wrote %s\n", path);
}

#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

// Read the same player pixels as the host screenshot. The volume cell
// begins after Previous and ends at the wider, central play button.
static void check_level(int filled, int editing)
{
    int x, y, w, h, pitch, dirty;
    const uint32_t *px = sysui_panel(SW, SH, &x, &y, &w, &h, &pitch, &dirty);
    int side = (w - 2 * SU_MX - 24) / 5, top = h - 76 - 58;
    int col = SU_MX + side + 18, count = 0, marker = 0;
    for (int row = 0; row < 58; row++) {
        const uint32_t *p = px + (top + row) * (pitch / 4) + col;
        if (*p == SU_RASP_CORE) count++;
        if (*p == 0xFFFFFF) {
            marker++;
            CHECK(row == (filled ? 58 - filled : 57), "white bar follows the level including both endpoints");
        }
        if (editing) CHECK(p[side / 2 - 18] == *p, "speaker hidden while editing");
    }
    CHECK(count == filled - (editing && filled ? 1 : 0) - (editing && filled == 58 ? 1 : 0), "bottom-up accent fill");
    CHECK(marker == editing, "exactly one white row in edit mode");
    CHECK(px[(top + 22) * (pitch / 4) + w / 2 + 30] == (editing ? SU_RASP_CORE : su_mix(SU_RASP_CORE, SU_WHITE, 144)), "playback keeps the centre button accented under focus");
}

int main(void)
{
    struct su_list edge = {0};
    int row = 1;
    CHECK(su_list_input(&edge, SU_OK, &row, 1, 2, 4) && edge.active, "enter middle list");
    CHECK(su_list_input(&edge, SU_UP, &row, 1, 2, 4) && !edge.active && !row, "exit to control above");
    row = 2; edge.active = 1;
    CHECK(su_list_input(&edge, SU_DOWN, &row, 1, 2, 4) && !edge.active && row == 3, "exit below on same press");
    row = 1; edge.active = 1;
    CHECK(su_list_input(&edge, SU_LEFT, &row, 1, 2, 4) && !edge.active && row == 1, "Left releases in place");
    edge.active = 1;
    CHECK(su_list_input(&edge, SU_RIGHT, &row, 1, 2, 4) && !edge.active && row == 1, "Right releases in place");
    sysui_open(SYSUI_PAGE_GAME, "Pair", SYSUI_CAN_QUIT | SYSUI_DUO);
    press(0);
    shot("duo_side");
    press(K_USE);
    CHECK(sysui_active() && (su_caps() & SYSUI_DUO_STACKED), "Duo switches to stacked in place");
    shot("duo_stacked");
    press(K_USE);
    CHECK(sysui_active() && !(su_caps() & SYSUI_DUO_STACKED), "Duo switches back to side by side");
    sysui_close();
    sysui_open(SYSUI_PAGE_GAME, "Pair", SYSUI_CAN_QUIT | SYSUI_DUO | SYSUI_DUO_STACKED);
    press(0);
    press(K_USE);
    CHECK(!(su_caps() & SYSUI_DUO_STACKED), "Duo reads the current layout when reopened");
    sysui_close();
    // Home over a game, with quit + suspend.
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND);
    press(0);
    shot("home");                                         // Game tab: Quit game (no Resume or Suspend row)
    press(K_TAB_NEXT);
    shot("tab_apps");
    press(K_TAB_NEXT);
    shot("tab_status");                                   // Wi-Fi row first, then the status rows
    press(K_USE);
    CHECK(f_busy, "entering Wi-Fi starts a scan");
    shot("wifi_scanning");
    f_busy = 0; f_n = 6;
    press(0);
    shot("wifi_list");
    press(K_DOWN); press(K_DOWN); press(K_DOWN);          // Country, Scan, -> first network
    shot("wifi_list"); press(K_USE); press(K_UP);   // first network -> Scan
    press(K_DOWN); press(K_USE); press(K_ESC);      // a button follows this list, so first Confirm enters
    CHECK(sysui_active() && !f_join_calls, "network activation and Back do not join");
    press(K_USE);
    press(K_USE);                                         // WPA2 -> password page
    shot("password_empty");
    type("hunter2 Secret!");
    shot("password_typed");
    press(K_DOWN); press(K_DOWN); press(K_DOWN); press(K_DOWN);   // to the bottom row
    press(K_RIGHT); press(K_RIGHT); press(K_RIGHT);       // Shift -> Space -> Delete -> Show
    press(K_USE);                                         // show
    shot("password_shown");
    type("\n");                                           // Enter = done
    CHECK(f_join_calls == 1 && !strcmp(f_last_pass, "hunter2 Secret!"), "join with the typed password");
    CHECK(!strcmp(f_joined, "Johnston Home"), "joined the focused network");
    shot("wifi_connecting");
    f_state = WIFI_CONNECTED;
    press(0);
    shot("wifi_connected");
    press(K_ESC);                                         // leave the network list
    press(K_UP); press(K_UP);                             // -> Country
    press(K_USE);
    shot("country"); press(K_USE);
    unsigned char page_next[8] = {0, 0, 0x08}, page_prev[8] = {0, 0, 0x14};
    step(K_USE, page_next);                         // a physical E also sets Use
    step(0, page_prev);
    CHECK(!strcmp(f_cc, "XX") && !f_store_cc[0], "Q/E page without choosing a country");
    for (int i = 0; i < 5; i++) step(K_USE, page_next);
    CHECK(!strcmp(f_cc, "XX") && !f_store_cc[0], "repeated E at the bottom cannot commit");
    press(K_UP);                                          // United Kingdom (second last)
    press(K_USE);
    CHECK(!strcmp(f_cc, "GB"), "country set to GB");
    CHECK(!strcmp(f_store_cc, "GB"), "country saved for the next boot");
    press(K_ESC);                                         // back to Home
    press(K_ESC);                                         // closes

    // A remembered network joins without the password; Menu opens its options.
    f_state = WIFI_READY; f_joined[0] = 0; f_nsaved = 1; strcpy(f_saved[0], "Johnston Home");
    f_join_calls = 0;
    sysui_open(SYSUI_PAGE_WIFI, "", 0);
    f_busy = 0; press(0);
    shot("wifi_saved");
    press(K_DOWN); press(K_DOWN); press(K_DOWN);          // -> Johnston Home
    press(K_USE); press(K_USE);
    CHECK(f_store_joins == 1 && f_join_calls == 0 && !strcmp(f_joined, "Johnston Home"), "saved network: joined with the stored key");
    f_state = WIFI_READY; f_auth_failed = 1;              // ...and the key was wrong
    press(0);
    shot("wifi_auth_failed");
    press(K_USE);                                         // asks for the password now
    type("new password\n");
    CHECK(f_join_calls == 1 && !strcmp(f_last_pass, "new password"), "after an auth failure: password asked again");
    f_auth_failed = 0; f_state = WIFI_CONNECTED;
    press(0);
    press(K_MENU);                                        // options for the connected, saved network
    shot("wifi_options");
    press(K_DOWN);                                        // Disconnect -> Forget
    press(K_USE);
    CHECK(f_forgot == 1 && f_nsaved == 0, "Forget removes the saved network");
    press(0);
    shot("wifi_forgot");
    // Reconnecting after the AP dropped us.
    f_state = WIFI_READY; strcpy(f_rejoin, "Johnston Home");
    press(0);
    shot("wifi_reconnecting");
    f_rejoin[0] = 0;
    // The switch.
    press(K_ESC);                                         // leave the network list
    for (int i = 0; i < 10; i++) press(K_UP);
    press(K_USE);
    CHECK(!f_enabled, "the switch turns Wi-Fi off");
    press(0);
    shot("wifi_off");
    press(K_USE);
    CHECK(f_enabled, "and on again");
    press(K_ESC);                                         // back to Home
    press(K_ESC);                                         // closes
    CHECK(!sysui_active(), "B on Home closes the panel");

    // Recovery-style open straight at Wi-Fi, with no firmware, no program.
    f_state = WIFI_NO_FIRMWARE; f_n = 0;
    sysui_open(SYSUI_PAGE_WIFI, "", 0);
    press(0);
    shot("wifi_nofw");
    f_state = WIFI_ERROR;
    press(0);
    shot("wifi_error");
    sysui_close();

    // A program's request (sys_open_page: the dashboard's Settings > Network):
    // Wi-Fi is the only page, so Back goes back to the program, not to Home.
    f_state = WIFI_CONNECTED; f_n = 6; f_busy = 0; f_enabled = 1;
    sysui_open_root(SYSUI_PAGE_WIFI, "Dashboard", SYSUI_CAN_QUIT);
    press(0);
    shot("wifi_from_app");
    press(K_UP); press(K_DOWN);                           // Switch -> Country
    press(K_USE);                                         // Country: a page over it
    press(K_ESC);                                         // ... back to Wi-Fi
    CHECK(sysui_active(), "Back from Country returns to the Wi-Fi page");
    int act_root = sysui_frame(t, K_ESC, none); t += 16;
    sysui_frame(t, 0, none); t += 16;
    CHECK(act_root == SYSUI_ACT_CLOSED && !sysui_active(), "Back on Wi-Fi opened by a program closes the panel");
    // Opened the same way, Home is unchanged (Home page, Back closes).
    sysui_open_root(SYSUI_PAGE_HOME, "Dashboard", SYSUI_CAN_QUIT);
    press(0);
    act_root = sysui_frame(t, K_ESC, none); t += 16;
    sysui_frame(t, 0, none); t += 16;
    CHECK(act_root == SYSUI_ACT_CLOSED && !sysui_active(), "Home opened by a program: Back closes");
    // The plain opening at Wi-Fi (recovery) still has Home under it.
    sysui_open(SYSUI_PAGE_WIFI, "", 0);
    press(0);
    press(K_ESC);
    CHECK(sysui_active(), "recovery's Wi-Fi: Back goes to Home");
    sysui_close();

    // Home status variants: Wi-Fi + no card + not signed in + clock not set.
    f_sys.card = SYSUI_CARD_NONE; f_sys.net = SYSUI_NET_WIFI; f_sys.rssi = -58;
    strcpy(f_sys.ssid, "No internet"); strcpy(f_sys.ip, "172.20.10.4");
    f_sys.n_acct = 0; f_sys.utc_min = -1;
    sysui_open(SYSUI_PAGE_HOME, "", 0);
    press(0);
    shot("home_wifi");
    sysui_close();

    // Quit action.
    sysui_open(SYSUI_PAGE_HOME, "Quake", SYSUI_CAN_QUIT);
    press(0);                                             // a new program: Game tab, Quit is the only row
    int act = quit_game();
    CHECK(act == SYSUI_ACT_QUIT && !sysui_active(), "Quit returns SYSUI_ACT_QUIT and closes");

    // Dashboard (hold Home's twin): second row when the game allows it.
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD);
    press(0);                                             // Dashboard is the first row
    shot("home_dashboard");
    act = sysui_frame(t, K_USE, none);
    CHECK(act == SYSUI_ACT_DASHBOARD && !sysui_active(), "Dashboard returns SYSUI_ACT_DASHBOARD and closes");

    // Theme: light, and dark with another accent (Settings > Theme).
    sysui_close();
    f_sys.card = SYSUI_CARD_READY; f_sys.net = SYSUI_NET_ETHERNET; f_sys.n_acct = 2; f_sys.utc_min = 18 * 60 + 51;
    strcpy(f_sys.ip, "192.168.0.10");
    f_theme = GUEST_THEME_LIGHT;
    f_pad_style = SYSUI_PAD_PLAYSTATION;
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD);
    press(0);
    shot("home_light");
    press(K_TAB_NEXT); shot("tab_apps_light");
    press(K_TAB_NEXT); shot("tab_status_light");
    sysui_close();
    // the same program again: the last tab (Status) is kept
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
    press(0);
    CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_NONE, "reopened on Status (Wi-Fi page, not Quit)");
    sysui_close();
    f_pad_style = SYSUI_PAD_XBOX;
    f_theme = GUEST_THEME_DARK; f_accent = 0x2360C4;   // Ocean
    sysui_open(SYSUI_PAGE_HOME, "Doom II", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD);
    press(0);
    shot("home_blue");
    sysui_close();
    f_theme = -1; f_accent = GUEST_ACCENT_DEFAULT;

    // Tabs: wrap both ways, Left / Right too; Q / E on a keyboard (E is not Use here).
    sysui_open(SYSUI_PAGE_HOME, "Hexen", SYSUI_CAN_QUIT);
    press(0);
    press(K_TAB_PREV);                                    // Game -> Settings (wraps)
    press(K_TAB_NEXT);                                    // -> Game
    { unsigned char e[8] = { 0, 0, 0x08 }; step(K_USE, e); }   // E -> Apps, not Quit
    CHECK(sysui_active(), "E switches tabs instead of choosing Quit");
    { unsigned char q[8] = { 0, 0, 0x14 }; step(0, q); }  // Q -> Game
    act = quit_game();
    CHECK(act == SYSUI_ACT_QUIT, "Q back to Game; Quit chosen");

    // B resumes: no Resume row needed.
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
    press(0);
    act = sysui_frame(t, K_ESC, none);
    CHECK(act == SYSUI_ACT_CLOSED && !sysui_active(), "B on the home page closes it (resume)");

    // Opened by Home: a key down at the first frame is the opening press's
    // company and does nothing until everything is released.
    sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
    act = sysui_frame(t, K_ESC, none); t += 16;
    CHECK(act == SYSUI_ACT_NONE && sysui_active(), "Home open: a key down at the first frame does not act");
    sysui_frame(t, 0, none); t += 16;
    sysui_close();
    // Opened by a remote request (pinctl ui overlay.*): no key opened it, so a
    // key pressed since (down at the first frame) is a press...
    sysui_open_unpressed(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT, 0);
    act = sysui_frame(t, K_ESC, none); t += 16;
    CHECK(act == SYSUI_ACT_CLOSED && !sysui_active(), "remote open: B down at the first frame closes it");
    // ... but a key already held when the request came stays ignored until released
    sysui_open_unpressed(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT, K_ESC);
    act = sysui_frame(t, K_ESC, none); t += 16;
    CHECK(act == SYSUI_ACT_NONE && sysui_active(), "remote open: a key held since before the request is not a press");
    sysui_frame(t, 0, none); t += 16;
    act = sysui_frame(t, K_ESC, none); t += 16;
    CHECK(act == SYSUI_ACT_CLOSED && !sysui_active(), "remote open: that key acts once released and pressed again");
    // a direction held since before the request does not auto-repeat either
    sysui_open_unpressed(SYSUI_PAGE_GAME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD, K_DOWN);
    for (int k = 0; k < 40; k++) { sysui_frame(t, K_DOWN, none); t += 16; }   // 640 ms > the repeat delay
    sysui_frame(t, 0, none); t += 16;
    act = sysui_frame(t, K_USE, none); t += 16;
    CHECK(act == SYSUI_ACT_DASHBOARD, "remote open: a held direction did not move the focus off Dashboard");
    sysui_close();
    // and a direction pressed after the request moves it at once
    sysui_open_unpressed(SYSUI_PAGE_GAME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD, 0);
    sysui_frame(t, K_DOWN, none); t += 16;
    sysui_frame(t, 0, none); t += 16;
    act = sysui_frame(t, K_USE, none); t += 16;
    CHECK(act != SYSUI_ACT_DASHBOARD, "remote open: Down at the first frame moves the focus");
    sysui_frame(t, 0, none); t += 16;
    sysui_close();

    // ---- Now Playing (sysui_media.c): the OS media session's card on Home ----
    {
        static int player;                                // the session's owner (a struct prog on the Pi)
        static uint32_t art[100 * 120];                   // portrait art: cropped square
        for (int j = 0; j < 120; j++)
            for (int i = 0; i < 100; i++)
                art[j * 100 + i] = 0xFF000000u | (uint32_t)(40 + i * 2) << 16 | (uint32_t)(20 + j) << 8 | (uint32_t)(160 - j);
        struct pin_media_info in;
        memset(&in, 0, sizeof in);
        in.size = sizeof in;
        in.state = PIN_MEDIA_PLAYING;
        in.caps = PIN_MEDIA_CAN_PAUSE | PIN_MEDIA_CAN_NEXT | PIN_MEDIA_CAN_PREV | PIN_MEDIA_CAN_SEEK;
        strcpy(in.title, "Caf\xC3\xA9 del Mar \xE2\x80\x93 Sunset Mix");   // UTF-8: e acute, en dash
        strcpy(in.artist, "Ocean Drive"); strcpy(in.album, "Late Summer");
        in.duration_ms = 245000; in.position_ms = 61000; in.volume = 40000;
        in.queue_pos = 3; in.queue_len = 12;
        in.art = art; in.art_w = 100; in.art_h = 120;
        media_reset();
        CHECK(media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000) == 0, "media session registered");
        media_take("dev.pinstant.dlna", &(struct pin_media_cmd){0}, 0, 0);   // (makes the app's inbox)
        static uint32_t card[564 * 144], previous[564 * 144];
        struct surf saver_card = {card, 564, 144, 564};
        f_input_pad = 0;
        CHECK(su_saver_card(&saver_card, t, 1) == 2 && su_saver_card(&saver_card, t, 0) == 1, "saver metadata cached");
        memcpy(previous, card, sizeof card);
        f_input_pad = 1;
        CHECK(su_saver_card(&saver_card, t, 0) == 2 && memcmp(previous, card, sizeof card), "saver hints follow the controller");
        memcpy(previous, card, sizeof card);
        strcpy(in.title, "Track two");
        media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000);
        CHECK(su_saver_card(&saver_card, t, 0) == 2 && memcmp(previous, card, sizeof card), "the next title replaces the old one");
        strcpy(in.title, "Caf\xC3\xA9 del Mar \xE2\x80\x93 Sunset Mix");
        media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000);

        sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND);
        press(0);
        shot("media_home");                               // the card docked at the bottom, Game tab
        // Down past Quit game and Shut down: the bar, then the controls
        press(K_DOWN); press(K_DOWN);
        shot("media_bar");
        press(K_RIGHT);                                   // seek +10 s
        struct pin_media_cmd c;
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_SEEK && c.arg >= 71000 && c.arg < 72000,
              "Right on the bar sends SEEK to about +10 s");
        CHECK(sysui_active(), "Right on the bar seeks, it doesn't switch tabs");
        shot("media_seek");
        press(K_DOWN);                                    // the controls: play / pause first
        press(K_USE);
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_TOGGLE && c.source == PIN_MEDIA_SRC_OS,
              "A on play / pause sends TOGGLE from the OS");
        CHECK(su_media_height() <= 192, "compact player fits in 192 pixels");
        press(K_RIGHT); press(K_RIGHT);
        CHECK(strstr(su_media_hints(1), "[A|Enter] Next track") != NULL, "Next track hint");
        shot("media_next_focus");
        press(K_USE);
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_NEXT, "Next on the far right");
        press(K_LEFT); press(K_LEFT); press(K_LEFT); press(K_USE);
        CHECK(su_media_editing(), "volume opens on the second button");
        shot("media_volume_full"); check_level(58, 1);
        press(K_LEFT); press(K_RIGHT);
        CHECK(media_volume() == 65536 && su_media_editing(), "horizontal input cannot adjust volume or seek");
        for (int j = 0; j < 4; j++) press(K_DOWN);
        CHECK(media_volume() == 49152 && !media_waiting("dev.pinstant.dlna"), "the OS lowers Media without sending an app command");
        shot("media_volume"); check_level(44, 1);
        press(K_USE);
        CHECK(strstr(su_media_hints(1), "[A|Enter] Adjust volume") != NULL, "Adjust volume hint");
        shot("media_level_focus");
        press(K_RIGHT);
        CHECK(!su_media_editing(), "Confirm ends adjustment");
        CHECK(strstr(su_media_hints(1), "[A|Enter] Pause") != NULL, "Pause hint");
        shot("media_volume_fill"); check_level(44, 0);
        press(K_LEFT); press(K_USE);
        for (int j = 0; j < 12; j++) press(K_DOWN);
        shot("media_volume_zero"); check_level(0, 1);
        for (int j = 0; j < 16; j++) press(K_UP);
        CHECK(media_volume() == 65536 && su_media_editing() && !media_waiting("dev.pinstant.dlna"), "Up restores Media without leaving the button");
        press(K_ESC);
        CHECK(!su_media_editing() && sysui_active(), "Back ends volume adjustment without closing the panel");
        press(K_LEFT);
        CHECK(strstr(su_media_hints(1), "[A|Enter] Previous track") != NULL, "Previous track hint");
        shot("media_prev_focus");
        press(K_USE);
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_PREV, "Previous on the far left");
        shot("media_controls");
        // the player reports: paused, no previous; the card follows on its own
        in.state = PIN_MEDIA_PAUSED; in.caps &= ~PIN_MEDIA_CAN_PREV; in.art = 0;
        media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000);
        press(0);
        in.queue_pos = in.queue_len;  // app still advertises Next
        media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000);
        press(0);
        press(K_RIGHT); press(K_RIGHT);
        CHECK(strstr(su_media_hints(1), "Visualiser") != NULL, "Right skips the unavailable Next button");
        shot("media_last");
        press(K_LEFT);
        CHECK(strstr(su_media_hints(1), "[A|Enter] Play") != NULL, "Play hint");
        shot("media_paused");                             // play glyph, previous greyed, focus moved off it
        // tabs keep the card; Status's rows stop above it
        press(K_TAB_NEXT); press(K_TAB_NEXT);
        shot("media_status");
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_NONE && sysui_active(), "the card's focus survives a tab change (A is play / pause, not Wi-Fi)");
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_TOGGLE, "... and A sent TOGGLE");
        sysui_frame(t, 0, none);
        sysui_close();
        sysui_open(SYSUI_PAGE_SETTINGS, "Music", 0);
        press(0);
        shot("media_settings");
        for (int j = 1; j < su_settings_count(); j++) press(K_DOWN);
        shot("media_settings_end");
        press(K_USE);
        shot("media_settings_choice");
        press(K_ESC);
        CHECK(sysui_active(), "last setting opens above media");
        press(K_DOWN); press(K_DOWN); press(K_RIGHT);
        shot("media_visualiser");
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_VISUALISER && !sysui_active(), "visualiser closes the panel and launches");
        CHECK(media_take("dev.pinstant.dlna", &c, 0, 0) == 0, "visualiser is not a playback command");
        sysui_visualiser_return(t + 5000);
        CHECK(sysui_active() && sysui_frame(t + 5001, K_ESC, none) == SYSUI_ACT_NONE && sysui_active(),
              "the exit key cannot dismiss the restored panel");
        CHECK(sysui_frame(t + 5002, K_USE, none) == SYSUI_ACT_NONE, "ignore held launch input until release");
        t += 5010;
        press(0);
        shot("media_return");
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_VISUALISER, "same tab and Visualiser button after return");
        sysui_visualiser_return(t);
        sysui_close();
        // buffering, no art, no duration
        in.state = PIN_MEDIA_BUFFERING; in.caps = PIN_MEDIA_CAN_PAUSE; in.duration_ms = 0; in.queue_len = 0;
        in.flags = PIN_MEDIA_F_ART_CLEAR; in.art_w = in.art_h = 0;
        strcpy(in.title, "Radio Paradise"); in.artist[0] = 0; in.album[0] = 0;
        media_update(&player, "dev.pinstant.dlna", &in, (uint64_t)t * 1000);
        f_pad_style = SYSUI_PAD_PLAYSTATION;
        sysui_open(SYSUI_PAGE_HOME, "", 0);
        press(0);
        shot("media_buffering");
        sysui_close();
        f_pad_style = SYSUI_PAD_XBOX;
        f_theme = GUEST_THEME_LIGHT;
        media_send(0, 1, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_VOLUME, 32768, 0, 0);
        sysui_open(SYSUI_PAGE_HOME, "", 0);
        press(0); press(K_DOWN); press(K_LEFT);
        shot("media_half_light");
        media_send(0, 1, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_VOLUME, 65536, 0, 0);
        sysui_close(); f_theme = -1;
        // the session ends: no card
        media_end(&player);
        sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
        press(0);
        shot("media_gone");
        CHECK(quit_game() == SYSUI_ACT_QUIT, "no session: Quit is the only row again");
    }

    // Installed microapps open over the still-paused host, including lists
    // longer than the visible panel. The Apps tab used to be hardcoded empty.
    fake_micro_n = 32;
    sysui_open(SYSUI_PAGE_HOME, "Microapp host", SYSUI_CAN_QUIT);
    press(0); press(K_TAB_NEXT); shot("apps_installed");
    press(K_USE); press(K_UP);     // first row -> tab strip
    press(K_DOWN);                    // no player below, enter the rows
    press(K_RIGHT); press(K_USE); shot("apps_active");
    CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO && sysui_active(), "micro action keeps host paused and panel open");
    CHECK(!strcmp(sysui_micro_requested(), "app.micro.0"), "first installed micro selected");
    CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_NONE, "restored launch key cannot reopen the nested microapp");
    press(0);
    for (int k = 0; k < 31; k++) press(K_DOWN);
    shot("apps_scrolled");
    CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.micro.31"), "long microapp list scrolls to its last item");
    sysui_close(); fake_micro_n = 0;

    // App tabs (docs/minidash-tabs.md): icons after Apps; a shared tab
    // (Media: Jellyfin + DLNA) chooses its app with chips; hidden apps
    // leave the Apps list; a removed tab falls back to Apps.
    {
        int compact = -1;
        fake_tabs = 1;
        sysui_open(SYSUI_PAGE_HOME, "Tab host", SYSUI_CAN_QUIT);
        press(0); press(K_TAB_NEXT);                       // Apps: only Timer is left in the list
        shot("tabs_apps"); press(K_USE);
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.timer") &&
              !sysui_micro_tab(&compact)[0] && !compact, "Apps lists only the app without a hidden tab");
        press(0); press(K_DOWN);
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_NONE, "Down past the only row releases the list");
        press(0);
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.timer"), "one row on Apps");
        press(0);
        CHECK(sysui_frame(t, K_TAB_NEXT, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.jellyfin") &&
              !strcmp(sysui_micro_tab(&compact), "media") && compact, "Media loads the first app without an activation");
        sysui_tab_hosted("app.jellyfin", 1);
        press(0);
        shot("tabs_media");
        sysui_tab_hosted("app.jellyfin", 0);
        CHECK(sysui_frame(t, K_RIGHT, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.dlna"),
              "Right loads the other app without an activation");
        sysui_tab_hosted("app.dlna", 1);
        press(0);
        shot("tabs_media_dlna");
        {
            int bx, by, bw, bh;
            CHECK(sysui_tab_body(&bx, &by, &bw, &bh) == 0 && bx == 20 && bw == 600 && by == 244 && bh == 728,
                  "the Media tab has a body below its chips, above the hints");
            shot("tabs_loading");
            CHECK(sysui_tab_shows("app.dlna") && !sysui_tab_shows("app.jellyfin"), "the open tab shows the hosted app only");
            sysui_tab_hosted("app.dlna", 0);
            press(K_RIGHT);CHECK(sysui_tab_shows("app.dlna"),"selector edge cannot leave Media");
            press(K_UP);shot("media_tab_focus");press(K_DOWN);
            CHECK(sysui_frame(t, K_DOWN, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.dlna"),
                  "one Down focuses the embedded app");
            sysui_tab_from_app(0);
            CHECK(sysui_frame(t, 0, none) == SYSUI_ACT_NONE && sysui_tab_shows("app.dlna"), "Up leaves the app visible without relaunching");
            CHECK(sysui_frame(t, K_LEFT, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.jellyfin"),
                  "Left immediately works on the selector after Up");
            sysui_tab_hosted("app.jellyfin", 0);
            press(0);
            // The browser stays selected as the player appears and gains focus.
            static int radio;
            struct pin_media_info track = {0};
            track.size = sizeof track; track.state = PIN_MEDIA_PLAYING;
            track.caps = PIN_MEDIA_CAN_PAUSE | PIN_MEDIA_CAN_NEXT;
            strcpy(track.title, "Evening Walk"); strcpy(track.artist, "Mock artist");
            media_reset();
            CHECK(!media_update(&radio, "app.jellyfin", &track, (uint64_t)t * 1000), "start a shared session");
            media_take("app.jellyfin", &(struct pin_media_cmd){0}, 0, 0);
            press(0);
            sysui_tab_from_app(0); sysui_tab_player(); press(0);
            CHECK(su_media_height() > 0 && bh - su_media_height() >= 440, "player leaves space for browsing");
            shot("tabs_browser_player");
            press(K_USE);
            struct pin_media_cmd cmd;
            CHECK(media_take("app.jellyfin",&cmd,0,0)==1 && cmd.cmd==PIN_MEDIA_CMD_TOGGLE, "shared transport has input");
            press(K_LEFT); press(K_USE); press(K_DOWN); press(K_UP);
            CHECK(su_media_editing() && media_volume() == 65536, "Up edits volume on a stream with no seek bar");
            press(K_ESC); press(K_RIGHT);
            CHECK(sysui_frame(t,K_UP,none)==SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(),"app.jellyfin"),
                  "Up from the shared player returns to the browser");
            media_end(&radio); press(0);
            sysui_tab_from_app(1);
            CHECK(sysui_frame(t, K_TAB_NEXT, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.social"),
                  "RB in the app loads Social, with no double step while held");
            sysui_tab_hosted("app.social", 1);
            press(0);
            shot("tabs_social");
            sysui_tab_hosted("app.social", 0);
            sysui_tab_from_app(-1);
            CHECK(sysui_frame(t, 0, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.jellyfin"),
                  "LB returns to the last selection");
            sysui_tab_hosted("", 0);
            CHECK(sysui_frame(t, 0, none) == SYSUI_ACT_NONE, "a failed launch cannot loop");
            CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO, "explicit retry after failure");
            press(0);
            sysui_close();
            sysui_open(SYSUI_PAGE_HOME, "Tab host", SYSUI_CAN_QUIT);
            CHECK(sysui_frame(t, 0, none) == SYSUI_ACT_MICRO, "reopening on the same tab loads it again");
            press(0);
            struct guest_tab gt = { "media", 1300, 300, 600, 700, 1 };
            int x, y; unsigned cx, cy, cw, ch;
            CHECK(!guest_tab_place(&gt, 600, 700, &x, &y, &cx, &cy, &cw, &ch) && x == 1300 && y == 300 && cw == 600 && ch == 700 && !cx && !cy,
                  "a compact window fills the body");
            CHECK(!guest_tab_place(&gt, 401, 300, &x, &y, &cx, &cy, &cw, &ch) && x == 1398 && y == 500 && cw == 401 && ch == 300,
                  "a small window is centred (even x)");
            CHECK(!guest_tab_place(&gt, 1280, 720, &x, &y, &cx, &cy, &cw, &ch) && x == 1300 && y == 300 && cw == 600 && ch == 700 && cx == 340 && cy == 10,
                  "a big window shows its middle");
            char a[64];
            CHECK(!guest_tab_args(a, sizeof a, &gt) && !strcmp(a, "tab=media w=600 h=700"), "tab launch args");
        }
        fake_tabs = 2;                                     // the tab apps are removed while their tab is open
        press(0); press(K_USE);
        CHECK(sysui_frame(t, K_USE, none) == SYSUI_ACT_MICRO && !strcmp(sysui_micro_requested(), "app.timer") &&
              !sysui_micro_tab(0)[0], "a removed tab falls back to Apps");
        press(0);
        sysui_close();
        fake_tabs = 0;
    }

    // Devices tab uses the production registry and UI; Bluetooth radio is stubbed.
    uint32_t device_id=inputdev_connect("ui:keyboard",IDEV_KEYBOARD,IDEV_USB,0,0x04d9,0x0007,"Raspberry Pi 400 Keyboard",1);
    inputdev_connect("ui:mouse",IDEV_MOUSE,IDEV_USB,1,3,4,"Logitech USB Optical Mouse",1);
    for(int i=0;i<8;i++){char key[40];snprintf(key,sizeof key,"ui:pad:%d",i);inputdev_connect(key,IDEV_PAD,i&1?IDEV_BT:IDEV_USB,i,0x54c,0x9cc,i==7?"Wireless controller with an exceptionally long device name":i&1?"DualShock 4":"USB controller",i+1);}
    strcpy(fake_bt[0].name,"Saved Switch Pro");fake_bt[0].paired=fake_bt[0].supported=1;fake_bt[0].addr[0]=1;
    // After reboot only the assignment is in the registry until the pad reconnects.
    struct input_device paired={.id=55,.source=IDEV_BT,.kind=IDEV_PAD,.key="bt:01:00:00:00:00:00",.player=3};
    CHECK(!inputdev_restore(&paired),"restore disconnected Bluetooth assignment");
    fake_bt[0].input_id=paired.id;
    unsigned saved_sig=su_devices_sig();
    strcpy(fake_bt[0].name,"Saved Switch Pro 2");
    CHECK(su_devices_sig()!=saved_sig,"saved Bluetooth name is visible with an empty registry label");
    strcpy(fake_bt[0].name,"Saved Switch Pro");
    strcpy(fake_bt[1].name,"Nearby controller");fake_bt[1].supported=1;fake_bt[1].addr[0]=2;
    bt_scans=0;sysui_open(SYSUI_PAGE_HOME,"Devices test",0);press(0);press(K_TAB_NEXT);press(K_TAB_NEXT);press(K_TAB_NEXT);shot("devices");
    press(K_USE);CHECK(bt_scans==1,"Add Bluetooth device starts scan");press(K_DOWN);shot("devices_list");
    press(K_UP); CHECK(su_devices_at_top(), "Down had activated the bottom list");
    press(K_DOWN);                    // Scan -> bottom list, now active
    press(K_DOWN);                     // the new device is listed first, then the keyboard
    // The device's page: its actions, then its settings (player, keyboard layout).
    struct input_device device;
    press(K_USE);press(K_DOWN);press(K_RIGHT);press(K_RIGHT);shot("device_settings_keyboard");
    inputdev_get(device_id,&device);CHECK(device.player==2&&!device.player_auto&&device.id==device_id,"Player setting fixes a player without identity change");
    press(K_LEFT);press(K_LEFT);inputdev_get(device_id,&device);CHECK(device.player_auto&&device.player==1,"Player setting steps back to Auto");
    CHECK(inputdev_kbd_layout(device_id)==INPUT_KBD_UK,"keyboards default to the UK layout");
    press(K_DOWN);press(K_RIGHT);{uint8_t k[32]={0};k[0]=1u<<4;inputdev_keys(device_id,k);k[0]=0;inputdev_keys(device_id,k);}   // typed on it
    CHECK(inputdev_kbd_layout(device_id)==INPUT_KBD_US&&inputdev_text_layout()==INPUT_KBD_US,"Keyboard layout setting applies to the keyboard typed on");
    press(K_RIGHT);CHECK(inputdev_kbd_layout(device_id)==INPUT_KBD_DE,"Keyboard layout steps on to German");
    CHECK(keylayout_char(INPUT_KBD_UK,0x1F,0x02)=='"'&&keylayout_char(INPUT_KBD_UK,0x34,0x02)=='@'&&keylayout_char(INPUT_KBD_US,0x1F,0x02)=='@'&&
          keylayout_char(INPUT_KBD_DE,0x1C,0)=='z'&&keylayout_char(INPUT_KBD_DE,0x14,0x40)=='@'&&keylayout_char(INPUT_KBD_FR,0x04,0)=='q'&&
          keylayout_char(INPUT_KBD_FR,0x1E,0)=='&'&&keylayout_char(INPUT_KBD_FR,0x1E,0x20)=='1'&&keylayout_char(INPUT_KBD_UK,0x20,0x02)==0,"layouts type their own characters");
    press(K_ESC);
    press(K_USE);shot("device_actions");press(K_USE);inputdev_get(device_id,&device);CHECK(!device.connected&&device.present,"Disable releases one wired input function");
    press(K_USE);press(K_USE);inputdev_get(device_id,&device);CHECK(device.connected,"Enable input restores device");
    // Mouse: pointer speed. Pad: button layout (A/B, X/Y swapped for Nintendo).
    press(K_DOWN);press(K_USE);press(K_DOWN);press(K_DOWN);press(K_RIGHT);shot("device_settings_mouse");
    uint32_t mouse_id=inputdev_lookup("ui:mouse");inputdev_get(mouse_id,&device);CHECK(device.mouse_speed==125,"Pointer speed steps up");
    {int dx=4,dy=-8;inputdev_mouse_scale(mouse_id,&dx,&dy);CHECK(dx==5&&dy==-10,"pointer speed scales motion");}
    press(K_ESC);press(K_DOWN);press(K_USE);press(K_DOWN);press(K_DOWN);
    uint32_t pad_id0=inputdev_lookup("ui:pad:0");CHECK(inputdev_button_layout(pad_id0)==INPUT_LAYOUT_XBOX,"a PlayStation-type pad defaults to A at the bottom");
    press(K_RIGHT);shot("device_settings_pad");CHECK(inputdev_button_layout(pad_id0)==INPUT_LAYOUT_NINTENDO,"Button layout switches to Nintendo");
    press(K_RIGHT);CHECK(inputdev_button_layout(pad_id0)==INPUT_LAYOUT_XBOX,"and back");
    press(K_ESC);
    for(int i=0;i<7;i++)press(K_DOWN);
    shot("devices_player8");press(K_DOWN);shot("devices_scrolled");press(K_USE);shot("device_saved_actions");press(K_DOWN);press(K_USE);shot("device_forget_confirm");press(K_DOWN);press(K_USE);CHECK(bt_actions==BT_DEVICE_FORGET,"Forget is confirmed before queued action");
    for(int i=0;i<16 && !su_devices_at_top();i++)press(K_UP);
    CHECK(su_devices_at_top(), "Up leaves the first row for Add device");
    press(K_DOWN);
    bt_actions=0;press(K_USE);shot("device_pairing");   // the new device: the first row under the scan button
    CHECK(bt_actions==BT_DEVICE_CONNECT,"OK on a newly found device starts pairing at once (no menu, no confirmation)");
    f_pair_prompt=1;press(0);shot("device_pair_pin");f_pair_prompt=0;
    {int sc=bt_scans;
     press(K_RIGHT);press(K_USE);
     CHECK(bt_scans==sc,"Right stays in Devices content at the first found device");
     sysui_close();sysui_open(SYSUI_PAGE_DEVICES,"Navigation",0);press(0);
     press(K_LEFT);press(K_USE);CHECK(bt_scans==sc+1,"Left on Add device stays in Devices");
     f_busy=0;f_state=WIFI_READY;f_enabled=1;press(K_UP);shot("devices_tab_focus");
     press(K_LEFT);shot("status_tab_focus");press(K_DOWN);press(K_USE);
     CHECK(f_busy&&bt_scans==sc+1,"Left on the tab strip moves to Status, Down enters Wi-Fi");}
    sysui_close();

    // Exact debug destinations, without simulated tab navigation.
    int scans=bt_scans;
    sysui_open(SYSUI_PAGE_DEVICES,"Doom",SYSUI_CAN_QUIT);press(0);shot("debug_devices");
    press(K_USE);CHECK(bt_scans==scans+1,"direct Devices opens the add-device row");sysui_close();
    f_busy=0;f_state=WIFI_READY;f_enabled=1;sysui_open(SYSUI_PAGE_STATUS,"Doom",SYSUI_CAN_QUIT);press(0);shot("debug_status");
    press(K_USE);CHECK(f_busy,"direct Status opens Wi-Fi from its first row");sysui_close();
    sysui_open(SYSUI_PAGE_APPS,"Doom",SYSUI_CAN_QUIT);press(0);shot("debug_apps");sysui_close();
    sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT);press(0);shot("debug_game");
    CHECK(quit_game()==SYSUI_ACT_QUIT,"direct Game overrides remembered tab");sysui_close();

    // Engine settings: a row on the Game tab when the engine declares settings.
    {
        extern int engset_load_text(const char *, const char *, const char *);
        extern char engset_host_saved[];
        engset_load_text("org.pinstant.engine.pico8",
            "{\"settings\":[{\"id\":\"scale\",\"label\":\"Scaling\",\"type\":\"choice\",\"options\":["
            "{\"value\":\"pixel\",\"label\":\"Pixel perfect\"},{\"value\":\"fit\",\"label\":\"Fit screen\"}],\"default\":\"pixel\"},"
            "{\"id\":\"show_fps\",\"label\":\"Show FPS\",\"type\":\"toggle\"},"
            "{\"id\":\"volume\",\"label\":\"Volume\",\"type\":\"range\",\"min\":0,\"max\":10,\"default\":8}]}", 0);
        char v[24];
        sysui_open(SYSUI_PAGE_GAME, "celeste", SYSUI_CAN_QUIT | SYSUI_CAN_DASHBOARD | SYSUI_CAN_ENGSET);
        press(0);
        shot("engset_row");
        press(K_DOWN); press(K_USE);                      // Dashboard, Engine settings
        CHECK(sysui_engset_open(), "Engine settings opens its page");
        shot("engset_page");
        press(K_RIGHT);                                   // Scaling: Pixel perfect -> Fit screen
        CHECK(engset_get("org.pinstant.engine.pico8", "scale", v, sizeof v) == 3 && !strcmp(v, "fit"), "Right moves a choice on");
        press(K_USE);                                     // the chooser
        shot("engset_choice");
        press(K_UP); press(K_USE);
        CHECK(engset_get("org.pinstant.engine.pico8", "scale", v, sizeof v) > 0 && !strcmp(v, "pixel"), "the chooser sets the value");
        press(K_DOWN); press(K_USE);                      // Show FPS on
        CHECK(engset_get("org.pinstant.engine.pico8", "show_fps", v, sizeof v) > 0 && !strcmp(v, "true"), "A flips a toggle");
        press(K_DOWN); press(K_LEFT); press(K_LEFT);      // Volume 8 -> 6
        CHECK(engset_get("org.pinstant.engine.pico8", "volume", v, sizeof v) > 0 && !strcmp(v, "6"), "Left steps a range down");
        shot("engset_changed");
        press(K_ESC);
        CHECK(sysui_active() && !sysui_engset_open(), "B goes back to the Game tab");
        sysui_close();
        engset_poll();
        CHECK(strstr(engset_host_saved, "\"scale\": \"pixel\"") && strstr(engset_host_saved, "\"show_fps\": true") &&
              strstr(engset_host_saved, "\"volume\": 6"), "the values are saved");
        engset_unload();
        sysui_open(SYSUI_PAGE_GAME, "celeste", SYSUI_CAN_QUIT);
        press(0);
        CHECK(quit_game() == SYSUI_ACT_QUIT, "no Engine settings row without CAN_ENGSET");
        sysui_close();
    }

    for (int state = 0; state <= 2; state++) {
        int nw, nh;
        const uint32_t *notice = sysui_card_notice_panel(state, &nw, &nh);
        CHECK(state ? notice != 0 : notice == 0, "system card notice persists only while missing or wrong");
        if (!notice) continue;
        char name[100]; snprintf(name, sizeof name, "build/sysui_card_notice_%d.ppm", state);
        FILE *f = fopen(name, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", nw, nh);
            for (int k = 0; k < nw * nh; k++) {
                unsigned char rgb[3] = { notice[k] >> 16, notice[k] >> 8, notice[k] };
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
    }
    // Glass (sysui_glass.c): the frame under the panel, blurred and tinted, as its background
    {
        static uint32_t frame[SW * SH];
        vivid = 1;
        for (int j = 0; j < SH; j++) for (int i = 0; i < SW; i++) frame[j * SW + i] = frame_px(i, j);
        struct sg_plane pl = { frame, SW, SH, SW * 4, 0, 0, SW, SH, 0xFFF, 0 };
        f_theme = -1;                                     // no theme file: the dashboard's default, Glass on 80%
        sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
        press(0);
        CHECK(sysui_glass_strength() == GUEST_THEME_GLASS_BLUR_DEFAULT, "no theme file: glass at the default 80%");
        // strength 0: the frame only tinted (no blur): a square's middle keeps its colour, mixed with Carbon
        static uint32_t g0[SU_PW * SH], g100[SU_PW * SH];
        CHECK(sg_build(&pl, 1, SW - SU_PW, SU_PW, SH, 0, 0x17141C, 0, g0, 0, 0) == 0, "glass builds (0%)");
        CHECK(sg_build(&pl, 1, SW - SU_PW, SU_PW, SH, 100, 0x17141C, 0, g100, 0, 0) == 0, "glass builds (100%)");
        // (1290, 30) is in a yellow square (21, 0): 0xF0C020 * 148/256 + Carbon * 108/256, + the top lift,
        // then held to SG_LUMA_MAX for the panel's white text: still yellow, but dim
        uint32_t c = g0[30 * SU_PW + (1290 - (SW - SU_PW))];
        int r = c >> 16 & 255, gg = c >> 8 & 255, bb = c & 255, l = (r * 77 + gg * 150 + bb * 29) >> 8;
        CHECK(r > gg && gg > bb && l <= SG_LUMA_MAX && l >= SG_LUMA_MAX - 3, "0%: tinted, not blurred, held dim");
        // light theme over black: held light
        uint32_t blk = 0;
        struct sg_plane bp = { &blk, 1, 1, 4, 0, 0, SW, SH, 0xFFF, 0 };
        static uint32_t gl[SU_PW * SH];
        sg_build(&bp, 1, SW - SU_PW, SU_PW, SH, 80, 0xF7F5F9, 1, gl, 0, 0);
        CHECK(((gl[500 * SU_PW] >> 8 & 255)) >= SG_LUMA_MIN - 3, "light theme over black: held light");
        // blur: neighbouring squares' colours run together (less contrast across the panel)
        long v0 = 0, v1 = 0;
        for (int i = 0; i + 1 < SU_PW; i++) {
            v0 += labs((long)(g0[500 * SU_PW + i] >> 16 & 255) - (long)(g0[500 * SU_PW + i + 1] >> 16 & 255));
            v1 += labs((long)(g100[500 * SU_PW + i] >> 16 & 255) - (long)(g100[500 * SU_PW + i + 1] >> 16 & 255));
        }
        CHECK(v1 < v0 / 2, "100%: blurred (row contrast halves at least)");
        // an argb plane at alpha 0 changes nothing; an opaque one on top wins
        uint32_t red = 0xFF0000;
        struct sg_plane two[2] = { pl, { &red, 1, 1, 4, SW - SU_PW, 0, SU_PW, SH, 0xFFF, 1 } };   // argb, pixel alpha 0
        static uint32_t g2[SU_PW * SH];
        sg_build(two, 2, SW - SU_PW, SU_PW, SH, 0, 0x17141C, 0, g2, 0, 0);
        CHECK(!memcmp(g2, g0, sizeof g0), "a transparent ARGB plane leaves the frame as it is");
        // the panel draws over it
        uint32_t *px = malloc(sizeof g100);
        memcpy(px, g100, sizeof g100);
        sysui_glass_take(px, SH);
        int lw, lh, lcx;                                  // and the small copy the GPU scales (as the kernel glue gives both)
        uint32_t *lo = sg_build_small(&pl, 1, SW - SU_PW, SU_PW, SH, 100, 0x17141C, 0, &lw, &lh, &lcx, 0, 0);
        CHECK(lo != 0, "the small glass copy builds");
        sysui_glass_take_small(lo, lw, lh, lcx, SU_PW / SG_SCALE);
        press(0);
        shot("home_glass");
        int x, y, w, h, p, d;
        const uint32_t *pp = sysui_panel(SW, SH, &x, &y, &w, &h, &p, &d);
        CHECK(pp[(SH - 300) * (p / 4) + 300] != 0, "glass under the panel");
        f_theme = GUEST_THEME_LIGHT;
        sysui_close();
        sysui_open(SYSUI_PAGE_HOME, "Doom", SYSUI_CAN_QUIT);
        press(0);
        sg_build(&pl, 1, SW - SU_PW, SU_PW, SH, 80, 0xF7F5F9, 1, g100, 0, 0);
        px = malloc(sizeof g100); memcpy(px, g100, sizeof g100);
        sysui_glass_take(px, SH);
        lo = sg_build_small(&pl, 1, SW - SU_PW, SU_PW, SH, 80, 0xF7F5F9, 1, &lw, &lh, &lcx, 0, 0);
        sysui_glass_take_small(lo, lw, lh, lcx, SU_PW / SG_SCALE);
        press(0);
        shot("home_glass_light");
        sysui_close();
        f_theme = -1;
        vivid = 0;
    }
#ifdef MDG_PARITY
    printf("GPU parity: %d shots, %d mismatched\n", parity_shots, parity_fail);
    fails += parity_fail;
#endif
    printf(fails ? "%d check(s) FAILED\n" : "all checks passed\n", fails);
    return fails != 0;
}
