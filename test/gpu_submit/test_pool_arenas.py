"""Two-arena GPU pool through the production allocator (v3d_pool.h) and the
production BO create / create_at / free functions sliced from v3d.c, plus a
check that the second arena's fixed range collides with nothing claimed
(the background program pool included)."""
from pathlib import Path
import re,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
src=root/'src/kernel'
gpu=(src/'v3d.c').read_text();pool_h=(src/'v3d_pool.h').read_text();mmu=(src/'mmu.c').read_text()
functions=gpu[gpu.index('int v3d_bo_create('):gpu.index('int v3d_up(void)')]

# --- layout: the fixed range against every other fixed claim in the sources ---
def num(text,pattern):return int(re.search(pattern,text)[1].rstrip('uUlL'),0)
base=num(pool_h,r'#define V3D_POOL2_BASE\s+(0x[0-9A-Fa-f]+)');size=num(pool_h,r'#define V3D_POOL2_MB\s+(\d+)')<<20
assert (base,size)==(0x1C000000,256<<20)
assert base%(2<<20)==0 and size%(2<<20)==0                      # whole 2 MB blocks for mmu.c
arm_ram_end=num(mmu,r'return (0x[0-9A-Fa-f]+)UL;\s+// typical 4 GB')
assert base+size<=arm_ram_end<0x40000000                         # ARM RAM below 1 GB: HVS bus alias and V3D identity map
claims={'kernel image':(0x80000,num((root/'link.ld').read_text(),r'ASSERT\(_end <= (0x[0-9A-Fa-f]+)')),
 'write queue':(num((src/'sysdrive.c').read_text(),r'#define WQ_DATA_ADDR (0x[0-9A-Fa-f]+)'),0x12800000),
 'sector cache':(num((src/'sysdrive.c').read_text(),r'#define RC_DATA_ADDR (0x[0-9A-Fa-f]+)'),0x12C00000),
 'persistent log':(num((src/'klog.c').read_text(),r'#define KLOG_PERSIST_ADDR (0x[0-9A-Fa-f]+)'),None),
 'firmware device tree':(0x2E000000,0x30000000),
 'guest window glass':(num((src/'guest.c').read_text(),r'#define GUEST_GLASS_MEM_ADDR (0x[0-9A-Fa-f]+)'),
                       num((src/'guest.c').read_text(),r'#define GUEST_GLASS_MEM_ADDR (0x[0-9A-Fa-f]+)')+num((src/'guest.c').read_text(),r'#define GUEST_GLASS_MEM_BYTES (0x[0-9A-Fa-f]+)'))}
claims['persistent log']=(claims['persistent log'][0],claims['persistent log'][0]+(2<<20))
loader=(src/'loader.c').read_text();slots=re.findall(r'\{ (0x[0-9A-F]+)ULL, (0x[0-9A-F]+)ULL \}',loader[loader.index('slot_mem[SLOT_BG0]'):loader.index('bg_mem[')])
assert len(slots)==5   # game, shell, guest, micro, Duo
second=tuple(int(x,0) for x in slots.pop())
game=tuple(int(x,0) for x in slots[0])
assert second==(game[0]+game[1]//2,game[1]//2)  # partitions the game slot
for n,(b,s) in enumerate(slots):claims['slot %d'%n]=(int(b,0),int(b,0)+int(s,0))
bgh=(src/'bgsched.h').read_text()
pool_lo=(num(bgh,r'#define BGPOOL_LO_BASE\s+(0x[0-9A-Fa-f]+)'),num(bgh,r'#define BGPOOL_LO_END\s+(0x[0-9A-Fa-f]+)'))
pool_hi=(num(bgh,r'#define BGPOOL_HI_BASE\s+(0x[0-9A-Fa-f]+)'),arm_ram_end)   # cut at the ARM RAM end the firmware reports
assert num(bgh,r'#define BGPOOL_HI_CAP\s+(0x[0-9A-Fa-f]+)')<=0x3C000000
claims['background pool (low)']=pool_lo;claims['background pool (high)']=pool_hi
assert (pool_lo[1]-pool_lo[0]+pool_hi[1]-pool_hi[0])>>22==77   # 308 MB of 4 MB granules on a 4 GB Pi 400 (gpu_mem=64; the old pak range joined in OS 7.2)
claims['second GPU arena']=(base,base+size)
for x,(l1,h1) in claims.items():   # no two fixed claims overlap
    for y,(l2,h2) in claims.items():
        assert x==y or h1<=l2 or h2<=l1,x+' overlaps '+y
del claims['second GPU arena']
for name,(lo,hi) in claims.items():
    assert hi<=base or lo>=base+size,'second GPU arena overlaps '+name
assert pool_lo[1]==base and claims['persistent log'][0]==base+size   # exactly the gap between them (the old pak range is the pool's since OS 7.2)
# the kernel maps it non-cacheable, the GPU page table maps every arena, and the totals cover both
assert 'V3D_POOL2_BASE' in mmu and 'ATTR_NC' in mmu[mmu.index('V3D_POOL2_BASE'):mmu.index('V3D_POOL2_BASE')+200]
assert 'for (int i = 0; i < V3D_POOL_ARENAS; i++)\n        map_pages(' in gpu.replace('\r\n','\n')
assert '(uint8_t *)(uintptr_t)V3D_POOL2_BASE, V3D_POOL2_BYTES' in gpu

prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "v3d.h"
#include "v3d_pool.h"
#define A0 (64u*4096u)
#define A1 (96u*4096u)
#define GAP (16u*4096u)
/* Static and linked non-PIE: BO addresses must fit 32 bits, as on the console. */
static uint8_t memory[A0+GAP+A1] __attribute__((aligned(4096)));
static uint32_t off0[V3D_ARENA_MAX_FREE(A0)],len0[V3D_ARENA_MAX_FREE(A0)],off1[V3D_ARENA_MAX_FREE(A1)],len1[V3D_ARENA_MAX_FREE(A1)];
static struct v3d_arena arenas[V3D_POOL_ARENAS];
static uint32_t pool_peak;
uint32_t v3d_pool_used(void){return v3d_pool_total(arenas,V3D_POOL_ARENAS,1);}
static unsigned drains;
void v3d_wait_idle(void){drains++;}
static void zero(void *p,uint32_t n){memset(p,0,n);}
'''
test=r'''
static int in0(const struct v3d_bo *b){return (uint8_t*)b->map>=arenas[0].base && (uint8_t*)b->map+b->size<=arenas[0].base+A0;}
static int in1(const struct v3d_bo *b){return (uint8_t*)b->map>=arenas[1].base && (uint8_t*)b->map+b->size<=arenas[1].base+A1;}
static int floor_state(void){return !arenas[0].used && !arenas[0].top && !arenas[0].nfree && !arenas[1].used && !arenas[1].top && !arenas[1].nfree;}
int main(void){
 /* Arena 1 sits above arena 0 with unowned memory between them, as on the console. */
 assert((uintptr_t)memory+sizeof memory<=0xFFFFFFFFu);memset(memory,0xa5,A0+GAP+A1);
 arenas[0]=(struct v3d_arena){memory,A0,0,0,0,V3D_ARENA_MAX_FREE(A0),off0,len0,0};
 arenas[1]=(struct v3d_arena){memory+A0+GAP,A1,0,0,0,V3D_ARENA_MAX_FREE(A1),off1,len1,0};
 struct v3d_bo a={0},b={0},c={0},d={0},e={0},f={0};

 /* Order: arena 0 first; what does not fit there goes to arena 1, and arena 0's remainder is still used. */
 assert(!v3d_bo_create(&a,40*4096) && in0(&a) && a.offset==(uint32_t)(uintptr_t)a.map && a.size==40*4096);
 for(uint32_t i=0;i<a.size;i++)assert(!((uint8_t*)a.map)[i]);          // zeroed
 assert(!v3d_bo_create(&b,30*4096) && in1(&b) && b.map==arenas[1].base); // 24 pages left in arena 0: not enough
 assert(!v3d_bo_create(&c,24*4096) && in0(&c));                           // exactly the rest of arena 0
 assert(arenas[0].used==A0 && arenas[0].top==A0);
 assert(!v3d_bo_create(&d,1) && in1(&d) && d.size==4096);                // rounded to a page
 /* No BO spans arenas or the gap: 66 pages are free in arena 1 only as one piece of 65. */
 assert(arenas[1].bytes-arenas[1].used==65*4096);
 assert(v3d_bo_create(&e,66*4096)==-1 && !e.map && !e.size);
 assert(v3d_bo_create(&e,A0+A1)==-1 && v3d_bo_create(&e,0)==-1 && v3d_bo_create(&e,0xFFFFFFFFu)==-1);
 /* Exhaust arena 1 too. */
 assert(!v3d_bo_create(&e,65*4096) && in1(&e));
 assert(v3d_pool_used()==A0+A1 && pool_peak==A0+A1 && arenas[0].peak==A0 && arenas[1].peak==A1);
 assert(v3d_bo_create(&f,4096)==-1 && v3d_pool_used()==A0+A1);
 for(uint32_t i=0;i<GAP;i++)assert(memory[A0+i]==0xa5);                   // nothing wrote between the arenas

 /* Free and reuse: a hole in the higher arena is reused there; a hole in arena 0 is preferred again. */
 void *b_at=b.map;uint32_t b_va=b.offset;
 v3d_bo_free(&b);assert(!b.map && !b.size && !b.offset && drains==1 && arenas[1].nfree==1);
 assert(!v3d_bo_create(&f,10*4096) && f.map==b_at);                       // first fit in the hole
 void *c_at=c.map;v3d_bo_free(&c);assert(arenas[0].top==40*4096 && !arenas[0].nfree);
 assert(!v3d_bo_create(&c,8*4096) && c.map==c_at && in0(&c));
 assert(!v3d_bo_create(&b,20*4096) && in1(&b) && b.map==(uint8_t*)b_at+10*4096); // 16 pages left in arena 0, 20 in arena 1's hole
 (void)b_va;

 /* Restore at a fixed address in either arena; never across an end, in the gap, or over a live BO. */
 uint32_t d_va=d.offset,c_va=c.offset;
 v3d_bo_free(&d);v3d_bo_free(&c);
 assert(v3d_bo_create_at(&d,d_va+4096,4096)==-1);                         // still e's page
 assert(!v3d_bo_create_at(&d,d_va,4096) && d.map==(void*)(uintptr_t)d_va && in1(&d));
 assert(!v3d_bo_create_at(&c,c_va+4096,2*4096) && in0(&c) && arenas[0].nfree==1); // hole left below it
 struct v3d_bo x={0};
 uint32_t end0=(uint32_t)(uintptr_t)(arenas[0].base+A0),gap=(uint32_t)(uintptr_t)(arenas[0].base+A0+4096);
 assert(v3d_bo_create_at(&x,end0-4096,2*4096)==-1);                        // crosses arena 0's end
 assert(v3d_bo_create_at(&x,gap,4096)==-1);                                // between the arenas
 assert(v3d_bo_create_at(&x,(uint32_t)(uintptr_t)(arenas[1].base+A1-4096),2*4096)==-1);
 assert(v3d_bo_create_at(&x,c_va+1,4096)==-1 && !x.map);
 assert(v3d_pool_find(arenas,2,(uintptr_t)arenas[1].base,A1)==&arenas[1] && !v3d_pool_find(arenas,2,(uintptr_t)arenas[1].base,A1+1));
 assert(v3d_pool_find(arenas,2,(uintptr_t)arenas[0].base+A0-12,12)==&arenas[0] && !v3d_pool_find(arenas,2,(uintptr_t)arenas[0].base+A0-11,12));
 assert(v3d_pool_free(arenas,2,gap,4096)==-1);

 /* Teardown in an order that leaves holes on the way: both arenas return to the floor. */
 uint32_t before=v3d_pool_used();
 v3d_bo_free(&a);v3d_bo_free(&e);v3d_bo_free(&f);v3d_bo_free(&d);v3d_bo_free(&b);v3d_bo_free(&c);
 v3d_bo_free(&c);                                                           // freeing twice is harmless
 assert(before && floor_state() && !v3d_pool_used() && pool_peak==A0+A1);
 /* ...and the whole of each arena is one piece again. */
 assert(!v3d_bo_create(&a,A0) && in0(&a) && !v3d_bo_create(&b,A1) && in1(&b) && v3d_bo_create(&c,4096)==-1);
 v3d_bo_free(&b);v3d_bo_free(&a);assert(floor_state());

 /* Many small BOs across both arenas, freed alternately then fully: every hole is tracked. */
 enum{N=(A0+A1)/4096};static struct v3d_bo many[N];
 for(unsigned i=0;i<N;i++)assert(!v3d_bo_create(&many[i],4096));
 assert(v3d_bo_create(&x,4096)==-1);
 for(unsigned i=0;i<N;i+=2)v3d_bo_free(&many[i]);
 assert(arenas[0].nfree==A0/4096/2 && arenas[1].nfree==A1/4096/2 && v3d_bo_create(&x,2*4096)==-1);
 for(unsigned i=0;i<N;i+=2)assert(!v3d_bo_create(&many[i],4096));
 for(unsigned i=0;i<N;i++)v3d_bo_free(&many[N-1-i]);
 assert(floor_state());
 puts("GPU pool arenas PASS: lower arena first, no BO across arenas, each arena exhausted, hole reuse, fixed-address restore, teardown to floor, fixed range clear of every other claim");
}
'''
with tempfile.TemporaryDirectory() as directory:
    c=Path(directory)/'test.c';exe=Path(directory)/'test'
    c.write_text(prefix+functions+test)
    subprocess.run(['cc','-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fno-pie','-no-pie','-fsanitize=address,undefined','-I'+str(src),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
