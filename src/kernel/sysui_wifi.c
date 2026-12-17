// sysui_wifi.c - the mini-dash's Wi-Fi pages: status, the on/off switch,
// networks (scan, join, other network), one network's options (forget,
// disconnect), and the country picker. Uses wifi.h only. GPL-2.0-or-later. Agent G.
#include <string.h>
#include <stdio.h>
#include "sysui_int.h"
#include "wifi.h"

#define MAXNET 24
#define MAXSAVED 8

// ---- Wi-Fi page -------------------------------------------------------------
// Rows: [Wi-Fi On/Off] [Country] [Scan again] then the networks, then
// [Other network...]. Off: only the switch.
enum { R_SWITCH, R_COUNTRY, R_SCAN, R_NETS };
static struct wifi_bss nets[MAXNET];
static struct su_list networks, countries_list;
static int nnet, w_focus, w_top;            // w_top = first visible row
static char saved[MAXSAVED][33];            // remembered SSIDs (wifi.json, names only)
static int nsaved;
static char join_ssid[33];
static char note[64];                       // last user-facing message
static char opt_ssid[33];                   // the network options page's network

static int is_saved(const char *ssid)
{
    for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i], ssid)) return 1;
    return 0;
}

static void load_nets(void)
{
    nnet = 0;
    int n = wifi_scan_count();
    for (int i = 0; i < n && nnet < MAXNET; i++) {
        if (wifi_scan_get(i, &nets[nnet]) == 0 && nets[nnet].ssid[0]) nnet++;
    }
    nsaved = wifi_store_names(saved, MAXSAVED);  // one small file read per scan / page visit
}

static int w_rows(void) { return wifi_enabled() ? R_NETS + nnet + 1 : 1; }

static void wifi_enter(void)
{
    networks = (struct su_list){0};
    w_focus = 0; w_top = 0; note[0] = 0;
    load_nets();
    struct wifi_status st;
    wifi_status(&st);
    if (st.state == WIFI_READY || st.state == WIFI_CONNECTED) wifi_scan_start();
}

static void got_password(const char *pass)
{
    if (wifi_join(join_ssid, pass) == 0) snprintf(note, sizeof note, "Connecting to %s", join_ssid);
    else snprintf(note, sizeof note, "Couldn't join %s", join_ssid);
}

// A remembered network joins with its saved key, unless that key just
// failed (the password changed): then ask again.
static int join_saved(const char *ssid)
{
    struct wifi_status st;
    wifi_status(&st);
    if (!is_saved(ssid) || (st.auth_failed && !strcmp(st.ssid, ssid))) return -1;
    if (wifi_store_join(ssid)) return -1;
    snprintf(note, sizeof note, "Connecting to %s", ssid);
    return 0;
}

static void got_ssid(const char *ssid)
{
    if (!ssid[0]) return;
    strncpy(join_ssid, ssid, sizeof join_ssid - 1);
    join_ssid[sizeof join_ssid - 1] = 0;
    if (join_saved(join_ssid) == 0) return;
    su_text_open("Other network", join_ssid, 1, 63, got_password);
}

static void join(const struct wifi_bss *b)
{
    strncpy(join_ssid, b->ssid, sizeof join_ssid - 1);
    join_ssid[sizeof join_ssid - 1] = 0;
    if (b->sec == WIFI_SEC_WEP || b->sec == WIFI_SEC_ENTERPRISE) {
        snprintf(note, sizeof note, "%s security isn't supported", b->sec == WIFI_SEC_WEP ? "WEP" : "Enterprise");
        return;
    }
    if (b->sec == WIFI_SEC_WPA3) {
        snprintf(note, sizeof note, "WPA3-only networks aren't supported yet");
        return;
    }
    if (join_saved(b->ssid) == 0) return;
    if (b->sec == WIFI_SEC_OPEN) { got_password(""); return; }
    su_text_open("Password", join_ssid, 1, 63, got_password);
}

static void open_options(const char *ssid)
{
    snprintf(opt_ssid, sizeof opt_ssid, "%s", ssid);
    su_push(&su_page_netopt);
}

static void wifi_input(unsigned nav, int ch)
{
    (void)ch;
    int n = w_rows();
    int before = w_focus;
    int count = wifi_enabled() ? nnet : 0;
    if (su_list_input(&networks, nav, &w_focus, R_NETS, count, n)) {
        if (!(networks.active && (nav & SU_ALT))) return;
    }
    su_list_nav(nav, &w_focus, n);
    if ((before < R_NETS || before >= R_NETS + count) && w_focus >= R_NETS &&
        w_focus < R_NETS + count && networks.selected < count) w_focus = R_NETS + networks.selected;
    if (nav & SU_BACK) { su_pop(); return; }
    int net = w_focus >= R_NETS && w_focus < R_NETS + nnet ? w_focus - R_NETS : -1;
    const char *joined = wifi_joined_ssid();
    if ((nav & SU_ALT) && net >= 0 && (is_saved(nets[net].ssid) || !strcmp(joined, nets[net].ssid))) {
        open_options(nets[net].ssid);
        return;
    }
    if (!(nav & SU_OK)) return;
    note[0] = 0;
    if (w_focus == R_SWITCH) {
        wifi_set_enabled(!wifi_enabled());
        w_focus = 0; w_top = 0; nnet = 0;
    } else if (w_focus == R_COUNTRY) su_push(&su_page_country);
    else if (w_focus == R_SCAN) { if (wifi_scan_start() < 0) snprintf(note, sizeof note, "Wi-Fi isn't ready yet"); }
    else if (net >= 0) {
        if (joined[0] && !strcmp(joined, nets[net].ssid)) open_options(nets[net].ssid);
        else join(&nets[net]);
    } else su_text_open("Other network", "Network name (SSID)", 0, 32, got_ssid);
    su_dirty();
}

static unsigned wifi_sig(void)
{
    struct wifi_status st;
    wifi_status(&st);
    unsigned busy = (unsigned)wifi_scan_busy();
    static unsigned was_busy;
    if (was_busy && !busy) load_nets();     // a scan finished
    was_busy = busy;
    return (unsigned)st.state | busy << 4 | (unsigned)wifi_scan_count() << 5 | (unsigned)(wifi_rejoining()[0] != 0) << 11;
}

static int wifi_anim(void)
{
    struct wifi_status st;
    wifi_status(&st);
    return wifi_scan_busy() || st.state == WIFI_STARTING || st.state == WIFI_CONNECTING || wifi_rejoining()[0];
}

static const char *sec_name(int s)
{
    static const char *n[] = { "Open", "WEP", "WPA2", "WPA3", "WPA2/WPA3", "Enterprise" };
    return s >= 0 && s <= WIFI_SEC_ENTERPRISE ? n[s] : "";
}

static void status_card(struct surf *s, int y, long t)
{
    struct wifi_status st;
    wifi_status(&st);
    int x = SU_MX, w = SU_PW - 2 * SU_MX, h = 112;
    su_rrect(s, x, y, w, h, SU_ROW_R, SU_VOID);
    uint32_t dot = SU_MIST;
    char l1[80], l2[96];
    l2[0] = 0;
    const char *rj = wifi_rejoining();
    int keep_l2 = 0;                         // a line the last note mustn't replace
    switch (st.state) {
    case WIFI_CONNECTED:
        dot = SU_SUCCESS;
        snprintf(l1, sizeof l1, "Connected to %s", wifi_joined_ssid());
        break;
    case WIFI_CONNECTING:
        dot = SU_WARNING;
        snprintf(l1, sizeof l1, "%s %s", rj[0] ? "Reconnecting to" : "Connecting to", st.ssid[0] ? st.ssid : "network");
        break;
    case WIFI_READY: case WIFI_SCANNING:
        if (rj[0]) {
            dot = SU_WARNING;
            snprintf(l1, sizeof l1, "Reconnecting to %s...", rj);
            snprintf(l2, sizeof l2, "Lost the connection. Trying again.");
            keep_l2 = 1;
        } else if (st.auth_failed && st.ssid[0]) {
            dot = SU_ERROR;
            snprintf(l1, sizeof l1, "Couldn't join %s", st.ssid);
            snprintf(l2, sizeof l2, "Wrong password? Select it to enter it again.");
            keep_l2 = 1;
        } else {
            snprintf(l1, sizeof l1, "Not connected");
            snprintf(l2, sizeof l2, "Pick a network below.");
        }
        break;
    case WIFI_STARTING:
        dot = SU_WARNING;
        snprintf(l1, sizeof l1, "Starting Wi-Fi");
        break;
    case WIFI_NO_FIRMWARE:
        dot = SU_ERROR;
        snprintf(l1, sizeof l1, "Wi-Fi firmware missing");
        snprintf(l2, sizeof l2, "Connect with a network cable and update the system.");
        break;
    case WIFI_NO_HW:
        dot = SU_ERROR;
        snprintf(l1, sizeof l1, "No Wi-Fi hardware found");
        break;
    case WIFI_ERROR:
        dot = SU_ERROR;
        snprintf(l1, sizeof l1, "Wi-Fi stopped");
        snprintf(l2, sizeof l2, "%s", st.error);
        break;
    default:
        snprintf(l1, sizeof l1, "Wi-Fi is off");
        if (!wifi_enabled()) snprintf(l2, sizeof l2, "Turn it on to see networks.");
    }
    if (note[0] && !keep_l2) snprintf(l2, sizeof l2, "%s", note);
    su_rrect(s, x + 24, y + 30, 12, 12, 6, dot);
    su_text(s, &sysui_f_body, x + 48, y + 22, l1, SU_WHITE, x + w - 64);
    if (l2[0]) su_text(s, &sysui_f_small, x + 48, y + 64, l2, SU_MIST, x + w - 24);
    if (wifi_anim()) su_spinner(s, x + w - 36, y + 36, 12, t, SU_RASP_LIGHT);
}

static void net_row(struct surf *s, int y, const struct wifi_bss *b, int focused, int joined)
{
    int x = SU_MX, w = SU_PW - 2 * SU_MX;
    if (focused) su_focus_ring(s, x, y, w, SU_ROW_H, SU_ROW_R, SU_CARBON);
    su_rrect(s, x, y, w, SU_ROW_H, SU_ROW_R, focused ? SU_SLATE : SU_GRAPHITE);
    su_signal(s, x + 22, y + (SU_ROW_H - 20) / 2, b->rssi, SU_WHITE, SU_LINE);
    int right = x + w - 24;
    if (b->sec != WIFI_SEC_OPEN) { su_lock(s, right - 14, y + (SU_ROW_H - 18) / 2, SU_MIST); right -= 28; }
    const char *v = joined ? "Connected" : focused ? sec_name(b->sec) : is_saved(b->ssid) ? "Saved" : "";
    if (v[0]) {
        int vw = su_text_w(&sysui_f_small, v);
        su_text(s, &sysui_f_small, right - vw, y + (SU_ROW_H - sysui_f_small.line) / 2, v, joined ? SU_SUCCESS : SU_MIST, 0);
        right -= vw + 16;
    }
    su_text(s, &sysui_f_body, x + 66, y + (SU_ROW_H - sysui_f_body.line) / 2, b->ssid, SU_WHITE, right);
}

static void wifi_draw(struct surf *s, long t)
{
    su_header(s, "SYSTEM", "Wi-Fi");
    int y = SU_TOP;
    status_card(s, y, t);
    y += 112 + 28;

    // Scrolling list: keep the focused row visible.
    int area = s->h - 100 - y;               // above the hints
    int step = SU_ROW_H + SU_ROW_GAP;
    int vis = area / step - 1;               // one line for the NETWORKS label
    if (vis < 3) vis = 3;
    if (w_focus < w_top) w_top = w_focus;
    if (w_focus >= w_top + vis) w_top = w_focus - vis + 1;
    int n = w_rows();
    char cc[40];
    snprintf(cc, sizeof cc, "%s", wifi_country());
    const char *joined = wifi_joined_ssid();
    int on = wifi_enabled();
    for (int i = w_top; i < n && i < w_top + vis; i++) {
        int f = i == w_focus;
        if (i == R_SWITCH) y = su_row(s, y, "Wi-Fi", on ? "On" : "Off", f, 0);
        else if (i == R_COUNTRY) y = su_row(s, y, "Country", cc, f, 1);
        else if (i == R_SCAN) {
            y = su_row(s, y, wifi_scan_busy() ? "Scanning..." : "Scan again", 0, f, 0);
            struct wifi_status st;
            wifi_status(&st);
            const char *lbl = nnet ? "NETWORKS" : wifi_scan_busy() || st.state < WIFI_READY ? "" : "NO NETWORKS FOUND";
            su_text(s, &sysui_f_small, SU_MX + 4, y + 4, lbl, SU_MIST, 0);
            y += 36;
        } else if (i < R_NETS + nnet) {
            const struct wifi_bss *b = &nets[i - R_NETS];
            int first = w_top < R_NETS ? R_NETS : w_top;
            int end = w_top + vis < R_NETS + nnet ? w_top + vis : R_NETS + nnet;
            if (i == first && !networks.active && w_focus >= R_NETS && w_focus < R_NETS + nnet)
                su_list_outline(s, y, end - first);
            net_row(s, y, b, f && networks.active, joined[0] && !strcmp(joined, b->ssid));
            y += step;
        } else y = su_row(s, y, "Other network...", 0, f, 1);
    }
    if (w_top + vis < n) su_text(s, &sysui_f_small, SU_PW / 2 - 8, y - 6, "...", SU_MIST, 0);
    int fn = w_focus - R_NETS;
    int opts = on && fn >= 0 && fn < nnet && (is_saved(nets[fn].ssid) || !strcmp(joined, nets[fn].ssid));
    if (on && fn >= 0 && fn < nnet && !networks.active)
        su_hints(s, "[A|Enter] Browse list [B|Esc] Back");
    else if (networks.active)
        su_hints(s, opts ? "[A|Enter] Select [VIEW|Tab] Options [B|Esc] Leave list" : "[A|Enter] Select [B|Esc] Leave list");
    else su_hints(s, opts ? "[A|Enter] Select [VIEW|Tab] Options [B|Esc] Back" : "[A|Enter] Select [B|Esc] Back [Home|Home] Close");
}

const struct su_page su_page_wifi = { "Wi-Fi", wifi_enter, wifi_input, wifi_draw, wifi_sig, wifi_anim, 0 };

// ---- Network options page --------------------------------------------------------
// One remembered or connected network: [Disconnect] [Forget this network].
static int o_focus;
static int o_rows(int *has_dis, int *has_forget)
{
    *has_dis = !strcmp(wifi_joined_ssid(), opt_ssid);
    *has_forget = is_saved(opt_ssid);
    return *has_dis + *has_forget;
}

static void netopt_enter(void) { o_focus = 0; }

static void netopt_input(unsigned nav, int ch)
{
    (void)ch;
    int dis, fg, n = o_rows(&dis, &fg);
    su_list_nav(nav, &o_focus, n ? n : 1);
    if (nav & SU_BACK) { su_pop(); return; }
    if (!(nav & SU_OK) || !n) return;
    int row = dis ? o_focus : o_focus + 1;   // 0 disconnect, 1 forget
    if (row == 0) {
        wifi_leave();
        snprintf(note, sizeof note, "Disconnected from %s", opt_ssid);
    } else {
        if (!strcmp(wifi_joined_ssid(), opt_ssid)) wifi_leave();
        if (!strcmp(wifi_rejoining(), opt_ssid)) wifi_leave();     // stops the rejoin too
        wifi_store_forget(opt_ssid);
        snprintf(note, sizeof note, "Forgot %s", opt_ssid);
        nsaved = wifi_store_names(saved, MAXSAVED);
    }
    su_pop();
}

static unsigned netopt_sig(void)
{
    struct wifi_status st;
    wifi_status(&st);
    return (unsigned)st.state;
}

static void netopt_draw(struct surf *s, long t)
{
    (void)t;
    su_header(s, "WI-FI", opt_ssid);
    int dis, fg;
    o_rows(&dis, &fg);
    const char *st = dis ? "Connected." : "Saved on this console.";
    int y = su_para(s, &sysui_f_small, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 24, st, SU_MIST);
    y += 20;
    int i = 0;
    if (dis) y = su_row(s, y, "Disconnect", 0, o_focus == i++, 0);
    if (fg) y = su_row(s, y, "Forget this network", 0, o_focus == i++, 0);
    if (fg)
        su_para(s, &sysui_f_small, SU_MX, y + 8, SU_PW - 2 * SU_MX, 24,
                "Forgetting removes its saved key. You'll need the password to join again.", SU_MIST);
    su_hints(s, "[A|Enter] Choose [B|Esc] Back");
}

const struct su_page su_page_netopt = { "Network", netopt_enter, netopt_input, netopt_draw, netopt_sig, 0, 0 };

// ---- Country page ----------------------------------------------------------------
// The regulatory domain decides which channels and powers are legal. XX is
// the firmware's worldwide safe set (fewer channels, passive scan on some).
static const struct { const char cc[3]; const char *name; } countries[] = {
    { "XX", "Worldwide (safe)" },
    { "AU", "Australia" }, { "AT", "Austria" }, { "BE", "Belgium" }, { "BR", "Brazil" },
    { "CA", "Canada" }, { "CN", "China" }, { "CZ", "Czechia" }, { "DK", "Denmark" },
    { "FI", "Finland" }, { "FR", "France" }, { "DE", "Germany" }, { "GR", "Greece" },
    { "HK", "Hong Kong" }, { "IN", "India" }, { "IE", "Ireland" }, { "IL", "Israel" },
    { "IT", "Italy" }, { "JP", "Japan" }, { "KR", "South Korea" }, { "MX", "Mexico" },
    { "NL", "Netherlands" }, { "NZ", "New Zealand" }, { "NO", "Norway" }, { "PL", "Poland" },
    { "PT", "Portugal" }, { "SG", "Singapore" }, { "ZA", "South Africa" }, { "ES", "Spain" },
    { "SE", "Sweden" }, { "CH", "Switzerland" }, { "TW", "Taiwan" }, { "TR", "Turkey" },
    { "GB", "United Kingdom" }, { "US", "United States" },
};
#define NCOUNTRY ((int)(sizeof countries / sizeof countries[0]))
static int c_focus, c_top;

static void country_enter(void)
{
    countries_list = (struct su_list){0};
    c_focus = 0; c_top = 0;
    const char *cur = wifi_country();
    for (int i = 0; i < NCOUNTRY; i++) if (!strcmp(countries[i].cc, cur)) c_focus = i;
}

static void country_input(unsigned nav, int ch)
{
    (void)ch;
    if (su_list_input(&countries_list, nav, &c_focus, 0, NCOUNTRY, NCOUNTRY) &&
        !(countries_list.active && (nav & (SU_TAB_PREV | SU_TAB_NEXT)))) return;
    if (nav & (SU_TAB_PREV | SU_TAB_NEXT)) {  // page jumps on the bumpers
        c_focus += nav & SU_TAB_PREV ? -8 : 8;
        if (c_focus < 0) c_focus = 0;
        if (c_focus >= NCOUNTRY) c_focus = NCOUNTRY - 1;
        su_dirty();
    }
    if (nav & SU_BACK) { su_pop(); return; }
    if (nav & SU_OK) {
        wifi_set_country(countries[c_focus].cc);
        wifi_store_set_country(countries[c_focus].cc);   // kept in wifi.json for the next boot
        su_pop();
    }
}

static void country_draw(struct surf *s, long t)
{
    (void)t;
    su_header(s, "WI-FI", "Country");
    int y = su_para(s, &sysui_f_small, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 24,
                    "Channels and power follow your country's rules.", SU_MIST);
    y += 20;
    int step = SU_ROW_H + SU_ROW_GAP;
    int vis = (s->h - 100 - y) / step;
    if (c_focus < c_top) c_top = c_focus;
    if (c_focus >= c_top + vis) c_top = c_focus - vis + 1;
    const char *cur = wifi_country();
    if (!countries_list.active) su_list_outline(s, y, NCOUNTRY - c_top < vis ? NCOUNTRY - c_top : vis);
    for (int i = c_top; i < NCOUNTRY && i < c_top + vis; i++)
        y = su_row(s, y, countries[i].name, !strcmp(cur, countries[i].cc) ? "Current" : countries[i].cc,
                   countries_list.active && i == c_focus, 0);
    su_hints(s, countries_list.active ? "[A|Enter] Choose [B|Esc] Leave list [LR|Q E] Page" :
                                      "[A|Enter] Browse list [B|Esc] Back");
}

const struct su_page su_page_country = { "Country", country_enter, country_input, country_draw, 0, 0, 0 };
