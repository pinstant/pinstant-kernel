// pgl_plat.c - the two platform hooks pgl (src/pgl) needs in the kernel:
// log lines and a clock. They lived in quake_glue.c until the built-in Quake
// was retired (OS 7.2; the packaged com.idsoftware.quake is the only Quake).
// GPL-2.0-or-later.
#include <stdint.h>
#include "kernel.h"
#include "dbg.h"

static char linebuf[DBG_LINE_LEN + 1];
static int linelen;

void plat_print(const char *s)
{
    for (; *s; s++) {
        char c = *s;
        if (c == '\n' || linelen == DBG_LINE_LEN) {
            linebuf[linelen] = 0;
            if (linelen) dbg_log(linebuf);
            linelen = 0;
            if (c == '\n') continue;
        }
        if ((unsigned char)c >= 32 && (unsigned char)c < 127) linebuf[linelen++] = c;
    }
}

double plat_time(void)
{
    static uint64_t t_base;
    if (!t_base) t_base = read_cntpct();
    return (double)(read_cntpct() - t_base) / (double)read_cntfrq();
}
