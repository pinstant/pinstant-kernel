#include "pocket.h"
static volatile float f=3.5f;
void apps(unsigned k){
    REPORT[34]=(unsigned)(f*f);
    storage_init();library_scan();
#ifdef SMOKE
    REPORT[44]=nes_test();
#else
    menu();
#endif
}
