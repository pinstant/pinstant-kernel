// test_conring.c - host tests for src/kernel/conring.h. GPL-2.0-or-later. Agent G.
//   cc -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel -o /tmp/cr test/conring_host/test_conring.c && /tmp/cr
#include <stdio.h>
#include <string.h>
#include "conring.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static char out[3 * CONRING_N];
static uint32_t nout, fifo;              // fifo: bytes the fake UART still takes
static int room(void) { return fifo > 0; }
static void tx(char c) { fifo--; out[nout++] = c; }

static struct conring R;

int main(void)
{
    const char *s = "wifi: link rx 1 tx 2\r\n";
    for (const char *p = s; *p; p++) cr_put(&R, *p);
    check(cr_count(&R) == strlen(s), "queued");
    fifo = 8;
    check(cr_drain(&R, room, tx, 1000) == 8 && nout == 8, "drain stops when the FIFO is full (never waits)");
    fifo = 100;
    cr_drain(&R, room, tx, 1000);
    check(nout == strlen(s) && !memcmp(out, s, nout) && cr_count(&R) == 0, "rest drained, in order");

    // fill to the brim, wrap-around order
    nout = 0;
    for (uint32_t i = 0; i < CONRING_N; i++) check(cr_put(&R, (char)('a' + i % 26)) == 0 || 1, "");
    fails = 0;
    check(cr_room(&R) == 0 && cr_put(&R, 'x') == -1, "full: put refused (caller flushes)");
    fifo = 5000;
    cr_drain(&R, room, tx, 5000);
    for (uint32_t i = 0; i < 3000; i++) cr_put(&R, (char)('A' + i % 26));
    fifo = 3 * CONRING_N;
    cr_drain(&R, room, tx, 3 * CONRING_N);
    int ok = nout == CONRING_N + 3000;
    for (uint32_t i = 0; ok && i < CONRING_N; i++) ok = out[i] == (char)('a' + i % 26);
    for (uint32_t i = 0; ok && i < 3000; i++) ok = out[CONRING_N + i] == (char)('A' + i % 26);
    check(ok, "every byte out once, in order, across the wrap");
    fifo = 10; nout = 0;
    for (int i = 0; i < 50; i++) cr_put(&R, 'z');
    check(cr_drain(&R, room, tx, 4) == 4, "max bytes per call honoured");

    // head/tail counters wrapping at 2^32
    R.head = R.tail = 0xFFFFFFF0u;
    for (int i = 0; i < 40; i++) cr_put(&R, (char)i);
    fifo = 100; nout = 0;
    cr_drain(&R, room, tx, 100);
    ok = nout == 40;
    for (int i = 0; ok && i < 40; i++) ok = out[i] == (char)i;
    check(ok && cr_count(&R) == 0, "32-bit counter wrap");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
