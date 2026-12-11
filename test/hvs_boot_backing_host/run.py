"""Production HVS slot/reclaim and firmware framebuffer retirement regressions."""
from pathlib import Path
import os, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
hvs=(root/'src/kernel/hvs.c').read_text();fb=(root/'src/kernel/fb.c').read_text()
a=hvs.index('// A flip requested by flip_nowait()');b=hvs.index('\n#if HVS_TEST_PLANE',a)
x=fb.index('int fb_seed_firmware_backings(');y=fb.index('\n// Point fb at',x)
# Replace only the target-only completion fence in this host transcription.
backing=fb[x:y].replace('__asm__ volatile("dsb sy" ::: "memory");','__atomic_thread_fence(__ATOMIC_SEQ_CST);')
assert 'dsb sy' not in backing
r=hvs.index("void hvs_begin_recovery(void)");t=hvs.index("void hvs_release_app(void)",r)
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define BB_BYTES 128
static unsigned char bb[2][BB_BYTES], vc[2*BB_BYTES+32];
static unsigned char *fb_base=vc;
static unsigned long fb_bytes=2*BB_BYTES;
static unsigned height=4,pitch=32,pages=2;
static int hvs_on=1,use_bb=1,cleaned,bursts;
static int boot_backings_retired=1,app_plane=1,recovery_seed_pending;
static void hvs_present_scaled(const void *p,unsigned w,unsigned h,unsigned pitch){assert(!p&&!w&&!h&&!pitch);app_plane=0;}
static void dcache_clean_range(const void *p,unsigned long n) {(void)p;assert(n==128);cleaned++;}
static void copy64(void *d,const void *s,unsigned long n){assert(n && !(n&63));memcpy(d,s,n);bursts++;}
static int ch=0,slot=0,fights=0,timeouts;
static const void *last_flip,*main_src;
static int must_cache_untouched;
static int boot_motion_owns_display(void){return 0;}
static int fb_hvs_active(void){return hvs_on;}
static void count_frame(void){}
static void build(int s,const void *buf){(void)s;(void)buf;if(must_cache_untouched)for(unsigned i=0;i<128;i++)assert(bb[1][i]==0x7e);}
static void dbg_log(const char *s){(void)s;}
static unsigned slot_off[2]={3100,3340},last_written,active,next;
static uint64_t now,t_latch;
static int scenario,writes,injected,logs;
#define SCALER_DISPLACT(ch) ((ch)*2)
#define SCALER_DISPLIST(ch) ((ch)*2+1)
static unsigned mmio_read(int reg){ return reg==0?active:next; }
static void mmio_write(int reg,unsigned v){assert(reg==1);next=v;writes++;}
static uint64_t deadline_ms(unsigned ms){return now+ms;}
static int expired(uint64_t d){
    now++;
    if (scenario==1 && now>=3 && !injected) {next=4;active=4;injected=1;}
    if (scenario==2) {next=4;active=4;}
    if (scenario==3) {if(now>=5 && now<50)active=next;return now>=d;}
    if (scenario!=2 && now>=10) active=next;
    return now>=d;
}
static uint64_t read_cntpct(void){return now;}
static uint64_t wait_ticks;static void latched(void){t_latch=read_cntpct();}   // hvs.c: also feeds the performance overlay
static void dbg_loghex(const char *s,unsigned n){(void)s;assert(n==4 || n==0x334 || n==slot_off[0] || n==slot_off[1]);logs++;}
'''
post=r'''
int main(void){
    // Late/failed latch: choose from actual hardware rather than last request.
    active=slot_off[0];slot=1;assert(inactive_slot()==1);
    active=slot_off[1];slot=0;assert(inactive_slot()==0);
    active=4;slot=0;assert(inactive_slot()==1);
    // Queued (NOWAIT) flip: returns at once, reports the latch later, and no
    // other flip may pick a slot until it has latched or timed out.
    scenario=3;next=slot_off[0];last_written=next;active=next;now=0;writes=0;
    assert(!flip_queued());
    flip_nowait(1);assert(writes==1 && next==slot_off[1] && active==slot_off[0] && now==0);
    assert(flip_queued() && flip_queued() && !t_latch);          // still waiting for its vblank
    next=4;assert(flip_queued() && next==slot_off[1] && writes==2); // displaced request is reasserted
    active=next;now=77;assert(!flip_queued() && t_latch==77 && !flip_queued());
    flip_nowait(0);now=0;assert(inactive_slot()==1 && active==slot_off[0] && !queued_off); // settles first
    active=4;next=4;now=60;flip_nowait(1);int logged=logs;       // firmware never latches it: bounded
    while(flip_queued())next=4;
    assert(now<=161 && logs==logged+1 && !queued_off);
    scenario=0;logs=0;timeouts=0;t_latch=0;writes=0;
    // Normal and restored firmware pointer before the next flip.
    next=slot_off[0];last_written=next;active=next;now=0;
    assert(flip_to(1));assert(active==slot_off[1] && writes==1 && !logs);
    next=4;active=4;now=0;writes=0;assert(flip_to(0));assert(logs==1 && writes==1);
    // Firmware displaces request between request and latch; driver reclaims.
    scenario=1;now=0;writes=0;injected=0;next=slot_off[0];active=next;
    assert(flip_to(1));assert(injected && logs==2 && writes>=2 && active==slot_off[1]);
    // Unresponsive firmware cannot hang the console.
    scenario=2;now=0;writes=0;assert(!flip_to(0));assert(now<=102 && writes<=101);
    // Recovery must seed both fallback pages even after a prior app retired them.
    hvs_begin_recovery();assert(!boot_backings_retired&&!app_plane);
    // Both firmware pages + both cached buffers retire the first animation frame.
    memset(bb[0],0xa5,128);memset(bb[1],0x7e,128);memset(vc,0xcc,sizeof vc);
    fb_retire_boot_backings(bb[0]);
    for(int i=0;i<128;i++){assert(bb[0][i]==0xa5 && bb[1][i]==0xa5);assert(vc[i]==0xa5 && vc[128+i]==0xa5);}
    for(int i=256;i<(int)sizeof vc;i++)assert(vc[i]==0xcc);
    assert(cleaned==2 && bursts==2);
    // First recovery flip times out: firmware is already safe, cached scanout
    // is still untouched until hardware confirms a later latch.
    hvs_begin_recovery();assert(recovery_seed_pending);
    memset(bb[0],0xa5,128);memset(bb[1],0x7e,128);memset(vc,0xcc,sizeof vc);
    must_cache_untouched=1;fb_bytes=0;scenario=2;now=0;
    hvs_flip(bb[0]);assert(recovery_seed_pending&&!boot_backings_retired);
    for(int i=0;i<256;i++)assert(vc[i]==0xcc);
    fb_bytes=256;now=0;int before=bursts;
    hvs_flip(bb[0]);assert(!recovery_seed_pending&&!boot_backings_retired&&bursts==before+2);
    for(int i=0;i<128;i++){assert(vc[i]==0xa5&&vc[128+i]==0xa5);assert(bb[1][i]==0x7e);}
    // A following slow storage callback sees no old firmware/GIF bytes.
    for(int i=0;i<256;i++)assert(vc[i]==0xa5);
    now=0;before=bursts;hvs_flip(bb[0]);assert(bursts==before); // one-shot despite timeout
    scenario=0;now=0;active=next=slot_off[0];hvs_flip(bb[0]);
    assert(boot_backings_retired);for(int i=0;i<128;i++)assert(bb[1][i]==0xa5);
    must_cache_untouched=0;
    unsigned char *saved=fb_base;fb_base=bb[1];memset(bb[1],0x7e,128);
    assert(!fb_seed_firmware_backings(bb[0]));for(int i=0;i<128;i++)assert(bb[1][i]==0x7e);
    fb_base=saved;memset(bb[1],0xa5,128);
    // A short returned firmware allocation must not permit writes beyond it.
    fb_bytes=128;memset(vc,0xcc,sizeof vc);fb_retire_boot_backings(bb[1]);
    for(int i=0;i<128;i++)assert(vc[i]==0xa5);
    for(int i=128;i<(int)sizeof vc;i++)assert(vc[i]==0xcc);
    hvs_on=0;memset(vc,0xcc,sizeof vc);fb_retire_boot_backings(bb[1]);
    for(int i=0;i<(int)sizeof vc;i++)assert(vc[i]==0xcc);
    puts("HVS actual inactive slot, firmware displacement/retry/timeout, both mailbox and cached boot backings, allocation bounds passed");
}
'''
with tempfile.TemporaryDirectory(prefix='hvs-boot-backing-') as d:
    p=Path(d)/'test.c';e=Path(d)/'test.exe';flip=hvs[hvs.index('void hvs_flip(const void *buf)'):hvs.index('// Show the same main plane again')];p.write_text(pre+hvs[a:b]+hvs[r:t]+backing+flip+post)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-O2','-Wall','-Wextra','-Werror',str(p),'-o',str(e)],check=True)
    subprocess.run([str(e)],check=True)
