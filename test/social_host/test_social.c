// test_social.c - the SOC1 state (social.c) on the host: run.py.
#include <stdio.h>
#include <string.h>
#include "../../src/kernel/social.h"
#include "../../src/kernel/pin_abi.h"

static int fails;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } } while (0)
#define S 1000000ull

static struct pin_social_friend fr(const char *name, uint32_t state, const char *game, const char *detail)
{
    struct pin_social_friend f;
    memset(&f, 0, sizeof f);
    strcpy(f.name, name); strcpy(f.shown, name);
    f.state = state;
    strcpy(f.game, game); strcpy(f.detail, detail);
    return f;
}
static struct pin_social_invite inv(const char *id, const char *from, const char *game, const char *data)
{
    struct pin_social_invite v;
    memset(&v, 0, sizeof v);
    strcpy(v.id, id); strcpy(v.from, from); strcpy(v.game, game);
    v.len = (uint32_t)strlen(data); memcpy(v.data, data, v.len);
    return v;
}

int main(void)
{
    struct pin_social_friend out[4];
    uint32_t g0, g1;
    social_reset();
    CHECK(social_status(&g0) == PIN_SOCIAL_S_NONE && social_friends(out, 4) == 0, "nothing until the app publishes");
    CHECK(social_invite("org.x.kart", "ann", "r", 1) == PIN_E_NOTCONN, "no invites before the app ran");

    struct pin_social_friend list[3] = { fr("ann", PIN_SOCIAL_PLAYING, "org.x.kart", "Lap 2"), fr("bob", PIN_SOCIAL_ONLINE, "", ""),
                                         fr("cy", PIN_SOCIAL_OFFLINE, "", "") };
    strcpy(list[1].shown, "Bob\x07\nB");
    list[2].state = 99;
    CHECK(social_publish(PIN_SOCIAL_S_READY, list, 3) == 0, "publish");
    CHECK(social_status(&g1) == PIN_SOCIAL_S_READY && g1 != g0, "ready, generation moved");
    CHECK(social_friends(out, 2) == 3 && !strcmp(out[0].name, "ann") && !strcmp(out[0].detail, "Lap 2") && !strcmp(out[1].name, "bob"),
          "friends: count of all, copies max");
    CHECK(!strcmp(out[1].shown, "Bob  B"), "control characters cleaned");
    social_friends(out, 3);
    CHECK(out[2].state == PIN_SOCIAL_ONLINE, "unknown state clamped");
    social_publish(PIN_SOCIAL_S_READY, list, 3);
    social_status(&g0);
    CHECK(g0 == g1, "same list: generation unchanged");

    // the playing line belongs to one game
    social_set_detail("org.x.kart", "Lap 3 of 3\x01");
    char d[PIN_SOCIAL_TITLE];
    CHECK(social_detail("org.x.kart", d) > 0 && !strcmp(d, "Lap 3 of 3 "), "detail for its game");
    CHECK(social_detail("org.x.other", d) == 0 && !d[0], "not for another game");
    char longer[200]; memset(longer, 'x', sizeof longer); longer[199] = 0;
    social_set_detail("org.x.kart", longer);
    CHECK(social_detail("org.x.kart", d) == PIN_SOCIAL_TITLE - 1, "cut to 63 bytes");
    social_game_started("org.x.kart");
    CHECK(social_detail("org.x.kart", d) == 0, "a new run starts without a line");

    // outgoing invites: friends only, bounded, newest per friend wins
    CHECK(social_invite("org.x.kart", "zed", "r", 1) == PIN_E_NOENT, "not a friend");
    CHECK(social_invite("org.x.kart", "ann", "x", PIN_SOCIAL_DATA + 1) == PIN_E_INVAL, "data too big");
    CHECK(social_invite("org.x.kart", "ann", "room1", 5) == 0 && social_invite("org.x.kart", "ann", "room2", 5) == 0, "two to ann");
    CHECK(social_invite("org.x.kart", "bob", 0, 0) == 0, "no data is fine");
    struct pin_social_outgoing o;
    CHECK(social_outgoing_take(&o) == 1 && !strcmp(o.to, "ann") && o.len == 5 && !memcmp(o.data, "room2", 5) && !strcmp(o.game, "org.x.kart"),
          "one for ann, the newer");
    CHECK(social_outgoing_take(&o) == 1 && !strcmp(o.to, "bob") && o.len == 0, "then bob");
    CHECK(social_outgoing_take(&o) == 0, "queue empty");
    for (int i = 0; i < SOCIAL_OUT_MAX; i++) social_invite(i % 2 ? "org.x.a" : "org.x.b", i < 4 ? "ann" : (i < 6 ? "bob" : "cy"), "", 0);
    int full = 0;
    for (int i = 0; i < 20; i++) { char gid[32]; snprintf(gid, sizeof gid, "org.g%d", i); if (social_invite(gid, "ann", "", 0) == PIN_E_AGAIN) full = 1; }
    CHECK(full, "queue fills: AGAIN");
    while (social_outgoing_take(&o)) {}

    // incoming: delivered once, to the right game, oldest first, expiring
    struct pin_social_invite a = inv("i1", "ann", "org.x.kart", "room=1"), b = inv("i2", "bob", "org.x.kart", "room=2"),
                             c = inv("i3", "ann", "org.x.other", "z"), got;
    uint64_t t = 100 * S;
    social_status(&g0);
    CHECK(social_deliver(&a, t) == 0 && social_deliver(&b, t + S) == 0 && social_deliver(&c, t) == 0, "deliver three");
    social_status(&g1);
    CHECK(g1 != g0, "delivery moves the generation");
    CHECK(social_deliver(&a, t + 2 * S) == PIN_E_EXIST, "the same id twice: no");
    CHECK(social_invite_take("org.x.nothing", &got, t) == 0, "nothing for another game");
    CHECK(social_invite_take("org.x.kart", &got, t + 3 * S) == 1 && !strcmp(got.id, "i1") && got.len == 6 && !memcmp(got.data, "room=1", 6),
          "oldest first");
    CHECK(social_invite_take("org.x.kart", &got, t + 3 * S) == 1 && !strcmp(got.id, "i2"), "then the next");
    CHECK(social_invite_take("org.x.kart", &got, t + 3 * S) == 0, "then none");
    CHECK(social_deliver(&a, t + 4 * S) == PIN_E_EXIST, "taken ids are not delivered again");
    char id[32];
    CHECK(social_taken_take(id) == 1 && !strcmp(id, "i1") && social_taken_take(id) == 1 && !strcmp(id, "i2") && social_taken_take(id) == 0,
          "taken ids for the app to tell the store");
    CHECK(social_invite_take("org.x.other", &got, t + SOCIAL_INVITE_TTL_US + S) == 0, "expired after 10 minutes");
    struct pin_social_invite bad = inv("", "ann", "org.x.kart", "");
    CHECK(social_deliver(&bad, t) == PIN_E_INVAL, "no id: refused");
    for (int i = 0; i < PIN_SOCIAL_INVITES_MAX + 3; i++) {
        char iid[16]; snprintf(iid, sizeof iid, "f%d", i);
        struct pin_social_invite v = inv(iid, "ann", "org.x.kart", "");
        CHECK(social_deliver(&v, t + (uint64_t)i * S) == 0, "full inbox: oldest replaced");
    }
    int n = 0; char first[32] = "";
    while (social_invite_take("org.x.kart", &got, t + 20 * S)) { if (!n) strcpy(first, got.id); n++; }
    CHECK(n == PIN_SOCIAL_INVITES_MAX && !strcmp(first, "f3"), "inbox keeps the newest 8");

    // accepting an invite (launch from an invite)
    {
        social_reset();
        char g[PIN_SOCIAL_GAME];
        struct pin_social_invite a = inv("acc1", "ann", "org.x.kart", "room 7");
        a.flags = PIN_SOCIAL_INV_ACCEPTED;                        // the app can't pre-flag it
        CHECK(social_deliver(&a, t) == 0, "deliver");
        CHECK(social_accept("nope", g, t) == PIN_E_GONE && social_accept("", g, t) == PIN_E_GONE, "unknown id");
        uint32_t g0; social_status(&g0);
        CHECK(social_accept("acc1", g, t + 500 * S) == 0 && !strcmp(g, "org.x.kart"), "accepted: its game");
        uint32_t g1; social_status(&g1);
        CHECK(g1 != g0, "generation moves");
        CHECK(social_invite_take("org.x.kart", &got, t + 1000 * S) == 1 && (got.flags & PIN_SOCIAL_INV_ACCEPTED) &&
              !strcmp(got.id, "acc1"), "the game sees ACCEPTED (and the TTL restarted at accept)");
        struct pin_social_invite b = inv("acc2", "ann", "org.x.kart", "");
        social_deliver(&b, t);
        CHECK(social_invite_take("org.x.kart", &got, t) == 1 && got.flags == 0, "not accepted: no flag");
        struct pin_social_invite c = inv("acc3", "ann", "org.x.kart", "");
        social_deliver(&c, t);
        CHECK(social_accept("acc3", g, t + 700 * S) == PIN_E_GONE, "expired: gone");
    }

    // matchmaking tokens
    {
        social_reset();
        char g[PIN_SOCIAL_GAME], h[96];
        struct pin_social_mm o, in;
        CHECK(sizeof(struct pin_social_mm) == 256, "mm layout");
        CHECK(social_mm_get("org.x.kart", &o, t) == PIN_E_NOTCONN, "signed out / no app: NOTCONN");
        social_publish(PIN_SOCIAL_S_READY, 0, 0);
        CHECK(social_mm_wanted(g) == 0, "nobody asked");
        CHECK(social_mm_get("org.x.kart", &o, t) == 0 && social_mm_wanted(g) == 1 && !strcmp(g, "org.x.kart") &&
              social_mm_wanted(g) == 0, "asked once: the app is told once");
        const char *T = "mm_abcdefghijklmnopqrstuvwxyz0123456789-_";
#define MMPUT(tk, url, ttl) (memset(&in, 0, sizeof in), snprintf(in.tok, sizeof in.tok, "%s", tk), \
                             snprintf(in.store, sizeof in.store, "%s", url), social_mm_put("org.x.kart", &in, ttl, t))
        CHECK(MMPUT(T, "http://store.example", 3600) == PIN_E_INVAL, "https only");
        CHECK(MMPUT("mm_short", "https://store.example", 3600) == PIN_E_INVAL, "bad token");
        CHECK(MMPUT("mm_has space in it!!", "https://store.example", 3600) == PIN_E_INVAL, "bad chars");
        CHECK(MMPUT(T, "https://store.example", 10) == PIN_E_INVAL, "ttl too short");
        memset(&in, 0, sizeof in); snprintf(in.tok, sizeof in.tok, "%s", T); snprintf(in.store, sizeof in.store, "https://x.example");
        in.n_stun = 5;
        CHECK(social_mm_put("org.x.kart", &in, 3600, t) == PIN_E_INVAL, "too many STUN servers");
        in.n_stun = 1;
        CHECK(social_mm_put("org.x.kart", &in, 3600, t) == PIN_E_INVAL, "a STUN server without an address");
        CHECK(MMPUT(T, "https://Store.Example:8443/x", 3600) == 0, "put");
        CHECK(social_mm_get("org.x.kart", &o, t + 10 * S) == 1 && !strcmp(o.tok, T) && !strcmp(o.store, "https://Store.Example:8443/x"), "get");
        CHECK(social_mm_get("org.x.other", &o, t) == 0, "another game: not its token");
        social_mm_host("org.x.kart", h);
        CHECK(!strcmp(h, "store.example"), "host: lower case, no port or path");
        social_mm_host("org.x.other", h);
        CHECK(!h[0], "no host for another game");
        CHECK(social_mm_get("org.x.kart", &o, t + 3550 * S) == 0, "under a minute left: asks again");
        social_game_started("org.x.kart");
        CHECK(social_mm_get("org.x.kart", &o, t + 10 * S) == 1, "the same game again keeps it");
        social_game_started("org.x.other");
        social_mm_host("org.x.kart", h);
        CHECK(social_mm_get("org.x.kart", &o, t + 10 * S) == 0 && !h[0], "another game started: gone");
    }

    // signing out clears friends and the outbox
    social_invite("org.x.kart", "ann", "", 0);
    social_publish(PIN_SOCIAL_S_SIGNED_OUT, 0, 0);
    CHECK(social_status(0) == PIN_SOCIAL_S_SIGNED_OUT && social_friends(out, 4) == 0 && social_outgoing_take(&o) == 0, "signed out");
    CHECK(social_publish(7, 0, 0) == PIN_E_INVAL, "bad status");

    printf(fails ? "%d FAILED\n" : "social: all passed\n", fails);
    return fails != 0;
}
