/* SPDX-License-Identifier: GPL-2.0-or-later
 * RSA-2048, fixed exponent 65537, strict PKCS#1 v1.5 SHA-256 encoding.
 * All operands are public. Never use these routines for private operations. */
#pragma once
#include <stdint.h>
#include <string.h>
#include "../src/lib/sha256.h"
static const uint32_t modulus[64]={
#include "cart-key.inc"
};
static int at_least_n(const uint32_t *a){
    for(int i=63;i>=0;i--)if(a[i]!=modulus[i])return a[i]>modulus[i];
    return 1;
}
static void add_mod(uint32_t *a,const uint32_t *b){
    uint64_t carry=0;
    for(int i=0;i<64;i++){
        carry+=(uint64_t)a[i]+b[i];a[i]=(uint32_t)carry;carry>>=32;
    }
    if(carry||at_least_n(a)){
        uint64_t borrow=0;
        for(int i=0;i<64;i++){
            uint64_t d=(uint64_t)a[i]-modulus[i]-borrow;
            a[i]=(uint32_t)d;borrow=d>>63;
        }
    }
}
static void mul_mod(uint32_t *a,const uint32_t *b){
    uint32_t t[64]={0};
    for(int i=2047;i>=0;i--){
        add_mod(t,t);
        if((b[i/32]>>(i%32))&1)add_mod(t,a);
    }
    memcpy(a,t,sizeof t);
}
static int trusted(const uint8_t *data,unsigned n){
    if(n<256)return 0;
    const uint8_t *sig=data+n-256;
    uint32_t x[64]={0},s[64];
    for(unsigned i=0;i<256;i++)x[i/4]|=(uint32_t)sig[255-i]<<(8*(i%4));
    if(at_least_n(x))return 0;
    memcpy(s,x,sizeof s);
    for(int i=0;i<16;i++)mul_mod(x,x);
    mul_mod(x,s);
    static const uint8_t der[]={0x30,0x31,0x30,0x0d,6,9,0x60,0x86,0x48,1,0x65,3,4,2,1,5,0,4,32};
    uint8_t expect[256];
    expect[0]=0;expect[1]=1;memset(expect+2,255,202);expect[204]=0;
    memcpy(expect+205,der,sizeof der);
    sha256(data,n-256,expect+224);
    for(unsigned i=0;i<256;i++)if(((uint8_t*)x)[i]!=expect[255-i])return 0;
    return 1;
}
