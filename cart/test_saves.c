/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "shelf.h"
#include "../src/lib/sha256.h"
#include "cart_save.h"
#include <assert.h>
#include <stdio.h>
static int playing;
static struct {struct cart_meta meta;} items[1];
#include "saves.h"
static struct {char path[13];struct save_record record;} files[8];
static int count,writes,fault;
int bank_open(int writing){return !(writing&&fault==1);}
void bank_close(void){}
int bank_read(const char *path,void *data,unsigned capacity){
    assert(capacity==sizeof(struct save_record));
    if(fault==2)return -1;
    for(int i=0;i<count;i++)if(!strcmp(path,files[i].path)){
        memcpy(data,&files[i].record,capacity);return capacity;
    }
    return 0;
}
int bank_write(const char *path,const void *data,unsigned n){
    if(fault==3)return 0;
    int i=0;
    while(i<count&&strcmp(path,files[i].path))i++;
    if(i==count){assert(count<8);strcpy(files[count++].path,path);}
    else assert(bank_owner((const uint8_t*)&files[i].record,80,data,n));
    memcpy(&files[i].record,data,n);
    if(fault==4)files[i].record.data[0]^=1;
    writes++;
    return 1;
}
int main(void){
    struct cart_engine2 e={0};
    struct cart_api *a=&e.pgl.surface.base.v1;
    a->size=sizeof e;a->major=1;a->level=5;a->features=CART_CORE2;
    e.save_read=save_read;e.save_write=save_write;
    strcpy(items[0].meta.id,"org.game.one");
    char buf[4097]={0};
    assert(!cart_has_saves(a));
    a->features|=CART_SAVE;
    assert(cart_has_saves(a));
    assert(cart_save_read(a,"slot",buf,4)<0);
    assert(cart_save_write(a,"../file",buf,4)<0);
    assert(cart_save_write(a,"slot",buf,4097)<0);
    assert(!cart_save_write(a,"slot","one",4));
    assert(!cart_save_write(a,"slot","one",4)&&writes==1);
    assert(!cart_save_write(a,"slot","two",4));
    assert(cart_save_read(a,"slot",buf,2)==4&&!memcmp(buf,"tw",2)&&!buf[2]);
    for(fault=1;fault<=4;fault++)assert(cart_save_write(a,"slot","bad",4)<0);
    fault=0;
    assert(cart_save_read(a,"slot",buf,4)==4&&!strcmp(buf,"two"));
    assert(!cart_save_write(a,"slot","new",4));
    files[0].record.owner[0]^=1;
    assert(cart_save_write(a,"slot","bad",4)<0);
    assert(cart_save_read(a,"slot",buf,4)==4&&!strcmp(buf,"two"));
    strcpy(items[0].meta.id,"org.game.two");
    assert(cart_save_read(a,"slot",buf,4)<0);
    assert(!cart_save_write(a,"slot",buf,4096));
    assert(cart_save_read(a,"slot",buf,4096)==4096);
    assert(cart_save_read(a,"other",buf,4)<0);
    puts("PASS save isolation, collision, readback, fallback, failures and bounds");
}
