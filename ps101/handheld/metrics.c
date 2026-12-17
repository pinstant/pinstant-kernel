#include "quakedef.h"
void player_trace(void (*logline)(const char *)) {
    if(cl.worldmodel && cl.viewentity>0 && cl.viewentity<cl.num_entities) {
        char buf[80];
        float *p=cl_entities[cl.viewentity].origin;
        snprintf(buf,sizeof buf,"PLAYER %d %d %d dest=%d up=%s\n",(int)p[0],(int)p[1],(int)p[2],key_dest,keybindings[128]?keybindings[128]:"NONE");
        logline(buf);
    }
}
