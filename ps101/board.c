#include "board.h"
#include "draw.h"
#include "fb.h"

unsigned char *fb = (unsigned char *)0xbf900000;
unsigned int width=640, height=480, pitch=2560;
static int virtual_board;
#ifdef LOADER
static const unsigned bg=0;
#else
static const unsigned bg=0xff10182b;
#endif
void feed(void) {
    if (virtual_board) return;
    REG(0x10007008)=0x1971;
    REG(0x10000508)=((~REG(0x10000508)) & 0x80000000u) | 0x1971;
    __asm__ volatile("dsb sy" ::: "memory");
}
void delay(unsigned n) {
    while (n--) __asm__ volatile("nop");
}
void line(int row, const char *s) {
#ifdef SESSION
    extern void (*session_put)(const char *);
    session_put(s);
#endif
#ifdef LOADER
    int y=4+row*19;
#else
    int y=16+row*28;
#endif
    fillRect(12,y,616,20,bg);
    drawString(s,16,y,row ? 0xfff5f8ff : 0xff42e6bf,2);
    __asm__ volatile("dsb sy" ::: "memory");
    if (virtual_board) {
        while (*s) REG(0x09000000)=*s++;
        REG(0x09000000)='\n';
    }
}
void value(int row, const char *label, uint32_t n) {
    char buf[38];
    unsigned j=0;
    while (*label && j<27) buf[j++]=*label++;
    buf[j++]=' ';
    for (int i=28;i>=0;i-=4) buf[j++]="0123456789ABCDEF"[(n>>i)&15];
    buf[j]=0;
    line(row,buf);
}
void display(int virt, const char *title) {
    virtual_board=virt;
    feed();
    fillRect(0,0,640,480,bg);
    fillRect(0,0,6,480,0xff42e6bf);
    line(0,title);
}
_Noreturn void heartbeat(void) {
#ifdef SESSION
    extern _Noreturn void finish(void);
    finish();
#endif
    for (unsigned tick=0;;++tick) {
        feed();
        value(6,"LIVE",tick);
        delay(5000000);
    }
}
