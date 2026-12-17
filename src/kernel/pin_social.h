/* Pinstant social, optional SOC1 side table. SPDX-License-Identifier: MIT
 *
 * Friends, the "playing" line and game invites for games, without network
 * access or the player's store sign-in: the Social microapp (in the
 * mini-dash, org.pinstant.micro.social) talks to the store and keeps this
 * table up to date; games only read and queue. An OS without the table
 * returns NULL from get_abi(PIN_SOCIAL_ABI, ...): use the SDK's
 * pin_social.h wrappers, which then return PIN_E_NOSYS ("unsupported").
 * Same file as the SDK's include/pinstant/pin_social.h ABI part. */
#ifndef PIN_SOCIAL_ABI_H
#define PIN_SOCIAL_ABI_H
#include <stdint.h>
#define PIN_SOCIAL_ABI 0x534f4331u /* SOC1 */

#define PIN_SOCIAL_NAME   32   /* user name, NUL-terminated */
#define PIN_SOCIAL_SHOWN  48   /* display name (UTF-8) */
#define PIN_SOCIAL_GAME   72   /* game id (= a prog id) */
#define PIN_SOCIAL_TITLE  64   /* game title / "playing" line (UTF-8) */
#define PIN_SOCIAL_DATA  256   /* invite join data, bytes */
#define PIN_SOCIAL_FRIENDS_MAX 100
#define PIN_SOCIAL_INVITES_MAX 8
#define PIN_SOCIAL_MMTOK  96   /* matchmaking token, NUL-terminated */
#define PIN_SOCIAL_URL   128   /* a store's base URL, "https://..." */

/* status() */
#define PIN_SOCIAL_S_NONE       0   /* nothing yet: the Social app has not run (or the store is unreachable) */
#define PIN_SOCIAL_S_SIGNED_OUT 1   /* no store account on this console */
#define PIN_SOCIAL_S_READY      2   /* friends list is current (within a minute or so) */

/* friend.state */
#define PIN_SOCIAL_OFFLINE 0
#define PIN_SOCIAL_ONLINE  1        /* on a console or the store website */
#define PIN_SOCIAL_AWAY    2        /* online but idle */
#define PIN_SOCIAL_PLAYING 3        /* game / detail say what */

struct pin_social_friend {          /* 288 bytes */
    char     name[PIN_SOCIAL_NAME];
    char     shown[PIN_SOCIAL_SHOWN];
    uint32_t state, flags;          /* PIN_SOCIAL_*; flags reserved (0) */
    char     game[PIN_SOCIAL_GAME];         /* id of what they play, "" */
    char     game_title[PIN_SOCIAL_TITLE];  /* its title, "" */
    char     detail[PIN_SOCIAL_TITLE];      /* the line that game set, "" */
};

struct pin_social_invite {          /* 448 bytes */
    char     id[32];                /* server id, opaque */
    char     from[PIN_SOCIAL_NAME];
    char     from_shown[PIN_SOCIAL_SHOWN];
    char     game[PIN_SOCIAL_GAME];
    uint32_t len;                   /* bytes of data */
    uint32_t flags;                 /* PIN_SOCIAL_INV_* (was reserved, 0) */
    uint8_t  data[PIN_SOCIAL_DATA];
};
/* The player accepted this invite in the Social app, which started (or
 * resumed) the game for it: join straight away, don't ask again. */
#define PIN_SOCIAL_INV_ACCEPTED 1u

/* A "multiplayer" game's matchmaking access (mm_token / mm_put). STUN
 * servers come resolved: the game may only resolve its store's name. */
#define PIN_SOCIAL_STUN_MAX 4
struct pin_social_mm {              /* 256 bytes */
    char     tok[PIN_SOCIAL_MMTOK];         /* "mm_..." */
    char     store[PIN_SOCIAL_URL];         /* "https://host[:port]" the token is for */
    uint32_t stun_ip[PIN_SOCIAL_STUN_MAX];  /* IPv4, network byte order */
    uint16_t stun_port[PIN_SOCIAL_STUN_MAX];
    uint32_t n_stun, reserved;
};

/* What a game asked to send (Social app side). */
struct pin_social_outgoing {        /* 368 bytes */
    char     to[PIN_SOCIAL_NAME];
    char     game[PIN_SOCIAL_GAME];
    uint32_t len, reserved;
    uint8_t  data[PIN_SOCIAL_DATA];
};

struct pin_social_api {
    uint32_t abi_major, abi_minor, size, reserved;
    /* ---- any program ---- */
    /* PIN_SOCIAL_S_*. *generation (optional) changes whenever the friends
     * list or the invites waiting for the caller change. */
    int (*status)(uint32_t *generation);
    /* Copies up to max friends (online first, then by name); returns how
     * many there are in all (>= 0). */
    int (*friends)(struct pin_social_friend *out, uint32_t max);
    /* The caller's "playing" line, at most 63 bytes (cut), "" or NULL to
     * clear. Friends see it while the caller runs in the game slot. */
    int (*set_detail)(const char *text);
    /* Invite friend `name` to the caller's game with len bytes of join
     * data (room code, host address...). Queued; the Social app sends it
     * within a few seconds. PIN_E_NOENT: not a friend; PIN_E_AGAIN: queue
     * full; PIN_E_NOTCONN: signed out / no Social app yet. */
    int (*invite)(const char *name, const void *data, uint32_t len);
    /* The next invite to the caller's game (from a friend), 1 = got one,
     * 0 = none. Taken invites are gone. */
    int (*invite_take)(struct pin_social_invite *out);
    /* ---- the Social app only (PIN_E_ACCES for anything else) ---- */
    int (*publish)(uint32_t status, const struct pin_social_friend *list, uint32_t n);
    int (*outgoing_take)(struct pin_social_outgoing *out);           /* 1 / 0 */
    int (*deliver)(const struct pin_social_invite *in);             /* 0, PIN_E_AGAIN full, PIN_E_EXIST had it */
    int (*taken_take)(char id[32]);                                 /* an id a game took: 1 / 0 */
    /* The game in the game slot (running or paused under the mini-dash)
     * and the line it set: 1, or 0 when no game is running. */
    int (*playing)(char game[PIN_SOCIAL_GAME], char detail[PIN_SOCIAL_TITLE]);
    /* ---- since table size 16 + 8*11 (launch from an invite) ---- */
    /* The Social app's UI (not its background tick): the player accepted
     * invite `id` (delivered before). It is marked PIN_SOCIAL_INV_ACCEPTED
     * and its game is started (args "--social-join") or resumed; a game in
     * front goes to the dashboard first (as holding Home), the mini-dash
     * closes when the app does. 1: that game is already in front (it takes
     * the invite), 0: launch queued, PIN_E_GONE: no such invite (expired /
     * taken), PIN_E_NOENT: game not installed, PIN_E_NOSYS: needs a newer
     * system or an engine, PIN_E_NOSUSPEND: the game in front can't be
     * suspended (quit it first), PIN_E_BUSY: a launch or install is under
     * way. If room can't be made later, nothing is quit: a toast says so. */
    int (*launch)(const char *invite_id);
    /* ---- since table size 16 + 8*14 (matchmaking, "multiplayer" games) ---- */
    /* The game in the game slot with the "multiplayer" permission: its
     * matchmaking token and the store to use it with. 1 = here (valid for
     * at least a minute more); 0 = asked for, the Social app fetches one
     * within a few seconds: call again; PIN_E_NOTCONN: signed out / no
     * Social app; PIN_E_ACCES: not a multiplayer game. */
    int (*mm_token)(struct pin_social_mm *out);
    /* The Social app: a game asked for a token (1, its id) / 0 none. */
    int (*mm_wanted)(char game[PIN_SOCIAL_GAME]);
    /* The Social app: the token for `game` (the one in front only); store
     * https only; valid ttl_s seconds. */
    int (*mm_put)(const char *game, const struct pin_social_mm *in, uint32_t ttl_s);
};
#endif
