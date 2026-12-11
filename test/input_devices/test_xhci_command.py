#!/usr/bin/env python3
"""Compile production command/reset/boot bodies against a scripted controller.

No hardware access: verify stale completion isolation and the DMA retirement
boundary, including halt/reset/start failures and the one-shot boot recovery.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT / 'src/kernel/usbhid.c').read_text()


def function(signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


prelude = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "xhci_command.h"
typedef uint8_t u8;typedef uint32_t u32;typedef uint64_t u64;
typedef struct {volatile u32 d[4];} trb_t;
#define RING_N 32
#define EV_N 64
#define MAX_DEV 12
#define TRB_LINK 6
#define TRB_TYPE(t) (((t)>>10)&63)
#define XB 0x600000000ULL
#define USBCMD 0
#define USBSTS 4
#define CRCR 0x18
#define DCBAAP 0x30
#define CONFIG 0x38
#define USB_GUARD ((void)0)
typedef struct {trb_t*t;u32 enq,pcs;}ring_t;
static ring_t cmd_ring;
static trb_t *ev_ring;
static u32 ev_deq,ev_ccs,ctx_sz,max_slots,max_ports;
static u64 *dcbaa,op_base,rt_base,db_base;
static struct xhci_command_wait cmd_wait;
static struct {u32 slot;} devs[MAX_DEV];
static int ndev,nkbd,usb_ok;
static void *ctl_buf;
static unsigned char arena[262144] __attribute__((aligned(4096)));
static u32 dma_used,xhci_dma_checkpoint;
static u32 regs[32];
static int halt_fail,reset_fail,cnr_fail,start_fail,reset_count,allocations,initial_cnr;
static uint64_t ticks;
static int mode,polls,nested_result,scans,scan_failures,scan_live,fail_recovery;
static void zero(void*p,u32 n){memset(p,0,n);}
static void dsb(void){}
static u64 dma_addr(const void*p){return(uintptr_t)p;}
static void* dma_alloc(u32 n,u32 align){
    allocations++;u32 off=(dma_used+align-1)&~(align-1);
    if(off+n>sizeof arena)return 0;
    dma_used=off+n;zero(arena+off,n);return arena+off;
}
static uint64_t deadline_ms(u32 ms){return ticks+ms;}
static int expired(uint64_t deadline){return ++ticks>=deadline;}
static u32 rd32(u64 a){
    switch(a-XB){case 0:return 0x01000040;case 4:return 0x05000020;
    case 8:return 0;case 0x10:return 0;case 0x14:return 0x1000;case 0x18:return 0x2000;}
    return 0;
}
static void wr32(u64 a,u32 v){(void)a;(void)v;}
static u32 op_rd(u32 off){
    if(off==USBCMD && (regs[0]&2) && !reset_fail)regs[0]&=~2u;
    if(off==USBSTS && (initial_cnr||(cnr_fail&&reset_count)))return regs[1]|(1u<<11);
    return regs[off/4];
}
static void op_wr(u32 off,u32 value){
    regs[off/4]=value;
    if(off==USBCMD){
        if(value&2)reset_count++;
        else if(value&1){if(!start_fail)regs[1]&=~1u;}
        else if(!halt_fail)regs[1]|=1;
    }
}
static void op_wr64(u32 r,u64 v){op_wr(r,(u32)v);op_wr(r+4,(u32)(v>>32));}
static void dbg_log(const char*s){(void)s;}
static void dbg_logdec(const char*s,long v){(void)s;(void)v;}
static void dbg_loghex(const char*s,u32 v){(void)s;(void)v;}
static void put_hex(char*s,u32 v,int n){(void)s;(void)v;(void)n;}
static void doorbell(u32 slot,u32 target){(void)slot;(void)target;}
static void ev_poll(void);
static int cmd(u32,u32,u32,u32,u32);
static int pcie_init(void){return 0;}
static int notify_xhci_reset(void){return 0;}
static int pcie_enable_xhci(void){return 0;}
static void scan_root_ports(void);
'''
# The command-event branch is copied directly, not reimplemented by the test.
event = source[source.index('        u64 pointer=', source.index('static void ev_process')):
               source.index('    } else if (type == TRB_EV_XFER)', source.index('static void ev_process'))]
bodies = '\n'.join(function(s) for s in (
    'static int ring_init(', 'static trb_t *ring_push(',
    'static int cmd(u32 d0', 'static int xhci_init(int reclaim)', 'int usbhid_init(void)\n{\n    USB_GUARD;\n    ctl_buf'))
test = r'''
static void event_at(uint64_t pointer,u32 cc,u32 slot){
    trb_t record={{(u32)pointer,(u32)(pointer>>32),cc<<24,slot<<24}};
    command_event(&record);
}
static void ev_poll(void){
    polls++;
    if(mode==1){ // Wrong high address bits must not satisfy a new command.
        if(polls==1)event_at(cmd_wait.pointer^(1ULL<<32),1,19);
        else event_at(cmd_wait.pointer,1,7);
    }else if(mode==2){ // Nested producer cannot overwrite the active wait.
        nested_result=cmd(0,0,0,9<<10,10);event_at(cmd_wait.pointer,1,3);
    }else if(mode==3)event_at(cmd_wait.pointer,6,4);
}
static void scan_root_ports(void){
    scans++;polls=0;mode=scans<=scan_failures?0:1;
    if(scan_live){ndev=1;devs[0].slot=1;}
    (void)cmd(0,0,0,9<<10,4);
    if(fail_recovery&&scans==1){
        halt_fail=fail_recovery==1;reset_fail=fail_recovery==2;
        cnr_fail=fail_recovery==3;start_fail=fail_recovery==4;
        if(halt_fail)regs[1]=0;
    }
}
static void fresh(void){
    memset(arena,0xa5,sizeof arena);memset(devs,0,sizeof devs);memset(regs,0,sizeof regs);
    cmd_ring=(ring_t){0};ev_ring=0;dcbaa=0;dma_used=0;xhci_dma_checkpoint=0;
    ndev=nkbd=usb_ok=0;halt_fail=reset_fail=cnr_fail=start_fail=reset_count=allocations=initial_cnr=0;
    mode=polls=nested_result=scans=scan_failures=scan_live=fail_recovery=0;ticks=0;
    xhci_command_reset(&cmd_wait);
}
int main(void){
    fresh();assert(xhci_init(0)==0);mode=1;
    assert(cmd(0,0,0,9<<10,10)==0);assert(polls==2&&cmd_wait.slot==7&&cmd_wait.unmatched==1);
    event_at(cmd_wait.pointer,1,99);assert(cmd_wait.slot==7&&cmd_wait.unmatched==2);
    mode=2;polls=0;assert(cmd(0,0,0,9<<10,10)==0&&nested_result==-2&&cmd_wait.slot==3);
    mode=3;assert(cmd(0,0,0,9<<10,10)==-106);
    mode=1;
    for(int i=0;i<100;i++){polls=0;assert(cmd(0,0,0,9<<10,10)==0);}
    mode=0;assert(cmd(0,0,0,9<<10,3)==-1&&cmd_wait.poisoned);
    u32 enq=cmd_ring.enq;event_at(cmd_wait.pointer,1,20);
    assert(!cmd_wait.done&&cmd_wait.poisoned);
    assert(cmd(0,0,0,9<<10,10)==-3&&cmd_ring.enq==enq);

    // The entire production reset body must preserve its old DMA until each
    // retirement proof succeeds. A reset failure cannot rewind the pool.
    for(int fail=1;fail<=3;fail++){
        fresh();dma_used=20000;xhci_dma_checkpoint=512;regs[1]=0;
        halt_fail=fail==1;reset_fail=fail==2;cnr_fail=fail==3;
        assert(xhci_init(1)==-1&&dma_used==20000&&allocations==0);
        assert(arena[512]==0xa5);
    }
    fresh();initial_cnr=1;dma_used=20000;xhci_dma_checkpoint=512;
    assert(xhci_init(1)==-1&&dma_used==20000&&reset_count==0&&allocations==0);
    fresh();dma_used=20000;xhci_dma_checkpoint=512;devs[0].slot=1;
    assert(xhci_init(1)==-1&&dma_used==20000&&reset_count==0);
    devs[0].slot=0;ndev=1;assert(xhci_init(1)==-1&&reset_count==0);
    fresh();dma_used=20000;xhci_dma_checkpoint=512;cmd_wait.poisoned=1;
    assert(xhci_init(1)==0&&dma_used<20000&&!cmd_wait.poisoned&&ev_deq==0&&ev_ccs==1);
    assert(cmd_ring.enq==0&&cmd_ring.pcs==1);
    mode=1;assert(cmd(0,0,0,9<<10,10)==0);

    // Real boot function: exactly one reset/rescan, or none when devices exist.
    fresh();scan_failures=1;usbhid_init();assert(scans==2&&reset_count==2&&!cmd_wait.poisoned);
    fresh();scan_failures=2;usbhid_init();assert(scans==2&&reset_count==2&&cmd_wait.poisoned);
    for(int fail=1;fail<=4;fail++){
        fresh();scan_failures=1;fail_recovery=fail;usbhid_init();
        assert(scans==1&&reset_count==((fail==1||fail==3)?1:2)&&!usb_ok);
    }
    fresh();scan_failures=1;scan_live=1;usbhid_init();assert(scans==1&&reset_count==1);
    u32 attempted=0;assert(xhci_boot_recovery_claim(&attempted,1,0,0));
    assert(!xhci_boot_recovery_claim(&attempted,1,0,0));
    puts("xhci production command/reset/boot: correlation, stale/high-pointer/nested/timeout/late events; DMA retirement; one-shot recovery success/failure/live-device gates passed");
}
'''
with tempfile.TemporaryDirectory(prefix='xhci-command-') as temporary:
    c = Path(temporary) / 'test.c'
    c.write_text(prelude + '\nstatic void command_event(trb_t *e){\n' + event + '\n}\n' + bodies + test)
    binary = Path(temporary) / 'test'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-I' + str(ROOT / 'src/kernel'), str(c), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
