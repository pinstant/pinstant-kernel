/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "shelf.h"

/* Only replace our own eight-byte preference record. */
static const char scale_path[]="PINUI.DAT";
static int scale_record(const uint8_t *p,unsigned n){
    return n==8&&!memcmp(p,"PINDPI",6)&&p[6]+p[7]==255;
}

static inline int dash_scale_read(void){
    uint8_t data[8];
    if(!bank_open(0))return 0;
    int n=bank_read(scale_path,data,sizeof data);
    bank_close();
    return scale_record(data,n)?data[6]:0;
}
static inline int dash_scale_write(int percent){
    uint8_t data[8]={'P','I','N','D','P','I',percent,255-percent};
    if(!bank_open(1))return -1;
    int ok=bank_write(scale_path,data,sizeof data);
    bank_close();
    return ok&&dash_scale_read()==percent?0:-1;
}
