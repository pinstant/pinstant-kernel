/* social.h - the SOC1 side table's state (docs/social.md). Pure: no
 * programs, no I/O, so it runs on the host (test/social_host). abi.c checks
 * who calls and passes ids and the time in. */
#ifndef SOCIAL_H
#define SOCIAL_H
#include <stdint.h>
#include "pin_social.h"

#define SOCIAL_APP_ID   "org.pinstant.micro.social"
#define SOCIAL_OUT_MAX  8
#define SOCIAL_INVITE_TTL_US (600ull * 1000000ull)   /* as the store's: 10 minutes */

void social_reset(void);
int  social_status(uint32_t *generation);
int  social_friends(struct pin_social_friend *out, uint32_t max);
int  social_publish(uint32_t status, const struct pin_social_friend *list, uint32_t n);
/* game = the caller's id */
int  social_set_detail(const char *game, const char *text);
int  social_detail(const char *game, char detail[PIN_SOCIAL_TITLE]);
void social_game_started(const char *game);   /* a new run: its old line is gone */
int  social_invite(const char *game, const char *name, const void *data, uint32_t len);
int  social_outgoing_take(struct pin_social_outgoing *out);
int  social_deliver(const struct pin_social_invite *in, uint64_t now_us);
int  social_invite_take(const char *game, struct pin_social_invite *out, uint64_t now_us);
int  social_taken_take(char id[32]);
/* The player accepted invite id: flagged PIN_SOCIAL_INV_ACCEPTED, its game
 * copied out. 0, or PIN_E_GONE (not here / expired). */
int  social_accept(const char *id, char game[PIN_SOCIAL_GAME], uint64_t now_us);
/* Matchmaking tokens (one game at a time). get: 1 here, 0 asked for (the
 * app is told by mm_wanted), PIN_E_NOTCONN signed out. */
int  social_mm_get(const char *game, struct pin_social_mm *out, uint64_t now_us);
int  social_mm_wanted(char game[PIN_SOCIAL_GAME]);
int  social_mm_put(const char *game, const struct pin_social_mm *in, uint32_t ttl_s, uint64_t now_us);
/* The host of the store `game`'s token is for ("" none): the only name a
 * "multiplayer" game may resolve, the only place it may connect (443). */
int  social_mm_host(const char *game, char host[96]);
/* abi.c: the SOC1 table, also handed out by guest_get_abi (microapp UI) and
 * bgsched_get_abi (its background tick). */
const void *social_abi_table(uint32_t min_size);
/* sysui.c / guest.c: a microapp opened from the mini-dash or a toast
 * returned; an accepted invite closes the panel (and sends a game in front
 * to the dashboard). */
void abi_social_after_micro(void);
#endif
