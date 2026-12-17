// Stage 2: the media session is used at once from a background player on a
// worker core and the foreground (dashboard card, pad keys). Real media.c.
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "media.h"
static int A, B;
static volatile int stop;
static struct pin_media_info info(uint32_t state, const char *title)
{
    struct pin_media_info i; memset(&i, 0, sizeof i);
    i.size = sizeof i; i.state = state; i.caps = PIN_MEDIA_CAN_PAUSE | PIN_MEDIA_CAN_NEXT;
    snprintf(i.title, sizeof i.title, "%s", title); snprintf(i.artist, sizeof i.artist, "Artist");
    i.duration_ms = 200000; i.volume = -1; return i;
}
static void *player(void *arg)
{
    const void *owner = arg == &A ? (const void *)&A : (const void *)&B;
    const char *app = arg == &A ? "org.x.music" : "org.y.radio";
    char data[64]; struct pin_media_cmd c;
    for (unsigned n = 0; n < 200000; n++) {
        char t[32]; snprintf(t, sizeof t, "%s %u", app, n % 7);
        struct pin_media_info i = info(n % 5 ? PIN_MEDIA_PLAYING : PIN_MEDIA_PAUSED, t);
        assert(media_update(owner, app, &i, n) == 0);
        (void)media_take(app, &c, data, sizeof data);
        if (n % 97 == 0) media_end(owner);
    }
    return 0;
}
static void *front(void *arg)
{
    (void)arg; unsigned seen = 0;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        struct pin_media_status s; memset(&s, 0, sizeof s); s.size = sizeof s;
        if (media_get(0, &s, 0) == 0) {
            // never a torn session: the title is always one the owner wrote
            assert(!strncmp(s.title, "org.x.music ", 12) || !strncmp(s.title, "org.y.radio ", 12));
            seen++;
        }
        media_step_volume(1); media_step_volume(-1);
        (void)media_serial(); (void)media_waiting("org.x.music");
    }
    assert(seen);
    return 0;
}
int main(void)
{
    media_reset();
    pthread_t a, b, f;
    pthread_create(&f, 0, front, 0);
    pthread_create(&a, 0, player, &A); pthread_create(&b, 0, player, &B);
    pthread_join(a, 0); pthread_join(b, 0);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE); pthread_join(f, 0);
    media_owner_gone(&A); media_owner_gone(&B);
    puts("media lock PASS: two background players and the foreground at once, 400000 updates, no torn session");
    return 0;
}
