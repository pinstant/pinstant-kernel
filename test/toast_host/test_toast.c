// test_toast.c - host test for src/kernel/toast.c (pure part). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "toast.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct toast_item mk(const char *app, const char *title, const char *body, int target, const char *arg)
{
    struct toast_item t;
    memset(&t, 0, sizeof t);
    snprintf(t.app_id, sizeof t.app_id, "%s", app);
    snprintf(t.title, sizeof t.title, "%s", title);
    snprintf(t.body, sizeof t.body, "%s", body);
    t.target = target;
    snprintf(t.arg, sizeof t.arg, "%s", arg);
    t.merged = 1;
    return t;
}

static void t_cfg(void)
{
    struct toast_cfg c;
    toast_cfg_parse(0, 0, &c);
    CHECK(!c.dnd && c.position == TOAST_TOP_RIGHT && c.n_muted == 0);
    const char *js = "{\"dnd\": true, \"muted\": [\"org.a\", \"org.b\"], \"position\": \"bottom-left\"}";
    toast_cfg_parse(js, strlen(js), &c);
    CHECK(c.dnd && c.position == TOAST_BOTTOM_LEFT && c.n_muted == 2 && !strcmp(c.muted[1], "org.b"));
    toast_cfg_parse("garbage", 7, &c);
    CHECK(!c.dnd && c.n_muted == 0);
}

static void t_routes(void)
{
    CHECK(toast_route_from_name("self") == TT_SELF);
    CHECK(toast_route_from_name("updates") == TT_UPDATES);
    CHECK(toast_route_from_name("downloads") == TT_DOWNLOADS);
    CHECK(toast_route_from_name("nope") == TT_NONE);
    CHECK(toast_route_from_name(0) == TT_NONE);
    CHECK(!strcmp(toast_route_name(TT_LIBRARY), "library"));
    CHECK(!strcmp(toast_route_name(TT_SELF), ""));
    for (int t = TT_LIBRARY; t < TT_COUNT; t++) CHECK(toast_route_from_name(toast_route_name(t)) == t);
}

static void t_rate(void)
{
    struct toast_state s;
    struct toast_cfg c;
    struct toast_item o;
    memset(&s, 0, sizeof s);
    toast_cfg_parse(0, 0, &c);
    uint64_t t0 = 1000000;
    struct toast_item a = mk("org.chat", "Chat", "Bob: hi", TT_SELF, "conv=bob");
    CHECK(toast_admit(&s, &c, &a, t0) == TOAST_QUEUED);
    // a burst inside 10 s: merged into one held toast
    struct toast_item b = mk("org.chat", "Chat", "Ann: yo", TT_SELF, "conv=ann");
    CHECK(toast_admit(&s, &c, &b, t0 + 1000000) == TOAST_MERGED);
    CHECK(toast_admit(&s, &c, &b, t0 + 2000000) == TOAST_MERGED);
    struct toast_item d = mk("org.chat", "Chat", "Cat: ok", TT_SELF, "conv=cat");
    CHECK(toast_admit(&s, &c, &d, t0 + 3000000) == TOAST_MERGED);
    // another app is not limited by it
    struct toast_item e = mk("org.timer", "Timer", "Time's up", TT_SELF, "alarm");
    CHECK(toast_admit(&s, &c, &e, t0 + 3000000) == TOAST_QUEUED);
    CHECK(s.qn == 2);
    CHECK(toast_pop(&s, &o) && !strcmp(o.body, "Bob: hi") && !strcmp(o.arg, "conv=bob"));
    CHECK(toast_pop(&s, &o) && !strcmp(o.app_id, "org.timer"));
    CHECK(!toast_pop(&s, &o));
    CHECK(toast_release(&s, t0 + 9000000) == 0);               // window not over
    CHECK(toast_release(&s, t0 + 10000000) == 1);
    CHECK(toast_pop(&s, &o) && o.merged == 3 && !strcmp(o.body, "3 new: Cat: ok") && !strcmp(o.arg, "conv=cat"));
    // the release opened a new window
    CHECK(toast_admit(&s, &c, &a, t0 + 11000000) == TOAST_MERGED);
    CHECK(toast_release(&s, t0 + 20000000) == 1);
    CHECK(toast_pop(&s, &o) && o.merged == 1 && !strcmp(o.body, "Bob: hi"));   // one held: unchanged text
    // the system is not rate-limited
    struct toast_item sy = mk("", "Update ready", "Restart to install", TT_UPDATES, "");
    for (int i = 0; i < 3; i++) CHECK(toast_admit(&s, &c, &sy, t0 + 30000000) == TOAST_QUEUED);
    CHECK(s.qn == 3);
}

static void t_dnd_mute(void)
{
    struct toast_state s;
    struct toast_cfg c;
    memset(&s, 0, sizeof s);
    const char *js = "{\"muted\": [\"org.chat\"]}";
    toast_cfg_parse(js, strlen(js), &c);
    struct toast_item a = mk("org.chat", "Chat", "x", TT_SELF, "");
    struct toast_item b = mk("org.timer", "Timer", "x", TT_SELF, "");
    struct toast_item sy = mk("", "Install finished", "x", TT_APP, "org.game");
    CHECK(toast_admit(&s, &c, &a, 1) == TOAST_DROPPED);
    CHECK(toast_admit(&s, &c, &b, 1) == TOAST_QUEUED);
    c.dnd = 1;
    CHECK(toast_admit(&s, &c, &b, 50000000) == TOAST_DROPPED);
    CHECK(toast_admit(&s, &c, &sy, 50000000) == TOAST_DROPPED);   // DND silences the system too
    // queue full
    c.dnd = 0;
    memset(&s, 0, sizeof s);
    for (int i = 0; i < TOAST_QMAX; i++) CHECK(toast_admit(&s, &c, &sy, 1) == TOAST_QUEUED);
    CHECK(toast_admit(&s, &c, &sy, 1) == TOAST_DROPPED);
}

static void t_slide(void)
{
    int x, sw = 1920, w = 440, rest = 1920 - 48 - 440;
    CHECK(toast_slide_x(0, 4000000, rest, w, sw, &x) && x == sw);   // starts fully off-screen right
    CHECK(toast_slide_x(125000, 4000000, rest, w, sw, &x) && x > rest && x < sw);
    CHECK(toast_slide_x(250000, 4000000, rest, w, sw, &x) && x == rest);
    CHECK(toast_slide_x(2000000, 4000000, rest, w, sw, &x) && x == rest);
    CHECK(toast_slide_x(3750000, 4000000, rest, w, sw, &x) && x == rest);
    CHECK(toast_slide_x(3999999, 4000000, rest, w, sw, &x) && x >= sw - 1);
    CHECK(!toast_slide_x(4000000, 4000000, rest, w, sw, &x));
    int prev = sw + 1;                                           // monotonic in
    for (uint64_t t = 0; t <= 250000; t += 16667) { toast_slide_x(t, 4000000, rest, w, sw, &x); CHECK(x <= prev); prev = x; }
}

static void t_home(void)
{
    struct toast_item self = mk("org.chat", "Chat", "Bob: hi", TT_SELF, "conv=bob");
    struct toast_item upd = mk("", "Update ready", "", TT_UPDATES, "");
    struct toast_item none = mk("org.chat", "Chat", "", TT_NONE, "");
    CHECK(toast_home_decide(&self, 0, 0) == TH_NONE);              // nothing on screen: normal Home
    CHECK(toast_home_decide(0, 1, 0) == TH_NONE);
    CHECK(toast_home_decide(&self, 1, 0) == TH_OPEN_MICRO);       // in a game: over the mini-dash
    CHECK(toast_home_decide(&self, 1, 1) == TH_OPEN_MICRO);       // on the dashboard too
    CHECK(toast_home_decide(&upd, 1, 1) == TH_ROUTE_NOW);         // dashboard in front: go there
    CHECK(toast_home_decide(&upd, 1, 0) == TH_ROUTE_OFFER);       // a game: offer, suspend on accept
    CHECK(toast_home_decide(&none, 1, 0) == TH_NONE);
    self.flags = TOAST_NO_OPEN;
    CHECK(toast_home_decide(&self, 1, 0) == TH_NONE);
    struct toast_item sysself = mk("", "x", "", TT_SELF, "");       // the system has no "self"
    CHECK(toast_home_decide(&sysself, 1, 0) == TH_NONE);
}

int main(void)
{
    t_cfg();
    t_routes();
    t_rate();
    t_dnd_mute();
    t_slide();
    t_home();
    printf(fails ? "toast host: %d FAILED\n" : "toast host: all pass\n", fails);
    return fails != 0;
}
