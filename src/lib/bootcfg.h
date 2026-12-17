// bootcfg.h - repair of the firmware's config.txt / tryboot.txt on the key.
//
// Keys staged by older mkbootdrive set the mode with plain hdmi_group /
// hdmi_mode / hdmi_cvt lines, which apply to HDMI0 only: a TV on HDMI1
// gets its own preferred mode (2560x1080 seen). bootcfg_add_hdmi1() adds an
// "hdmi_x:1=<same value>" line for each plain one that has no ":1" twin,
// right after the last plain hdmi line (same [section]), keeping the file's
// line endings. Pure (no I/O): host-tested in test/net/test_bootcfg.c.
#ifndef BOOTCFG_H
#define BOOTCFG_H

#include <stddef.h>
#include <string.h>

// New text in out (cap bytes) and its length; 0 = nothing to add (or out
// too small), the file is left alone.
static inline size_t bootcfg_add_hdmi1(const char *in, size_t n, char *out, size_t cap)
{
    static const char *const keys[3] = { "hdmi_group", "hdmi_mode", "hdmi_cvt" };
    const char *val[3] = { 0, 0, 0 };
    size_t vlen[3] = { 0, 0, 0 };
    int has1[3] = { 0, 0, 0 };
    size_t ins = 0;                               // insert after this offset (end of the last plain line)
    int crlf = 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i;
        while (e < n && in[e] != '\n') e++;
        size_t le = e;                            // line end before \r\n
        if (le > i && in[le - 1] == '\r') { le--; crlf = 1; }
        size_t s = i;
        while (s < le && (in[s] == ' ' || in[s] == '\t')) s++;
        for (int k = 0; k < 3; k++) {
            size_t kl = strlen(keys[k]);
            if (le - s <= kl || memcmp(in + s, keys[k], kl)) continue;
            if (in[s + kl] == '=') { val[k] = in + s + kl + 1; vlen[k] = le - (s + kl + 1); ins = e < n ? e + 1 : n; }
            else if (le - s > kl + 2 && in[s + kl] == ':' && in[s + kl + 1] == '1' && in[s + kl + 2] == '=') has1[k] = 1;
        }
        i = e < n ? e + 1 : n;
    }
    size_t o = 0;
    int add = 0;
    for (int k = 0; k < 3; k++) if (val[k] && !has1[k]) add = 1;
    if (!add) return 0;
    const char *eol = crlf ? "\r\n" : "\n";
    size_t el = crlf ? 2 : 1;
    int need_eol = ins == n && n && in[n - 1] != '\n';   // last plain line had no line end
#define BC_PUT(p, l) do { if (o + (l) > cap) return 0; memcpy(out + o, (p), (l)); o += (l); } while (0)
    BC_PUT(in, ins);
    if (need_eol) BC_PUT(eol, el);
    for (int k = 0; k < 3; k++) {
        if (!val[k] || has1[k]) continue;
        BC_PUT(keys[k], strlen(keys[k]));
        BC_PUT(":1=", 3);
        BC_PUT(val[k], vlen[k]);
        BC_PUT(eol, el);
    }
    BC_PUT(in + ins, n - ins);
#undef BC_PUT
    return o;
}

// VESA CVT 1920x1080 60 (hdmi_group=2 / hdmi_mode=87 / hdmi_cvt=1920 1080 60 0,
// 173 MHz pixel clock, CVT blanking), which keys made before 2026-12-06 force,
// is a mode many TVs cannot lock to (an LG LCD rolled and flickered). TVs
// expect CEA 1080p60: hdmi_group=1 / hdmi_mode=16 (148.5 MHz). For each port
// (plain = HDMI0, ":1" = HDMI1) that has exactly those three CVT lines, the
// group / mode lines become 1 / 16 and the hdmi_cvt line goes; leading blanks
// and line endings are kept. Any other mode is somebody's choice: left alone.
// 0 = nothing to change (or out too small). Idempotent. Run it before
// bootcfg_add_hdmi1() (which then copies 1 / 16 to a missing ":1" twin).
static inline size_t bootcfg_cea1080(const char *in, size_t n, char *out, size_t cap)
{
    static const char *const cvt[2][3] = {
        { "hdmi_group=2", "hdmi_mode=87", "hdmi_cvt=1920 1080 60 0" },
        { "hdmi_group:1=2", "hdmi_mode:1=87", "hdmi_cvt:1=1920 1080 60 0" } };
    int seen[2][3] = { { 0, 0, 0 }, { 0, 0, 0 } };
    for (int pass = 0; pass < 2; pass++) {        // 0: find the ports to change; 1: write
        size_t o = 0;
        int changed = 0;
        for (size_t i = 0; i < n; ) {
            size_t e = i;
            while (e < n && in[e] != '\n') e++;
            size_t le = e;
            if (le > i && in[le - 1] == '\r') le--;
            size_t s = i;
            while (s < le && (in[s] == ' ' || in[s] == '\t')) s++;
            size_t next = e < n ? e + 1 : n;
            int hp = -1, hk = -1;
            for (int p = 0; p < 2 && hp < 0; p++)
                for (int k = 0; k < 3; k++)
                    if (le - s == strlen(cvt[p][k]) && !memcmp(in + s, cvt[p][k], le - s)) { hp = p; hk = k; break; }
            if (pass == 0) { if (hp >= 0) seen[hp][hk] = 1; i = next; continue; }
            if (hp >= 0 && seen[hp][0] && seen[hp][1] && seen[hp][2]) {
                changed = 1;
                if (hk == 2) { i = next; continue; }                       // hdmi_cvt line: dropped
                size_t vl = le - s - (hk == 0 ? 1 : 2);                   // up to the old value
                const char *nv = hk == 0 ? "1" : "16";
                size_t nl = strlen(nv);
                if (o + (s - i) + vl + nl + (next - le) > cap) return 0;
                memcpy(out + o, in + i, s - i); o += s - i;              // leading blanks
                memcpy(out + o, in + s, vl); o += vl;                     // key=
                memcpy(out + o, nv, nl); o += nl;
                memcpy(out + o, in + le, next - le); o += next - le;      // line end
            } else {
                if (o + (next - i) > cap) return 0;
                memcpy(out + o, in + i, next - i); o += next - i;
            }
            i = next;
        }
        if (pass == 1) return changed ? o : 0;
        if (!(seen[0][0] && seen[0][1] && seen[0][2]) && !(seen[1][0] && seen[1][1] && seen[1][2])) return 0;
    }
    return 0;
}

// boot.img A/B (agent E, PLATFORM_PLAN 3a v1.9b): "boot_ramdisk=1" as the
// first line (before any [section] filter), in the file's line endings,
// unless a boot_ramdisk= line is there already (then 0: left alone, even if
// it says 0; that is somebody's choice).
static inline size_t bootcfg_add_ramdisk(const char *in, size_t n, char *out, size_t cap)
{
    int crlf = 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i;
        while (e < n && in[e] != '\n') e++;
        if (e > i && in[e - 1] == '\r') crlf = 1;
        size_t s = i;
        while (s < e && (in[s] == ' ' || in[s] == '\t')) s++;
        if (e - s >= 13 && !memcmp(in + s, "boot_ramdisk=", 13)) return 0;
        i = e < n ? e + 1 : n;
    }
    const char *line = crlf ? "boot_ramdisk=1\r\n" : "boot_ramdisk=1\n";
    size_t l = strlen(line);
    if (l + n > cap) return 0;
    memcpy(out, line, l);
    memcpy(out + l, in, n);
    return l + n;
}

// OS 7.2: the built-in Quake is retired, so the firmware no longer needs to
// load its pak. Removes every line that is exactly "initramfs pak0.pak <addr>"
// (leading blanks allowed, LF or CRLF, any address), and a "# Quake ..."
// comment line right above one. Every other byte stays, in order. out may be
// in (it only shrinks). Returns the new length, or 0 = no such line (or out
// too small): left alone. Idempotent: the result has no such line.
static inline int bootcfg_is_pak_line(const char *s, size_t n)
{
    static const char pre[] = "initramfs pak0.pak ";
    const size_t pl = sizeof pre - 1;
    while (n && (*s == ' ' || *s == '\t')) s++, n--;
    if (n <= pl || memcmp(s, pre, pl)) return 0;
    for (size_t i = pl; i < n; i++) if (s[i] == ' ' || s[i] == '\t') return 0;   // one word: the address
    return 1;
}
static inline size_t bootcfg_drop_pak(const char *in, size_t n, char *out, size_t cap)
{
    size_t o = 0, prev_s = 0, prev_o = 0;
    int found = 0, prev_quake = 0;
    if (n > cap) return 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i;
        while (e < n && in[e] != '\n') e++;
        size_t le = e;
        if (le > i && in[le - 1] == '\r') le--;
        size_t next = e < n ? e + 1 : n;
        if (bootcfg_is_pak_line(in + i, le - i)) {
            found = 1;
            if (prev_quake) o = prev_o;                   // its "# Quake ..." comment goes with it
            prev_quake = 0;
            i = next;
            continue;
        }
        size_t s = i;
        while (s < le && (in[s] == ' ' || in[s] == '\t')) s++;
        prev_quake = le - s >= 7 && !memcmp(in + s, "# Quake", 7);
        prev_s = i; prev_o = o;
        if (out != in || o != i) memmove(out + o, in + i, next - i);
        o += next - i;
        i = next;
    }
    (void)prev_s;
    return found ? o : 0;
}

// ---- overclock ceilings (docs/performance.md) ---------------------------------
// One managed block, the only lines of config.txt / tryboot.txt the OS
// writes for performance. It holds arm_freq, v3d_freq and over_voltage, inside
// its own [all] (so an earlier [pi4] or other filter can't swallow it, nor it
// anything below). force_turbo is never written. Stock = no block at all.
#include "perfgov.h"
#define BOOTCFG_PERF_BEGIN "# >>> pinstant perf (managed by the OS: Settings > Performance) >>>"
#define BOOTCFG_PERF_END   "# <<< pinstant perf <<<"

// Line i..: its end (index of '\n' or n) and its text without a \r.
static inline size_t bootcfg_line(const char *in, size_t n, size_t i, size_t *le)
{
    size_t e = i;
    while (e < n && in[e] != '\n') e++;
    *le = e > i && in[e - 1] == '\r' ? e - 1 : e;
    return e;
}

// The block's bytes [*b, *e) (from the start of the begin line to past the end
// line's newline). 0 = none (or a begin without an end: treated as none and left alone).
static inline int bootcfg_perf_find(const char *in, size_t n, size_t *b, size_t *e)
{
    static const char bl[] = BOOTCFG_PERF_BEGIN, el[] = BOOTCFG_PERF_END;
    int in_block = 0;
    for (size_t i = 0; i < n; ) {
        size_t le, end = bootcfg_line(in, n, i, &le);
        size_t next = end < n ? end + 1 : n;
        if (!in_block && le - i == sizeof bl - 1 && !memcmp(in + i, bl, sizeof bl - 1)) { *b = i; in_block = 1; }
        else if (in_block && le - i == sizeof el - 1 && !memcmp(in + i, el, sizeof el - 1)) { *e = next; return 1; }
        i = next;
    }
    return 0;
}

static inline int bootcfg_atoi(const char *s, size_t n, int *v)
{
    int x = 0;
    if (!n) return -1;
    for (size_t i = 0; i < n; i++) { if (s[i] < '0' || s[i] > '9' || x > 100000) return -1; x = x * 10 + (s[i] - '0'); }
    *v = x;
    return 0;
}

// The ceilings the block sets (stock for anything it doesn't). 1 = a block.
static inline int bootcfg_get_perf(const char *in, size_t n, struct perf_ceil *c)
{
    size_t b, e;
    c->arm = PERF_ARM_STOCK; c->v3d = PERF_V3D_STOCK; c->ov = 0;
    if (!in || !bootcfg_perf_find(in, n, &b, &e)) return 0;
    for (size_t i = b; i < e; ) {
        size_t le, end = bootcfg_line(in, e, i, &le);
        const char *eq = memchr(in + i, '=', le - i);
        if (eq) {
            size_t kl = (size_t)(eq - (in + i));
            const char *v = eq + 1;
            size_t vl = (size_t)(in + le - v);
            int x;
            if (!bootcfg_atoi(v, vl, &x)) {
                if (kl == 8 && !memcmp(in + i, "arm_freq", 8)) c->arm = x;
                else if (kl == 8 && !memcmp(in + i, "v3d_freq", 8)) c->v3d = x;
                else if (kl == 12 && !memcmp(in + i, "over_voltage", 12)) c->ov = x;
            }
        }
        i = end < e ? end + 1 : e;
    }
    return 1;
}

static inline size_t bootcfg_put(char *o, size_t k, size_t cap, const char *s, size_t n)
{
    if (k + n <= cap) memcpy(o + k, s, n);
    return k + n;
}
static inline size_t bootcfg_put_kv(char *o, size_t k, size_t cap, const char *key, int v, const char *nl)
{
    char d[12]; int m = 0;
    do { d[m++] = (char)('0' + v % 10); v /= 10; } while (v && m < 11);
    k = bootcfg_put(o, k, cap, key, strlen(key));
    while (m) { char ch = d[--m]; k = bootcfg_put(o, k, cap, &ch, 1); }
    return bootcfg_put(o, k, cap, nl, strlen(nl));
}

// Sets the ceilings c (clamped to the hard limits first; stock removes the
// block): the block is replaced where it is, or appended at the end, in the
// file's line endings. Nothing outside the block changes. 0 = nothing to
// change (already so; idempotent) or out too small: leave the file alone.
static inline size_t bootcfg_set_perf(const char *in, size_t n, const struct perf_ceil *want, char *out, size_t cap)
{
    struct perf_ceil c = *want;
    int stock = perf_ceil_clamp(&c);
    size_t b = n, e = n;
    int has = in && bootcfg_perf_find(in, n, &b, &e);
    if (!has && stock) return 0;
    const char *nl = "\n";
    for (size_t i = 0; in && i < n; i++) if (in[i] == '\n') { if (i && in[i - 1] == '\r') nl = "\r\n"; break; }
    size_t k = 0;
    k = bootcfg_put(out, k, cap, in, b);                       // everything before
    if (!stock) {
        if (b && in[b - 1] != '\n') k = bootcfg_put(out, k, cap, nl, strlen(nl));   // the last line had no newline
        k = bootcfg_put(out, k, cap, BOOTCFG_PERF_BEGIN, sizeof BOOTCFG_PERF_BEGIN - 1);
        k = bootcfg_put(out, k, cap, nl, strlen(nl));
        k = bootcfg_put(out, k, cap, "[all]", 5);
        k = bootcfg_put(out, k, cap, nl, strlen(nl));
        k = bootcfg_put_kv(out, k, cap, "arm_freq=", c.arm, nl);
        k = bootcfg_put_kv(out, k, cap, "v3d_freq=", c.v3d, nl);
        k = bootcfg_put_kv(out, k, cap, "over_voltage=", c.ov, nl);
        k = bootcfg_put(out, k, cap, "[all]", 5);
        k = bootcfg_put(out, k, cap, nl, strlen(nl));
        k = bootcfg_put(out, k, cap, BOOTCFG_PERF_END, sizeof BOOTCFG_PERF_END - 1);
        k = bootcfg_put(out, k, cap, nl, strlen(nl));
    }
    if (has) k = bootcfg_put(out, k, cap, in + e, n - e);      // everything after
    if (k > cap) return 0;
    if (has && k == n && !memcmp(out, in, n)) return 0;       // the same block already
    return k;                                                  // (a file that was only the block: 0, left alone)
}

#endif
