"""Actual HID held state, boot poll, wait fast-path and recovery decision."""
from pathlib import Path
import subprocess,tempfile,os
r=Path(__file__).resolve().parents[2];s=(r/'src/kernel/sysboot.c').read_text();drive=(r/'src/kernel/sysdrive.c').read_text();kbd=(r/'src/kernel/kbd.c').read_text()
def fun(src,start):
 a=src.index(start);return src[a:src.index('\n}',a)+2]
helper=fun(s,'static void boot_keys_poll(');tick=fun(s,'static void tick(');wait=fun(drive,'int sysdrive_wait(');held=fun(kbd,'int kbd_key_held(')
initial=s[s.index('    boot_keys_poll(); // an already-mounted'):s.index('    sysdrive_set_boot_mode',s.index('int sysboot_prepare('))]
a=s.index('    boot_keys_poll(); // include reports');b=s.index('        sysboot_log("shell: Esc held',a);decision=s[a:b]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static unsigned char hid_report[8];
static int queued=-1,polls,esc_seen,waits,busy;
static struct {int pref,mounted;} sd;
static int sd_tried_gen=1;
#define SDPART_SYS_USB_ONLY 0
static void (*hook)(void);
static void kbd_poll(unsigned *keys){polls++;if(queued>=0){hid_report[2]=(unsigned char)queued;queued=-1;}*keys=0;}
static void boot_motion_poll(void){}
static uint64_t deadline_ms(uint32_t ms){return ms;}
static int expired(uint64_t d){(void)d;return ++waits>8;}
static void (*storage_get_busy_hook(void))(void){return hook;}
static void storage_set_busy_hook(void (*f)(void)){hook=f;}
static void storage_poll(void){if(busy&&hook)hook();}
static void sysdrive_kernel_frame(void){if(waits>2)sd.mounted=1;}
static int usb_pending(void){return 1;}
static int storage_system_card(void){return 1;}
static uint32_t storage_generation(void){return 1;}
'''
post=r'''
static int prepare(int during_work){
 INITIAL
 assert(sysdrive_wait(8000,tick));
 if(during_work>=0)queued=during_work;
 DECISION
   return 1;
 }
 return 0;
}
static void reset(void){esc_seen=0;polls=waits=busy=0;queued=-1;hid_report[2]=0;sd.pref=1;sd.mounted=1;hook=0;}
int main(void){
 reset();queued=0x29;assert(prepare(-1));assert(polls==2 && !esc_seen); // wait never ticks
 queued=0;assert(!prepare(-1)); // Retry after release must leave recovery
 reset();assert(prepare(0x29)); // report arrives after fast wait, before decision
 reset();queued=0x29;assert(prepare(0)); // tap released during work remains latched
 reset();assert(!prepare(-1));
 reset();sd.mounted=0;queued=0x29;assert(prepare(0));assert(polls>2); // normal wait path
 reset();queued=0x29;boot_keys_poll();queued=0;boot_keys_poll();assert(esc_seen); // edge preserved
 assert(prepare(-1));assert(!esc_seen);assert(!prepare(-1));
 puts("early Esc: queued HID on fast SD, late report, released tap, wait path and one-shot Retry passed");
}
'''.replace('INITIAL',initial).replace('DECISION',decision)
with tempfile.TemporaryDirectory(prefix='early-esc-')as d:
 c=Path(d)/'test.c';e=Path(d)/'test.exe';c.write_text(pre+held+helper+tick+wait+post)
 subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',str(c),'-o',str(e)],check=True);subprocess.run([str(e)],check=True)
