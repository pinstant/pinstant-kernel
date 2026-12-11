// tapdev.c - the genet.h API on a Linux TAP device (host tests of src/net).
#include "../../src/kernel/genet.h"
#include <fcntl.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/if.h>
#include <linux/if_tun.h>

static int fd = -1;
static uint8_t rxb[2048], txb[2048];
static int rx_len;
static struct genet_stats st;
int tap_drop_every;            // test hook: drop every Nth received frame (0 = off)

int genet_init(uint8_t mac[6])
{
    fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK);
    if (fd < 0) { perror("tun"); return -1; }
    struct ifreq ifr; memset(&ifr, 0, sizeof ifr);
    ifr.ifr_flags = IFF_TAP | IFF_NO_PI;
    strcpy(ifr.ifr_name, "pitap0");
    if (ioctl(fd, TUNSETIFF, &ifr) < 0) { perror("TUNSETIFF"); return -1; }
    static const uint8_t m[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x90 };
    memcpy(mac, m, 6);
    return 0;
}
int genet_link_poll(int *s, int *f) { if (s) *s = 1000; if (f) *f = 1; return fd >= 0; }
const uint8_t *genet_rx_peek(int *len)
{
    for (;;) {
        if (rx_len) { *len = rx_len; return rxb; }
        int n = (int)read(fd, rxb + GENET_RX_PAD, sizeof rxb - GENET_RX_PAD);
        if (n <= 0) return 0;
        st.rx_frames++;
        if (tap_drop_every && st.rx_frames % tap_drop_every == 0) { st.rx_errors++; continue; }
        rx_len = n + GENET_RX_PAD;
    }
}
void genet_rx_release(void) { rx_len = 0; }
uint8_t *genet_tx_buf(void) { return txb; }
void genet_tx_commit(int len) { if (write(fd, txb, (size_t)len) != len) perror("tap write"); st.tx_frames++; }
void genet_get_stats(struct genet_stats *s) { *s = st; }
