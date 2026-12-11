"""The real first-shell-frame transition relinquishes the boot painter once."""
from pathlib import Path
import tempfile,subprocess,os
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/sysboot.c').read_text();a=s.index('void sysboot_shell_frame(void)');b=s.index('void sysboot_health_arm',a)
dev=(root/'src/kernel/storage_dev.c').read_text(); x=dev.index('static void busy_hook(void)'); y=dev.index('void storage_kernel_init',x)
pre=r'''
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
static int bt_logged, marks, app_display_seen;
static struct { uint64_t healthy_at; } sb;
static struct { const char *what; uint64_t t; } bt[32];
static int bt_n;
static void (*busy)(void);
static void boot_paint(void) {}
static void app_paint(void) {}
static void storage_set_busy_hook(void (*f)(void)) {busy=f;}
static void sysboot_mark(const char *s) {(void)s;marks++;}
static uint64_t read_cntfrq(void) {return 54000000;}
static void sysboot_logq(const char *fmt,...) {(void)fmt;}
static int painted, owned=1;
static int boot_motion_owns_display(void){return owned;}
static void boot_motion_poll(void){painted++;}
'''
post=r'''
int main(void) {
 busy=boot_paint;assert(!app_display_seen);
 busy_hook();assert(painted==1);
 owned=0;busy_hook();assert(painted==1 && !app_display_seen); /* recovery before any app frame */
 sysboot_shell_frame();assert(!busy && !marks && app_display_seen);
 busy_hook();assert(painted==1); /* saved/restored boot callback is harmless */
 busy=app_paint;sb.healthy_at=1;sysboot_shell_frame();assert(busy==app_paint && marks==1);
 sysboot_shell_frame();assert(busy==app_paint && marks==1 && app_display_seen);
 puts("boot display: recovery and first actual app frame permanently relinquish boot painter; later callback preserved");
}
'''
with tempfile.TemporaryDirectory(prefix='boot-display-') as d:
 p=Path(d)/'test.c';exe=Path(d)/'test.exe';p.write_text(pre+s[a:b]+dev[x:y]+post)
 subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
