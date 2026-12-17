// SPDX-License-Identifier: GPL-2.0-or-later
// Keep boot services alive. The launcher owns all update writes.
#include <efi.h>
#include "pocket.h"
#include "network.h"

#define ARENA (128u << 20)
#define STACK (4u << 20)
static EFI_SYSTEM_TABLE *st;
static EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
static unsigned int surface[HEIGHT][WIDTH];
unsigned char *fb=(unsigned char *)surface;
unsigned width=WIDTH, height=HEIGHT, pitch=WIDTH*4;
volatile unsigned REPORT[128];
static uint64_t epoch, cycles_per_ms;
static unsigned out_w, out_h, left, top;
static unsigned *scaled;
static unsigned xmap[1920];
static int screen_error;
extern void libc_heap_init(void *,size_t);
extern int open_library(EFI_HANDLE,EFI_BOOT_SERVICES *);
extern void close_library(void);

static uint64_t cycles(void){
    unsigned lo,hi;
    __asm__ volatile("rdtsc":"=a"(lo),"=d"(hi));
    return ((uint64_t)hi<<32)|lo;
}
unsigned ticks(void){
    // Portable dashboard and emulators use a wrapping 24 MHz clock.
    return (unsigned)(((cycles()-epoch)*24000)/cycles_per_ms);
}
void delay_ms(unsigned ms){
    if(ms)st->BootServices->Stall((UINTN)ms*1000);
}
void center(const char *s,int y,unsigned c,int z){
    drawStringAA(s,(WIDTH-textWidthAA(s,z))/2,y,c,z);
}
static unsigned initial_mode,source_w,source_h;
static int setup_display(void){
    initial_mode=gop->Mode->Mode;
    // Prefer a native one-to-one 1080p scan-out. Use 720p as a fallback,
    // then fit and letterbox within the mode supplied by the firmware.
    unsigned best=initial_mode,score=0;
    for(UINT32 i=0;i<gop->Mode->MaxMode;i++){
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info=NULL;
        UINTN len=0;
        if(EFI_ERROR(gop->QueryMode(gop,i,&len,&info)))continue;
        unsigned w=info->HorizontalResolution,h=info->VerticalResolution;
        unsigned rank=w==1920&&h==1080?3:w==1280&&h==720?2:w*9==h*16&&h>=720?1:0;
        if(rank>score){score=rank;best=i;}
        st->BootServices->FreePool(info);
    }
    if(best!=initial_mode)gop->SetMode(gop,best);
    scaled=malloc(1920*1440*4);
    return scaled&&gop->Mode->Info->HorizontalResolution>=640&&
           gop->Mode->Info->VerticalResolution>=480;
}

#ifdef PIN_DASH_CARTS
#include "display.h"
#include "hda.h"
#endif
void pc_present(const unsigned *src,unsigned sw,unsigned sh){
    if(screen_error)return;
    if(sw!=source_w||sh!=source_h){
        source_w=sw;source_h=sh;
        unsigned w=gop->Mode->Info->HorizontalResolution,h=gop->Mode->Info->VerticalResolution;
        out_w=w<1920?w:1920;
        out_h=out_w*sh/sw;
        if(out_h>h){out_h=h;out_w=h*sw/sh;}
        left=(w-out_w)/2;top=(h-out_h)/2;
        for(unsigned x=0;x<out_w;x++)xmap[x]=x*sw/out_w;
        EFI_GRAPHICS_OUTPUT_BLT_PIXEL black={0};
        gop->Blt(gop,&black,EfiBltVideoFill,0,0,0,0,w,h,0);
#ifdef PIN_DASH_CARTS
        display_reset(sw,sh);
#endif
    }
#ifdef PIN_DASH_CARTS
    uint64_t started=cycles();
    if(direct){
        if(samples<17)damage.valid=0;
        area=scanout_damage(&damage,src,out_w);
    }
    if(use_scanout()){
        scanout_cart(&scan,out_w,out_h,src,xmap,scaled,&damage);
        display_measure(started,1);
        return;
    }
#endif
    if(out_w!=sw||out_h!=sh){
        unsigned prev=sh;
        for(unsigned y=0;y<out_h;y++){
            unsigned row=y*sh/out_h;
            unsigned *dst=scaled+y*out_w;
            if(prev==row)memcpy(dst,dst-out_w,out_w*4);
            else for(unsigned x=0;x<out_w;x++)dst[x]=src[row*sw+xmap[x]];
            prev=row;
        }
        src=scaled;
    }
    if(EFI_ERROR(gop->Blt(gop,(void*)src,EfiBltBufferToVideo,0,0,left,top,out_w,out_h,out_w*4)))
        screen_error=1;
#ifdef PIN_DASH_CARTS
    display_measure(started,0);
#endif
}
void flip(void){pc_present(surface[0],WIDTH,HEIGHT);}

static unsigned translate(EFI_INPUT_KEY k){
    switch(k.ScanCode){
    case SCAN_UP: return UP;
    case SCAN_DOWN: return DOWN;
    case SCAN_LEFT: return LEFT;
    case SCAN_RIGHT: return RIGHT;
    case SCAN_ESC: return START;
    case SCAN_F1: return FN;
    case SCAN_F5: return L2;
    case SCAN_F8: return R2;
    case SCAN_F10: return EXIT_TO_EFI;
    case SCAN_PAGE_UP: return L2;
    case SCAN_PAGE_DOWN: return R2;
    }
    switch(k.UnicodeChar){
    case 'w': case 'W': return UP;
    case 's': case 'S': return DOWN;
    case 'a': case 'A': return LEFT;
    case 'd': case 'D': return RIGHT;
    case 'q': case 'Q': return L1;
    case 'e': case 'E': return R1;
    case 'i': case 'I': return Y;
    case 'x': case 'X': return X;
    case ' ': case 13: return KEY_A;
    case 8: return KEY_B;
    case 9: return SELECT;
    case 27: return START;
    }
    return 0;
}

int pc_playing;
static char typed[17];
static int editing;
const char *pc_input_text(int active){
    editing=active;
    typed[0]=0;
    return typed;
}
unsigned buttons(void){
    if(pc_playing)lan_poll(0);
    // Simple Text Input reports presses and typematic repeats, no key-up.
    // Expire each key separately so overlapping direction/action presses work.
    static unsigned held, last[19];
    if(screen_error)return FN|EXIT_TO_EFI;
    unsigned now=ticks();
    int text=editing&&!pc_playing;
    unsigned n=0;
    if(text)held=0;
    for(unsigned i=0;i<19;i++)if(now-last[i]>2400000u)held&=~(1u<<i);
    for(int i=0;i<16;i++){
        EFI_INPUT_KEY key;
        if(EFI_ERROR(st->ConIn->ReadKeyStroke(st->ConIn,&key)))break;
        if(text){
            unsigned c=key.UnicodeChar;
            if(key.ScanCode==SCAN_ESC)c=27;
            if(key.ScanCode==SCAN_DOWN)c='\n';
            if(c>=32&&c<127)typed[n++]=(char)c;
            else if(c=='\b')typed[n++]=(char)c;
            else if(c==27||c=='\r'||c=='\t'||c=='\n'){typed[n++]=(char)c;break;}
            continue;
        }
        unsigned bit=translate(key);
        if(bit){
            if(bit & (UP|DOWN))held&=~(UP|DOWN);
            if(bit & (LEFT|RIGHT))held&=~(LEFT|RIGHT);
            last[__builtin_ctz(bit)]=now;held|=bit;
            // The next character may belong to a text field opened by Enter.
            if(!pc_playing&&bit==KEY_A)break;
        }
    }
    typed[n]=0;
    return held;
}

void controls(void){
    if(screen_error)return;
    release(~0u);
    for(;;){
        if(lan_poll(1))return;
        unsigned keys=lan_busy()?0:buttons();
        if(keys&(FN|KEY_B|EXIT_TO_EFI))break;
        char line[90];
        clearScreen(BG);
        logo_lockup_small(28,20,1000);
        label(465,29,"PC   /   UEFI",PINK,1);
        snprintf(line,sizeof line,"%u x %u display    /    %u games    /    %s",
            gop->Mode->Info->HorizontalResolution,gop->Mode->Info->VerticalResolution,
            REPORT[42]+1,REPORT[35]==2?"Boot volume online":"Built-in games");
        label(320,103,line,INK,0);
        const unsigned bits[]={UP,DOWN,LEFT,RIGHT,KEY_A,KEY_B,START,SELECT,L1,R1,X,Y,L2,R2};
        const char *names[]={"Up","Down","Left","Right","Enter","Back","Esc","Tab","Q","E","X","I","F5","F8"};
        for(int i=0;i<14;i++){
            int x=20+86*(i%7),y=156+67*(i/7),on=!!(keys&bits[i]);
            fillRect(x,y,80,61,on?PINK:PANEL);
            label(x+40,y+18,names[i],on?BG:INK,0);
        }
        snprintf(line,sizeof line,"LAN   %s     /     %s",lan_status(),lan_build());
        label(320,311,lan_progress()?lan_progress():line,PINK,0);
        label(320,347,!strcmp(lan_status(),"No UEFI Ethernet driver")?
              "Check UEFI network stack and wired LAN settings":
              "Esc   Start      X   Pause      NES   F5 / F8   Save / Load",MUTED,0);
        label(320,413,"F1   Back",PINK,1);
        flip();if(!lan_busy())delay_ms(30);
    }
    release(FN|KEY_B|EXIT_TO_EFI);
}

// The firmware's own stack can be too small for the dashboard and decoders.
extern void run_on_stack(void *,void (*)(void));
__asm__(".text\nrun_on_stack:\n"
        "push %rbp\nmov %rsp,%rbp\nmov %rdi,%rsp\nand $-16,%rsp\n"
        "call *%rsi\nmov %rbp,%rsp\npop %rbp\nret\n");

#ifdef PIN_DASH_CARTS
#include "../cart/shelf.h"
unsigned cart_clock_us(void){return (unsigned)((cycles()-epoch)*1000/cycles_per_ms);}
void cart_sync(uint8_t *p,unsigned n){__asm__ volatile("mfence":::"memory");}
unsigned cart_keys(void){
    unsigned k=buttons();
    return (k&LEFT?4:0)|(k&RIGHT?8:0)|(k&UP?1:0)|(k&DOWN?2:0)|
           (k&KEY_A?16:0)|(k&(FN|START|KEY_B|EXIT_TO_EFI)?32:0);
}
void cart_display(const unsigned *pixels){
    static unsigned prev;
    pc_present(pixels,320,240);
    do{lan_poll(0);delay_ms(1);}while(ticks()-prev<800000);
    prev=ticks();
}
void *cart_code_alloc(unsigned bytes){
    EFI_PHYSICAL_ADDRESS code=0;
    if(EFI_ERROR(st->BootServices->AllocatePages(AllocateAnyPages,EfiLoaderCode,(bytes+4095)/4096,&code)))
        return NULL;
    return (void*)(uintptr_t)code;
}
unsigned full_keys(void){
    unsigned k=buttons();
    return (k&LEFT?4:0)|(k&RIGHT?8:0)|(k&UP?1:0)|(k&DOWN?2:0)|
           (k&KEY_A?16:0)|(k&KEY_B?32:0)|(k&X?64:0)|(k&START?128:0)|
           (k&L1?256:0)|(k&R1?512:0)|(k&Y?1024:0)|(k&(FN|EXIT_TO_EFI)?768:0);
}
void full_display(const unsigned *p,unsigned w,unsigned h,unsigned stride){
    static unsigned last;
    if(w==stride)pc_present(p,w,h);
    do{lan_poll(0);delay_ms(1);}while(cart_clock_us()-last<16667);
    last=cart_clock_us();
}
void *full_alloc(unsigned bytes){return cart_code_alloc(bytes);}
void full_free(void *image,unsigned bytes){
    st->BootServices->FreePages((uintptr_t)image,(bytes+4095)/4096);
}
void cart_code_free(void *image,unsigned bytes){
    st->BootServices->FreePages((uintptr_t)image,(bytes+4095)/4096);
}
#endif
static void desktop_main(void){
    library_scan();
#ifdef PIN_DASH_CARTS
    shelf_init();
#endif
    menu();
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *table){
    st=table;
    EFI_BOOT_SERVICES *bs=st->BootServices;
    EFI_GUID guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    if(!st->ConIn||!st->ConOut)return EFI_UNSUPPORTED;
    BOOLEAN cursor=st->ConOut->Mode->CursorVisible;
    EFI_STATUS rc=bs->HandleProtocol(st->ConsoleOutHandle,&guid,(void **)&gop);
    if(EFI_ERROR(rc))rc=bs->LocateProtocol(&guid,NULL,(void **)&gop);
    if(EFI_ERROR(rc)||!gop||!gop->Mode||!gop->Mode->Info){
        st->ConOut->OutputString(st->ConOut,L"Pinstant needs a UEFI graphics output.\r\n");
        return EFI_UNSUPPORTED;
    }
    void *memory=NULL;
    rc=bs->AllocatePool(EfiLoaderData,ARENA+STACK+16,&memory);
    if(EFI_ERROR(rc))return rc;
    uintptr_t base=((uintptr_t)memory+15)&~(uintptr_t)15;
    libc_heap_init((void *)base,ARENA);
    struct pc_boot *boot=NULL;
    EFI_GUID loaded=EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE *info;
    if(!EFI_ERROR(bs->HandleProtocol(image,&loaded,(void **)&info)) &&
       info->LoadOptions && info->LoadOptionsSize==sizeof(struct pc_boot)){
        struct pc_boot *b=info->LoadOptions;
        if(b->magic==PC_BOOT_MAGIC)boot=b;
    }
    if(!boot)bs->SetWatchdogTimer(0,0,0,NULL);
    st->ConOut->EnableCursor(st->ConOut,FALSE);
    epoch=cycles();
    delay_ms(25);
    cycles_per_ms=(cycles()-epoch)/25;
    if(setup_display() && cycles_per_ms){
#ifdef PIN_DASH_CARTS
        display_probe();
        hda_probe();
#endif
        REPORT[35]=open_library(image,bs)?2:0;
        lan_init(image,table,boot);
        pc_store_setup(table);
        run_on_stack((void *)(base+ARENA+STACK),desktop_main);
        lan_stop();
        close_library();
        rc=screen_error?EFI_DEVICE_ERROR:EFI_SUCCESS;
    }else rc=EFI_UNSUPPORTED;
    bs->FreePool(memory);
    if(gop->Mode->Mode!=initial_mode)gop->SetMode(gop,initial_mode);
    st->ConOut->ClearScreen(st->ConOut);
    st->ConOut->EnableCursor(st->ConOut,cursor);
    if(EFI_ERROR(rc))st->ConOut->OutputString(st->ConOut,L"Pinstant display unavailable.\r\n");
    return rc;
}
