/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stdint.h>
#include <string.h>
/* Never replace a different record type or a colliding save namespace. */
static inline int bank_owner(const uint8_t *old,unsigned n,const void *src,unsigned size){
    const uint8_t *next=src;
    if(n<36||size<36||memcmp(old+32,next+32,4))return 0;
    return !memcmp(old+32,"PCB2",4)||
        (n>=80&&size>=80&&!memcmp(old+32,"PSV1",4)&&!memcmp(old+48,next+48,32));
}
/* Maximum signed file size. Smaller builds may lower the local budget. */
#ifndef PCART_MAX
#define PCART_MAX (8u*1024*1024)
#endif
_Static_assert(PCART_MAX>=32768 && PCART_MAX<=8388608,"unsupported cart budget");
#define BANK_MAX (PCART_MAX+48)
struct cart_wire {
    char magic[4];
    uint32_t size,version,engine;
    char id[32],title[64],creator[48],category[24],release[24],description[176];
};
_Static_assert(sizeof(struct cart_wire)==384,"manifest layout");
struct cart_meta {
    char magic[4];
    uint32_t size,version,engine;
    char id[64],title[64],creator[48],category[24],release[24],description[176];
};
_Static_assert(sizeof(struct cart_meta)==416,"full cart manifest");
unsigned shelf_generation(void);
int shelf_count(void);
const struct cart_meta *shelf_get(int index);
int shelf_find(const char *id);
void shelf_init(void);
int cart_bank_size(const char *name);
#ifdef PIN_PROFILE_UEFI
void *cart_code_alloc(unsigned bytes);
void cart_code_free(void *image,unsigned bytes);
#endif
int shelf_play(int index);
void shelf_poll(void);
const char *shelf_command(const void *,unsigned);
const char *shelf_active(void);
unsigned shelf_frames(void);
/* Backends only see fixed, internally generated short filenames. */
int bank_open(int writing);
void bank_close(void);
int bank_read(const char *name,void *data,unsigned capacity);
int bank_write(const char *name,const void *data,unsigned size);
unsigned cart_keys(void);
unsigned cart_clock_us(void);
void cart_display(const unsigned *pixels);
void cart_sync(uint8_t *data,unsigned n);
#define CART_INFO(a,m) do { \
    strcpy((a)->id,(m)->id);strcpy((a)->title,(m)->title); \
    strcpy((a)->category,(m)->category);strcpy((a)->description,(m)->description); \
    strcpy((a)->creator_name,(m)->creator);strcpy((a)->version_name,(m)->release); \
    (a)->version=(m)->version;(a)->playable=1;(a)->sdk_api=1;(a)->size_bytes=(m)->size; \
} while(0)
