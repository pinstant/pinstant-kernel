#include "nes.h"
#include "cart.h"
#include <stdio.h>
#include <stdlib.h>
int main(void){
    Nes n={0}; if(!nes_open(&n,cart,sizeof cart))return 1;
    for(int i=0;i<60;i++){
        n.input.port[0].joyp.left=i>10&&i<35;
        if(!nes_run(&n,emulator_get_ticks(n.core)+n.core->master_ticks_per_frame,0,0))return 1;
    }
    printf("Reference %u %08x\n",(unsigned)n.frames,nes_hash(n.pixels,sizeof n.pixels));nes_close(&n);
}
