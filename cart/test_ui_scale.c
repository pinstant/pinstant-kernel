/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include "ui_scale.h"

static uint8_t disk[8];
static int available = 1, writable = 1, opened, corrupt;

int bank_open(int write){
    assert(!opened);
    return opened = available && (!write || writable);
}
void bank_close(void){assert(opened);opened=0;}
int bank_read(const char *name,void *dst,unsigned n){
    assert(opened && !strcmp(name,"PINUI.DAT") && n==sizeof disk);
    memcpy(dst,disk,n);
    return n;
}
int bank_write(const char *name,const void *data,unsigned n){
    assert(opened && !strcmp(name,"PINUI.DAT") && n==sizeof disk);
    memcpy(disk,data,n);
    if(corrupt)disk[7]^=1;
    return 1;
}
int main(void){
    assert(!dash_scale_read());
    for(int percent=100;percent<=200;percent+=25){
        assert(!dash_scale_write(percent));
        assert(dash_scale_read()==percent);
    }
    writable=0;
    assert(dash_scale_write(125)<0 && dash_scale_read()==200);
    writable=corrupt=1;
    assert(dash_scale_write(150)<0 && !dash_scale_read());
    available=0;
    assert(!dash_scale_read() && dash_scale_write(100)<0 && !opened);
}
