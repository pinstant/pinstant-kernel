// Host test of bootcfg_add_hdmi1() (src/lib/bootcfg.h).
#include <stdio.h>
#include <string.h>
#include "bootcfg.h"

static int fails;
static void check(const char *name, const char *in, const char *want)
{
    char out[2048];
    size_t n = bootcfg_add_hdmi1(in, strlen(in), out, sizeof out);
    const char *got = n ? (out[n] = 0, out) : "(unchanged)";
    if (strcmp(got, want ? want : "(unchanged)")) { printf("FAIL %s\n--- got\n%s\n--- want\n%s\n", name, got, want ? want : "(unchanged)"); fails++; }
    else printf("ok   %s\n", name);
}

static void check_rd(const char *what, const char *in, const char *want)
{
    char out[1024];
    size_t m = bootcfg_add_ramdisk(in, strlen(in), out, sizeof out);
    int ok = want ? (m == strlen(want) && !memcmp(out, want, m)) : m == 0;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static void check_pak(const char *what, const char *in, const char *want)
{
    char out[1024];
    size_t m = bootcfg_drop_pak(in, strlen(in), out, sizeof out);
    int ok = want ? (m == strlen(want) && !memcmp(out, want, m)) : m == 0;
    if (ok && want) {                                  // in place too, and idempotent (done once)
        char buf[1024];
        size_t n = strlen(in), w = strlen(want);
        memcpy(buf, in, n);
        ok = bootcfg_drop_pak(buf, n, buf, n) == w && !memcmp(buf, want, w)
             && bootcfg_drop_pak(buf, w, out, sizeof out) == 0;
    }
    if (ok && !want) {                                 // left alone: in place it changes nothing
        char buf[1024];
        size_t n = strlen(in);
        memcpy(buf, in, n);
        ok = bootcfg_drop_pak(buf, n, buf, n) == 0 && !memcmp(buf, in, n);
    }
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static void check_cea(const char *what, const char *in, const char *want)
{
    char out[1024];
    size_t m = bootcfg_cea1080(in, strlen(in), out, sizeof out);
    int ok = want ? (m == strlen(want) && !memcmp(out, want, m)) : m == 0;
    if (ok && want) ok = bootcfg_cea1080(want, strlen(want), out, sizeof out) == 0;   // idempotent
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

int main(void)
{
    check_cea("cea: both ports (the 2026-12-06 key)",
              "disable_overscan=1\nhdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\nhdmi_group:1=2\nhdmi_mode:1=87\nhdmi_cvt:1=1920 1080 60 0\nconfig_hdmi_boost=4\n",
              "disable_overscan=1\nhdmi_group=1\nhdmi_mode=16\nhdmi_group:1=1\nhdmi_mode:1=16\nconfig_hdmi_boost=4\n");
    check_cea("cea: HDMI0 only, CRLF, indented, no final newline",
              "a=1\r\n  hdmi_group=2\r\nhdmi_mode=87\r\nhdmi_cvt=1920 1080 60 0",
              "a=1\r\n  hdmi_group=1\r\nhdmi_mode=16\r\n");
    check_cea("cea: already CEA", "hdmi_group=1\nhdmi_mode=16\nhdmi_group:1=1\nhdmi_mode:1=16\n", 0);
    check_cea("cea: someone else's CVT mode", "hdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1280 720 60 0\n", 0);
    check_cea("cea: DMT without cvt line", "hdmi_group=2\nhdmi_mode=82\n", 0);
    check_cea("cea: one port CVT, the other custom",
              "hdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\nhdmi_group:1=1\nhdmi_mode:1=4\n",
              "hdmi_group=1\nhdmi_mode=16\nhdmi_group:1=1\nhdmi_mode:1=4\n");
    check_cea("cea: comment lines untouched",
              "# hdmi_group=2\nhdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\n",
              "# hdmi_group=2\nhdmi_group=1\nhdmi_mode=16\n");
    check_cea("cea: empty", "", 0);
    {   // the old HDMI0-only key: CEA first, then the :1 twins
        const char *in = "hdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\ngpu_mem=64\n";
        char a[512], b[512];
        size_t m = bootcfg_cea1080(in, strlen(in), a, sizeof a);
        size_t m2 = m ? bootcfg_add_hdmi1(a, m, b, sizeof b) : 0;
        const char *want = "hdmi_group=1\nhdmi_mode=16\nhdmi_group:1=1\nhdmi_mode:1=16\ngpu_mem=64\n";
        int ok = m2 == strlen(want) && !memcmp(b, want, m2);
        printf("%s cea + add_hdmi1 on an HDMI0-only key\n", ok ? "ok  " : "FAIL");
        if (!ok) fails++;
    }
    {   // too small an output buffer: left alone
        const char *in = "x=1\nhdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\n";
        char small[8];
        int ok = bootcfg_cea1080(in, strlen(in), small, sizeof small) == 0;
        printf("%s cea: small buffer\n", ok ? "ok  " : "FAIL");
        if (!ok) fails++;
    }
    check_pak("pak: dropped with its Quake comment (LF)", "gpu_mem=64\n# Quake at 384 MB\ninitramfs pak0.pak 0x18000000\nboot_delay=0\n",
              "gpu_mem=64\nboot_delay=0\n");
    check_pak("pak: old address too (CRLF, indented, no final newline)", "a=1\r\n  initramfs pak0.pak 0x10000000\r\nb=2",
              "a=1\r\nb=2");
    check_pak("pak: last line, no newline", "a=1\ninitramfs pak0.pak 0x18000000", "a=1\n");
    check_pak("pak: in every [section]", "[pi4]\ninitramfs pak0.pak 0x18000000\n[all]\ninitramfs pak0.pak 0x10000000\nx=1\n",
              "[pi4]\n[all]\nx=1\n");
    check_pak("pak: another comment stays", "# my notes\ninitramfs pak0.pak 0x18000000\n", "# my notes\n");
    check_pak("pak: none", "gpu_mem=64\nkernel=os/current/kernel8.img\n", 0);
    check_pak("pak: another file", "initramfs other.pak 0x18000000\n", 0);
    check_pak("pak: comment", "# initramfs pak0.pak 0x18000000\n", 0);
    check_pak("pak: extra words", "initramfs pak0.pak 0x18000000 followkernel\n", 0);
    check_pak("pak: trailing text", "initramfs pak0.pak 0x10000000 followkernel\n", 0);
    check_pak("pak: none", "arm_64bit=1\n", 0);
    check_pak("pak: empty", "", 0);
    check_rd("ramdisk: added first (LF)", "arm_64bit=1\nkernel=os/current/kernel8.img\n",
             "boot_ramdisk=1\narm_64bit=1\nkernel=os/current/kernel8.img\n");
    check_rd("ramdisk: added first (CRLF)", "a=1\r\n[pi4]\r\nb=2\r\n", "boot_ramdisk=1\r\na=1\r\n[pi4]\r\nb=2\r\n");
    check_rd("ramdisk: there already", "# x\n  boot_ramdisk=1\nkernel=k\n", 0);
    check_rd("ramdisk: someone's 0 is kept", "boot_ramdisk=0\n", 0);
    check_rd("ramdisk: empty file", "", "boot_ramdisk=1\n");
    check("old key (LF)",
          "arm_64bit=1\nhdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\nconfig_hdmi_boost=4\n",
          "arm_64bit=1\nhdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\nhdmi_group:1=2\nhdmi_mode:1=87\nhdmi_cvt:1=1920 1080 60 0\nconfig_hdmi_boost=4\n");
    check("old key (CRLF)",
          "a=1\r\nhdmi_group=2\r\nhdmi_mode=87\r\nb=2\r\n",
          "a=1\r\nhdmi_group=2\r\nhdmi_mode=87\r\nhdmi_group:1=2\r\nhdmi_mode:1=87\r\nb=2\r\n");
    check("already repaired",
          "hdmi_group=2\nhdmi_mode=87\nhdmi_cvt=1920 1080 60 0\nhdmi_group:1=2\nhdmi_mode:1=87\nhdmi_cvt:1=1920 1080 60 0\n", 0);
    check("partly repaired",
          "hdmi_group=2\nhdmi_mode=87\nhdmi_group:1=2\n",
          "hdmi_group=2\nhdmi_mode=87\nhdmi_mode:1=87\nhdmi_group:1=2\n");
    check("no hdmi lines", "arm_64bit=1\nkernel=os/current/kernel8.img\n", 0);
    check("no trailing newline",
          "x=1\nhdmi_mode=87",
          "x=1\nhdmi_mode=87\nhdmi_mode:1=87\n");
    check("not fooled by config_hdmi_boost / hdmi_group_x",
          "config_hdmi_boost=4\nhdmi_groupx=1\nhdmi_drive=2\n", 0);
    check("empty", "", 0);
    char small[8];
    if (bootcfg_add_hdmi1("hdmi_mode=87\n", 13, small, sizeof small)) { printf("FAIL small buffer\n"); fails++; } else printf("ok   small buffer\n");
    printf(fails ? "bootcfg: %d FAILED\n" : "bootcfg: all PASS\n", fails);
    return fails != 0;
}
