/* Register-model checks of the real cooperative EMMC2 write implementation.
 * GPL-2.0-or-later. This is not physical SD hardware validation. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define EMMC2_HOST 1
#include "k/emmc2.c"
uint64_t host_ticks;
static uint32_t regs[64], words;
uint32_t emmc2_host_rd(uint32_t r) { return regs[r / 4]; }
void emmc2_host_wr(uint32_t r, uint32_t value)
{
    if (r == R_INTERRUPT) regs[r / 4] &= ~value;
    else if (r == R_DATA) { (void)value; words++; }
    else regs[r / 4] = value;
}
static void reset_model(void)
{
    memset(&c, 0, sizeof c); memset(regs, 0, sizeof regs); memset(&async_write, 0, sizeof async_write);
    c.ready = 1; c.sdhc = 1; c.sectors = 1024; host_ticks = 0; words = 0;
}
int main(void)
{
    uint8_t data[1024]; memset(data, 0x5a, sizeof data);
    reset_model();
    assert(!emmc2_write_start(4, 2, data));
    assert((regs[R_CMDTM / 4] >> 24) == 25 && regs[R_BLKSIZECNT / 4] == (512u | 2u << 16));
    assert(regs[R_CMDTM / 4] & TM_AUTO_CMD12);
    assert(!emmc2_write_poll() && !words);
    assert(emmc2_write_start(6, 1, data) == 1);
    regs[R_INTERRUPT / 4] = INT_CMD_DONE; assert(emmc2_write_poll() == 2 && !words);
    regs[R_INTERRUPT / 4] = INT_WRITE_RDY; assert(emmc2_write_poll() == 2 && words == 128);
    assert(!emmc2_write_poll() && words == 128); /* no spinning, no data without WRITE_RDY */
    regs[R_INTERRUPT / 4] = INT_WRITE_RDY; assert(emmc2_write_poll() == 2 && words == 256);
    regs[R_INTERRUPT / 4] = INT_DATA_DONE; regs[R_STATUS / 4] = ST_DAT_INHIBIT;
    assert(!emmc2_write_poll() && emmc2_write_busy());
    regs[R_STATUS / 4] = 0; assert(emmc2_write_poll() == 1 && !emmc2_write_busy());
    assert(emmc2_write_start(1024, 1, data) < 0);
    reset_model(); regs[R_STATUS / 4] = ST_CMD_INHIBIT; assert(emmc2_write_start(0, 1, data) == 1);
    reset_model(); assert(!emmc2_write_start(0, 1, data)); assert((regs[R_CMDTM / 4] >> 24) == 24);
    regs[R_INTERRUPT / 4] = INT_ERR; assert(emmc2_write_poll() < 0 && !c.ready && !emmc2_write_busy());
    reset_model(); assert(!emmc2_write_start(0, 1, data)); host_ticks = 1000001;
    assert(emmc2_write_poll() < 0 && !c.ready);
    reset_model(); assert(!emmc2_write_start(0, 1, data)); emmc2_stop(); assert(!emmc2_write_busy());
    puts("EMMC2 async register model: block bounds, CMD24/25, DAT0 wait, errors, timeout, removal passed");
    return 0;
}
