// Account-bound one-use viewer authorization. GPL-2.0-or-later.
#ifndef VIEW_ACCOUNT_H
#define VIEW_ACCOUNT_H
#include <stdint.h>
#include <stddef.h>
#define VIEW_ACCOUNT_ORIGIN 96
#define VIEW_ACCOUNT_CHALLENGE_MS 90000u
#define VIEW_ACCOUNT_SESSION_MS (15u * 60u * 1000u)
struct view_account_challenge {
    char nonce[65], device[65], origin[VIEW_ACCOUNT_ORIGIN];
    uint32_t until;
    int used, attempts;
};
void view_account_wipe(void *p, size_t n);
int view_account_key_json(const char *json, size_t len, char key[65]);
void view_account_device(const char key[65], char device[65]);
int view_account_origin(const char *origin);
int view_account_begin(struct view_account_challenge *c, const char key[65],
                       const char *nonce, const char *origin, uint32_t now);
int view_account_consume(struct view_account_challenge *c, const char key[65],
                         const char *nonce, const char *origin, const char *signature, uint32_t now);
#endif
