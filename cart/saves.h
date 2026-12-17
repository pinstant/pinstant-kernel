/* SPDX-License-Identifier: GPL-2.0-or-later
 * Built-in Engine 2 players. One writer, two alternating FAT records.
 * Hash the stable game ID, including its separator, and the logical key. */
#ifndef SAVE_CAP
#define SAVE_CAP 4096
#define SAVE_PREFIX "S"
#endif
struct save_record {
    uint8_t digest[32];
    char magic[4];
    uint32_t seq,size,reserved;
    uint8_t owner[32],data[SAVE_CAP];
};
_Static_assert(sizeof(struct save_record)==80+SAVE_CAP,"save layout");
static struct save_record saves[2];
static int save_valid(struct save_record *s){
    uint8_t digest[32];
    sha256(s->magic,sizeof *s-32,digest);
    return s->seq&&s->size<=sizeof s->data&&!s->reserved&&!memcmp(s->digest,digest,32);
}
static int save_io(const char *name,void *out,const void *in,unsigned n){
    if(playing<0||!name||!*name||(!out&&!in)||(in&&n>SAVE_CAP))return -1;
    unsigned len=0;
    for(;name[len];len++){
        char c=name[len];
        if(len>=31||!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                       c=='-'||c=='_'||(len&&c=='.')))return -1;
    }
    const char *id=items[playing].meta.id;
    uint8_t owner[32];
    sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx,id,strlen(id)+1);
    sha256_update(&ctx,name,len);
    sha256_final(&ctx,owner);
    char path[]=SAVE_PREFIX "0000000.00A";
    for(unsigned j=0;j<9;j++)
        path[1+j+(j>=7)]="0123456789ABCDEF"[(owner[j/2]>>(j%2?0:4))&15];
    if(!bank_open(in!=NULL))return -1;
    int best=-1,unsafe=0;
    unsigned seq=0;
    for(int i=0;i<2;i++){
        path[11]='A'+i;
        struct save_record *s=&saves[i];
        int size=bank_read(path,s,sizeof *s);
        if(!size)continue;
        if(size<80||memcmp(s->magic,"PSV1",4)||memcmp(s->owner,owner,32)){
            unsafe=1;continue;
        }
        if(size==sizeof *s&&save_valid(s)&&s->seq>seq){best=i;seq=s->seq;}
    }
    if(!in){
        bank_close();
        if(best<0)return -1;
        unsigned size=saves[best].size;
        memcpy(out,saves[best].data,n<size?n:size);
        return size;
    }
    if(unsafe||seq==UINT32_MAX){bank_close();return -1;}
    if(best>=0&&saves[best].size==n&&!memcmp(saves[best].data,in,n)){
        bank_close();return 0;
    }
    int side=best==0;
    path[11]='A'+side;
    struct save_record *s=&saves[side];
    memset(s,0,sizeof *s);
    memcpy(s->magic,"PSV1",4);
    s->seq=seq+1;s->size=n;
    memcpy(s->owner,owner,32);
    memcpy(s->data,in,n);
    sha256(s->magic,sizeof *s-32,s->digest);
    int ok=bank_write(path,s,sizeof *s);
    bank_close();
    if(!ok||!bank_open(0))return -1;
    struct save_record *check=&saves[1-side];
    ok=bank_read(path,check,sizeof *check)==sizeof *check&&!memcmp(s,check,sizeof *s);
    bank_close();
    return ok?0:-1;
}
static int CART_CALL save_read(const char *key,void *p,uint32_t n){
    return save_io(key,p,NULL,n);
}
static int CART_CALL save_write(const char *key,const void *p,uint32_t n){
    return save_io(key,NULL,p,n);
}
