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

// Quake's pak moved from 256 MB to 384 MB (agent F, 2026-12-06,
// PLATFORM_PLAN 1a: the kernel image may now grow to 0x1200_0000). Rewrites
// only an exact "initramfs pak0.pak 0x10000000" line (leading blanks and a
// \r are kept) to 0x18000000; every other byte stays. The same length, so
// out may be in (in place). 0 = no such line (or out too small): left alone.
// Idempotent: the new line doesn't match. At most 8 such lines are rewritten
// (a real config.txt has one per [section]); any past the 8th are left alone.
static inline size_t bootcfg_move_pak(const char *in, size_t n, char *out, size_t cap)
{
    static const char old_line[] = "initramfs pak0.pak 0x10000000";
    const size_t ol = sizeof old_line - 1, at = ol - 8;      // offset of "10000000"
    size_t hit[8], nh = 0;
    for (size_t i = 0; i < n; ) {
        size_t e = i;
        while (e < n && in[e] != '\n') e++;
        size_t le = e;
        if (le > i && in[le - 1] == '\r') le--;
        size_t s = i;
        while (s < le && (in[s] == ' ' || in[s] == '\t')) s++;
        if (le - s == ol && !memcmp(in + s, old_line, ol) && nh < 8) hit[nh++] = s + at;
        i = e < n ? e + 1 : n;
    }
    if (!nh || n > cap) return 0;
    if (out != in) memcpy(out, in, n);
    for (size_t k = 0; k < nh; k++) out[hit[k]] = '1', out[hit[k] + 1] = '8';
    return n;
}

#endif
