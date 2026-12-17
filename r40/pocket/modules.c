// Trusted, explicitly launched R40 games. SHA-256 detects corruption only.
#include "pocket.h"
#include "ff.h"
#include "gfx.h"
#include "snd.h"
#include "../../src/lib/sha256.h"
#include <pinstant/pin_shell.h>
extern float __aeabi_ul2f(uint64_t),floorf(float);
extern double sin(double),cos(double);
#define CODE ((unsigned char*)0x42100000)
#define TABLE ((uintptr_t*)0x42000000)
#define HOOK (*(void (**)(const struct pin_event *))0x42001000)
#define MAX_GAMES 24
typedef struct {
    char magic[8];
    uint32_t abi,bytes,memory,entry;
    char id[24],title[48];
    unsigned char hash[32];
} Header;
_Static_assert(sizeof(Header)==128,"R40 package format");
static struct { Header h;char path[96]; } list[MAX_GAMES];
static int total;
static int valid(const Header *h,unsigned size){
    if(memcmp(h->magic,"R40ARMv1",8)||h->abi!=1||h->bytes<4||
       h->bytes>h->memory||h->memory>7*1024*1024||size!=sizeof *h+h->bytes||
       (h->entry&3)||h->entry>h->bytes-4||h->id[23]||h->title[47]||
       h->id[0]<'a'||h->id[0]>'z'||!h->title[0])return 0;
    for(const char *p=h->id;*p;p++)
        if(!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='_'||*p=='-'))return 0;
    for(const char *p=h->title;*p;p++)if(*p<32||*p>126)return 0;
    return 1;
}
int module_find(const char *id){
    for(int i=0;i<total;i++)if(!strcmp(id,list[i].h.id))return i;
    return -1;
}
int module_scan(void){
    DIR d;FILINFO f;
    total=0;
    if(REPORT[35]!=2||f_opendir(&d,"0:/pinstant")!=FR_OK)return 0;
    for(int k=0;k<512&&total<MAX_GAMES;k++){
        if(f_readdir(&d,&f)!=FR_OK||!f.fname[0])break;
        size_t n=strlen(f.fname);
        if(n<5||n>80||f.fname[0]=='.'||(f.fattrib&(AM_DIR|AM_SYS|AM_HID))||strcasecmp(f.fname+n-4,".r40"))continue;
        snprintf(list[total].path,96,"0:/pinstant/%s",f.fname);
        FIL file;UINT got=0;Header *h=&list[total].h;
        if(f_open(&file,list[total].path,FA_READ)!=FR_OK)continue;
        int ok=f_read(&file,h,sizeof *h,&got)==FR_OK&&got==sizeof *h&&valid(h,f_size(&file));
        f_close(&file);
        if(ok&&module_find(h->id)<0)total++;
    }
    f_closedir(&d);
    // The SDK Snake module shares its existing tile and art.
    int s=module_find("snake");
    if(s>=0&&s!=total-1){
        __typeof__(list[0]) tmp=list[s];list[s]=list[total-1];list[total-1]=tmp;
    }
    REPORT[90]=total;
    return total-(s>=0);
}
int module_info(int index,struct pin_app_info *a){
    if(index<0||index>=total)return -1;
    const Header *h=&list[index].h;
    snprintf(a->id,sizeof a->id,"r40.%s",h->id);
    strcpy(a->title,h->title);strcpy(a->type,"game");strcpy(a->category,"Arcade");
    strcpy(a->creator_name,"Local ARMv7 game");
    strcpy(a->description,"Native game from HOME. Run only trusted builds. L1 + R1 returns to the dashboard.");
    a->size_bytes=sizeof *h+h->bytes;
    return 0;
}
static void update(void){pin_input_event_hook=HOOK;pin_input_update();}
#define pin_input_update update
#define F(x) (uintptr_t)&x,
static const uintptr_t imports[]={
#include "games/exports.inc"
};
#undef F
#undef pin_input_update
int game_run(int (*entry)(int,char**),int sdk_snake);
static int load_game(int index){
    FIL f;UINT n=0;Header h;
    if(f_open(&f,list[index].path,FA_READ)!=FR_OK)return 0;
    int ok=f_read(&f,&h,sizeof h,&n)==FR_OK&&n==sizeof h&&valid(&h,f_size(&f))
        &&!memcmp(&h,&list[index].h,sizeof h)
        &&f_read(&f,CODE,h.bytes,&n)==FR_OK&&n==h.bytes;
    f_close(&f);
    if(!ok)return 0;
    unsigned char digest[32];sha256_ctx c;
    sha256_init(&c);sha256_update(&c,&h,offsetof(Header,hash));
    sha256_update(&c,CODE,h.bytes);sha256_final(&c,digest);
    if(memcmp(digest,h.hash,32))return 0;
#ifdef BENCH
    // Never auto-run an unknown game in a scripted hardware test.
    char hex[65];sha256_init(&c);sha256_update(&c,&h,sizeof h);sha256_update(&c,CODE,h.bytes);
    sha256_final(&c,digest);sha256_hex(digest,hex);
    if(strcmp(hex,"0f7be797d0b74258749ce207769ea0db643ba53fe5418cbe270709a8c6949b5a")&&strcmp(hex,"bf4c86bf78daafbcc8c1b632f6763455bc8d4a7f9ff2d17b6e4f084cd3a5ad5e"))return 0;
#endif
    memset(CODE+h.bytes,0,h.memory-h.bytes);
    memcpy(TABLE,imports,sizeof imports);HOOK=NULL;
    // Publish freshly read instructions to the Cortex-A7 I-cache.
    for(uintptr_t p=(uintptr_t)CODE;p<(uintptr_t)CODE+h.bytes;p+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c11,1"::"r"(p):"memory");
    syncmem();
    __asm__ volatile("mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
    REPORT[91]=h.bytes;
    return 1;
}
int module_launch(int index){
    if(index<0||index>=total||!load_game(index)){REPORT[92]++;return -4;}
    const Header *h=&list[index].h;
    int rc=game_run((int(*)(int,char**))(CODE+h->entry),!strcmp(h->id,"snake"));
    HOOK=NULL;pin_input_event_hook=NULL;
    REPORT[93]++;
    return rc;
}
