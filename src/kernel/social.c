// social.c - SOC1: friends, the "playing" line and invites, kept in kernel
// RAM between the Social microapp (which talks to the store) and games
// (which never see the network or the account). docs/social.md.
#include "social.h"
#include <string.h>
#ifdef HOST
#include <stdio.h>
#endif
#include "pin_abi.h"

// The Social app's tick (a background program, on a worker core) and the foreground (games, the dashboard) use this state at once.
// One IRQ-masked lock around every entry (the kernel's social_irq_save; the
// host tests' default does nothing). Internal callers use the _l bodies.
__attribute__((weak)) uint64_t social_irq_save(void) { return 0; }
__attribute__((weak)) void social_irq_restore(uint64_t f) { (void)f; }
static uint32_t social_flag;
static uint64_t social_lock(void)
{
    uint64_t f = social_irq_save();
    while (__atomic_exchange_n(&social_flag, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&social_flag, __ATOMIC_RELAXED)) { }
    return f;
}
static void social_unlock(uint64_t f)
{
    __atomic_store_n(&social_flag, 0, __ATOMIC_RELEASE);
    social_irq_restore(f);
}
static void social_reset_l(void);
static int social_status_l(uint32_t *generation);
static int social_friends_l(struct pin_social_friend *out, uint32_t max);
static int social_publish_l(uint32_t status, const struct pin_social_friend *list, uint32_t n);
static int social_set_detail_l(const char *game, const char *text);
static int social_detail_l(const char *game, char detail[PIN_SOCIAL_TITLE]);
static void social_game_started_l(const char *game);
static int social_mm_get_l(const char *game, struct pin_social_mm *out, uint64_t now_us);
static int social_mm_wanted_l(char game[PIN_SOCIAL_GAME]);
static int social_mm_put_l(const char *game, const struct pin_social_mm *in, uint32_t ttl_s, uint64_t now_us);
static int social_mm_host_l(const char *game, char host[96]);
static int social_invite_l(const char *game, const char *name, const void *data, uint32_t len);
static int social_outgoing_take_l(struct pin_social_outgoing *out);
static int social_deliver_l(const struct pin_social_invite *in, uint64_t now_us);
static int social_invite_take_l(const char *game, struct pin_social_invite *out, uint64_t now_us);
static int social_accept_l(const char *id, char game[PIN_SOCIAL_GAME], uint64_t now_us);
static int social_taken_take_l(char id[32]);

static struct {
    uint32_t status, gen;
    uint32_t n;
    struct pin_social_friend f[PIN_SOCIAL_FRIENDS_MAX];
    char detail_game[PIN_SOCIAL_GAME], detail[PIN_SOCIAL_TITLE];
    struct pin_social_outgoing out[SOCIAL_OUT_MAX];
    uint32_t out_n;
    struct { struct pin_social_invite in; uint64_t expires; int used; } inbox[PIN_SOCIAL_INVITES_MAX];
    char seen[32][32];                       // ids already delivered: a later pulse doesn't hand them out again
    uint32_t seen_next;
    char taken[PIN_SOCIAL_INVITES_MAX][32];  // ids games took, for the app to tell the store
    uint32_t taken_n;
    char mm_game[PIN_SOCIAL_GAME];
    struct pin_social_mm mm;
    uint64_t mm_exp;
    char mm_want[PIN_SOCIAL_GAME];           // a game asked; the app hasn't taken it yet
} S;

static void cpy(char *d, const char *s, size_t cap)    // bounded, always NUL-terminated
{
    size_t n = 0;
    if (s) while (n + 1 < cap && s[n]) n++;
    memcpy(d, s ? s : "", n);
    memset(d + n, 0, cap - n);
}
static void clean(char *s, size_t cap)                  // control characters out, terminated
{
    s[cap - 1] = 0;
    for (size_t i = 0; s[i]; i++) if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f) s[i] = ' ';
}
static int is_friend(const char *name)
{
    for (uint32_t i = 0; i < S.n; i++) if (!strcmp(S.f[i].name, name)) return 1;
    return 0;
}

static void social_reset_l(void) { memset(&S, 0, sizeof S); }

static int social_status_l(uint32_t *generation)
{
    if (generation) *generation = S.gen;
    return (int)S.status;
}

static int social_friends_l(struct pin_social_friend *out, uint32_t max)
{
    if (S.status != PIN_SOCIAL_S_READY) return 0;
    for (uint32_t i = 0; i < S.n && i < max; i++) out[i] = S.f[i];
    return (int)S.n;
}

static int social_publish_l(uint32_t status, const struct pin_social_friend *list, uint32_t n)
{
    if (status > PIN_SOCIAL_S_READY || (n && !list)) return PIN_E_INVAL;
    if (status != PIN_SOCIAL_S_READY) n = 0;
    if (n > PIN_SOCIAL_FRIENDS_MAX) n = PIN_SOCIAL_FRIENDS_MAX;
    int same = status == S.status && n == S.n;
    for (uint32_t i = 0; i < n; i++) {
        struct pin_social_friend f = list[i];
        clean(f.name, sizeof f.name); clean(f.shown, sizeof f.shown); clean(f.game, sizeof f.game);
        clean(f.game_title, sizeof f.game_title); clean(f.detail, sizeof f.detail);
        if (f.state > PIN_SOCIAL_PLAYING) f.state = PIN_SOCIAL_ONLINE;
        f.flags = 0;
        if (same && memcmp(&S.f[i], &f, sizeof f)) same = 0;
        S.f[i] = f;
    }
    S.n = n;
    S.status = status;
    if (status != PIN_SOCIAL_S_READY) S.out_n = 0;      // signed out: nothing to send as anyone
    if (!same) S.gen++;
    return 0;
}

static int social_set_detail_l(const char *game, const char *text)
{
    cpy(S.detail_game, game, sizeof S.detail_game);
    cpy(S.detail, text, sizeof S.detail);
    clean(S.detail, sizeof S.detail);
    return 0;
}

static int social_detail_l(const char *game, char detail[PIN_SOCIAL_TITLE])
{
    if (!game || !*game || strcmp(S.detail_game, game)) { detail[0] = 0; return 0; }
    cpy(detail, S.detail, PIN_SOCIAL_TITLE);
    return (int)strlen(detail);
}

static void social_game_started_l(const char *game)
{
    S.detail_game[0] = S.detail[0] = 0;
    if (!game || strcmp(game, S.mm_game)) { S.mm_game[0] = 0; memset(&S.mm, 0, sizeof S.mm); S.mm_exp = 0; }   // another game: not its token
}

#define MM_MARGIN_US (60ull * 1000000ull)
static int social_mm_get_l(const char *game, struct pin_social_mm *out, uint64_t now_us)
{
    if (!game || !game[0]) return PIN_E_INVAL;
    if (S.status != PIN_SOCIAL_S_READY) return PIN_E_NOTCONN;
    if (!strcmp(S.mm_game, game) && S.mm.tok[0] && S.mm_exp > now_us + MM_MARGIN_US) {
        *out = S.mm;
        return 1;
    }
    cpy(S.mm_want, game, sizeof S.mm_want);
    return 0;
}

static int social_mm_wanted_l(char game[PIN_SOCIAL_GAME])
{
    if (!S.mm_want[0]) return 0;
    cpy(game, S.mm_want, PIN_SOCIAL_GAME);
    S.mm_want[0] = 0;
    return 1;
}

static int tok_ok(const char *t)
{
    size_t n = 0;
    for (; t[n]; n++) {
        char c = t[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return n >= 16 && n < PIN_SOCIAL_MMTOK;
}

// "https://host[:port][/...]" -> host (lower case); 0, or -1 if not https / bad
static int url_host(const char *u, char host[96])
{
    if (strncmp(u, "https://", 8)) return -1;
    const char *h = u + 8;
    size_t n = 0;
    while (h[n] && h[n] != '/' && h[n] != ':' && h[n] != '?' && h[n] != '#') {
        char c = h[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-') || n + 1 >= 96) return -1;
        host[n++] = c;
    }
    host[n] = 0;
    return n ? 0 : -1;
}

static int social_mm_put_l(const char *game, const struct pin_social_mm *in, uint32_t ttl_s, uint64_t now_us)
{
    char h[96];
    if (!game || !game[0] || !in) return PIN_E_INVAL;
    struct pin_social_mm v = *in;
    v.tok[PIN_SOCIAL_MMTOK - 1] = v.store[PIN_SOCIAL_URL - 1] = 0;
    if (!tok_ok(v.tok) || url_host(v.store, h) || ttl_s < 60 || ttl_s > 86400 || v.n_stun > PIN_SOCIAL_STUN_MAX) return PIN_E_INVAL;
    for (uint32_t i = 0; i < v.n_stun; i++) if (!v.stun_ip[i] || !v.stun_port[i]) return PIN_E_INVAL;
    v.reserved = 0;
    cpy(S.mm_game, game, sizeof S.mm_game);
    S.mm = v;
    S.mm_exp = now_us + (uint64_t)ttl_s * 1000000ull;
    S.gen++;
    return 0;
}

static int social_mm_host_l(const char *game, char host[96])
{
    host[0] = 0;
    if (!game || strcmp(game, S.mm_game) || !S.mm.store[0]) return 0;
    if (url_host(S.mm.store, host)) host[0] = 0;
    return 0;
}

static int social_invite_l(const char *game, const char *name, const void *data, uint32_t len)
{
    if (!name || len > PIN_SOCIAL_DATA || (len && !data)) return PIN_E_INVAL;
    if (S.status != PIN_SOCIAL_S_READY) return PIN_E_NOTCONN;
    char nm[PIN_SOCIAL_NAME];
    cpy(nm, name, sizeof nm);
    if (!is_friend(nm)) return PIN_E_NOENT;
    struct pin_social_outgoing *o = 0;
    for (uint32_t i = 0; i < S.out_n; i++)              // the same friend again: the newer one wins
        if (!strcmp(S.out[i].to, nm) && !strcmp(S.out[i].game, game)) o = &S.out[i];
    if (!o) {
        if (S.out_n >= SOCIAL_OUT_MAX) return PIN_E_AGAIN;
        o = &S.out[S.out_n++];
    }
    memset(o, 0, sizeof *o);
    cpy(o->to, nm, sizeof o->to);
    cpy(o->game, game, sizeof o->game);
    o->len = len;
    if (len) memcpy(o->data, data, len);
    return 0;
}

static int social_outgoing_take_l(struct pin_social_outgoing *out)
{
    if (!S.out_n) return 0;
    *out = S.out[0];
    memmove(&S.out[0], &S.out[1], (S.out_n - 1) * sizeof S.out[0]);
    S.out_n--;
    return 1;
}

static int social_deliver_l(const struct pin_social_invite *in, uint64_t now_us)
{
    if (!in || in->len > PIN_SOCIAL_DATA) return PIN_E_INVAL;
    char id[32];
    cpy(id, in->id, sizeof id);
    if (!id[0] || !in->game[0]) return PIN_E_INVAL;
    for (uint32_t i = 0; i < 32; i++) if (!strcmp(S.seen[i], id)) return PIN_E_EXIST;
    int slot = -1;
    uint64_t oldest = ~0ull;
    for (int i = 0; i < PIN_SOCIAL_INVITES_MAX; i++) {
        if (!S.inbox[i].used || S.inbox[i].expires <= now_us) { slot = i; break; }
        if (S.inbox[i].expires < oldest) { oldest = S.inbox[i].expires; slot = i; }   // full: the oldest goes
    }
    struct pin_social_invite v = *in;
    cpy(v.id, id, sizeof v.id);
    clean(v.from, sizeof v.from); clean(v.from_shown, sizeof v.from_shown); clean(v.game, sizeof v.game);
    v.flags = 0;                             // only social_accept sets ACCEPTED
    S.inbox[slot].in = v;
    S.inbox[slot].expires = now_us + SOCIAL_INVITE_TTL_US;
    S.inbox[slot].used = 1;
    cpy(S.seen[S.seen_next++ % 32], id, 32);
    S.gen++;
    return 0;
}

static int social_invite_take_l(const char *game, struct pin_social_invite *out, uint64_t now_us)
{
    int best = -1;
    for (int i = 0; i < PIN_SOCIAL_INVITES_MAX; i++) {
        if (!S.inbox[i].used) continue;
        if (S.inbox[i].expires <= now_us) { S.inbox[i].used = 0; continue; }
        if (strcmp(S.inbox[i].in.game, game)) continue;
        if (best < 0 || S.inbox[i].expires < S.inbox[best].expires) best = i;   // oldest first
    }
    if (best < 0) return 0;
    *out = S.inbox[best].in;
    S.inbox[best].used = 0;
    if (S.taken_n < PIN_SOCIAL_INVITES_MAX) cpy(S.taken[S.taken_n++], out->id, 32);
    S.gen++;
    return 1;
}

static int social_accept_l(const char *id, char game[PIN_SOCIAL_GAME], uint64_t now_us)
{
    if (!id || !id[0]) return PIN_E_GONE;
    for (int i = 0; i < PIN_SOCIAL_INVITES_MAX; i++) {
        if (!S.inbox[i].used || strncmp(S.inbox[i].in.id, id, 32)) continue;
        if (S.inbox[i].expires <= now_us) { S.inbox[i].used = 0; return PIN_E_GONE; }
        S.inbox[i].in.flags |= PIN_SOCIAL_INV_ACCEPTED;
        S.inbox[i].expires = now_us + SOCIAL_INVITE_TTL_US;   // the game may take a while to start
        cpy(game, S.inbox[i].in.game, PIN_SOCIAL_GAME);
        S.gen++;                                              // a running game notices
        return 0;
    }
    return PIN_E_GONE;
}

static int social_taken_take_l(char id[32])
{
    if (!S.taken_n) return 0;
    memcpy(id, S.taken[0], 32);
    memmove(&S.taken[0], &S.taken[1], (S.taken_n - 1) * sizeof S.taken[0]);
    S.taken_n--;
    return 1;
}

// ---- the locked entries ----
void social_reset(void)
{
    uint64_t f = social_lock();
    social_reset_l();
    social_unlock(f);
}
int social_status(uint32_t *generation)
{
    uint64_t f = social_lock();
    int r = social_status_l(generation);
    social_unlock(f);
    return r;
}
int social_friends(struct pin_social_friend *out, uint32_t max)
{
    uint64_t f = social_lock();
    int r = social_friends_l(out, max);
    social_unlock(f);
    return r;
}
int social_publish(uint32_t status, const struct pin_social_friend *list, uint32_t n)
{
    uint64_t f = social_lock();
    int r = social_publish_l(status, list, n);
    social_unlock(f);
    return r;
}
int social_set_detail(const char *game, const char *text)
{
    uint64_t f = social_lock();
    int r = social_set_detail_l(game, text);
    social_unlock(f);
    return r;
}
int social_detail(const char *game, char detail[PIN_SOCIAL_TITLE])
{
    uint64_t f = social_lock();
    int r = social_detail_l(game, detail);
    social_unlock(f);
    return r;
}
void social_game_started(const char *game)
{
    uint64_t f = social_lock();
    social_game_started_l(game);
    social_unlock(f);
}
int social_mm_get(const char *game, struct pin_social_mm *out, uint64_t now_us)
{
    uint64_t f = social_lock();
    int r = social_mm_get_l(game, out, now_us);
    social_unlock(f);
    return r;
}
int social_mm_wanted(char game[PIN_SOCIAL_GAME])
{
    uint64_t f = social_lock();
    int r = social_mm_wanted_l(game);
    social_unlock(f);
    return r;
}
int social_mm_put(const char *game, const struct pin_social_mm *in, uint32_t ttl_s, uint64_t now_us)
{
    uint64_t f = social_lock();
    int r = social_mm_put_l(game, in, ttl_s, now_us);
    social_unlock(f);
    return r;
}
int social_mm_host(const char *game, char host[96])
{
    uint64_t f = social_lock();
    int r = social_mm_host_l(game, host);
    social_unlock(f);
    return r;
}
int social_invite(const char *game, const char *name, const void *data, uint32_t len)
{
    uint64_t f = social_lock();
    int r = social_invite_l(game, name, data, len);
    social_unlock(f);
    return r;
}
int social_outgoing_take(struct pin_social_outgoing *out)
{
    uint64_t f = social_lock();
    int r = social_outgoing_take_l(out);
    social_unlock(f);
    return r;
}
int social_deliver(const struct pin_social_invite *in, uint64_t now_us)
{
    uint64_t f = social_lock();
    int r = social_deliver_l(in, now_us);
    social_unlock(f);
    return r;
}
int social_invite_take(const char *game, struct pin_social_invite *out, uint64_t now_us)
{
    uint64_t f = social_lock();
    int r = social_invite_take_l(game, out, now_us);
    social_unlock(f);
    return r;
}
int social_accept(const char *id, char game[PIN_SOCIAL_GAME], uint64_t now_us)
{
    uint64_t f = social_lock();
    int r = social_accept_l(id, game, now_us);
    social_unlock(f);
    return r;
}
int social_taken_take(char id[32])
{
    uint64_t f = social_lock();
    int r = social_taken_take_l(id);
    social_unlock(f);
    return r;
}
