/* Only touch the SD regulators on known MT6323 revisions, with the
 * stock MSDC1 pin mapping. Never change an active rail's voltage. */
#include "board.h"
#include "pmic.h"
const char *slot_setup(void) {
    unsigned mode=((REG(0x10005780)>>12)&7)<<16 | (REG(0x10005790)&0x7fff);
    /* L04 and earlier U01 sessions leave CMD, CLK and DAT0 in GPIO mode. */
    if (mode==0x1240) {
        REG(0x10005078)=0x7000;
        REG(0x10005784)=0x1000;
        REG(0x10005794)=9;
        __asm__ volatile("dsb sy" ::: "memory");
        mode=((REG(0x10005780)>>12)&7)<<16 | (REG(0x10005790)&0x7fff);
    }
    value(7,"MUX",mode);
    if (mode!=0x1249 + 0x10000) return "CHECK PIN MUX";
    unsigned cid,vmc,vmch,io,card;
    if (!read16(0x100,&cid)) return "PMIC READ";
    value(8,"PMIC",cid);
    if (cid!=0x1023 && cid!=0x2023) return "PMIC UNKNOWN";
    if (!read16(0x504,&vmc) || !read16(0x506,&vmch) ||
        !read16(0x52a,&io) || !read16(0x52c,&card)) return "POWER READ";
    value(9,"OLD",(vmc<<16)|vmch);
    value(10,"SEL",(io<<16)|card);
    if ((vmc&0x9000) && !(io&0x10)) return "IO AT 1V8";
    if (!(vmc&0x9000) && (!set_bit(0x52a,0x10) || !set_bit(0x504,0x1000))) return "VMC FAILED";
    if (!(vmch&0xc000) && (!set_bit(0x52c,0x80) || !set_bit(0x506,0x4000))) return "VMCH FAILED";
    delay(16000000);
    feed();
    if (!read16(0x504,&vmc) || !read16(0x506,&vmch)) return "POWER CHECK";
    value(11,"NOW",(vmc<<16)|vmch);
    if (!(vmc&vmch&0x8000)) return "RAILS OFF";
    /* CLK pull down, CMD/DAT pull up. Enable input and Schmitt triggers. */
    REG(0x10005c40)=(REG(0x10005c40)&~7u)|0x6006;
    REG(0x10005c50)=(REG(0x10005c50)&~7u)|0x6001;
    REG(0x10005c60)|=0x6000;
    REG(0x10005c70)=(REG(0x10005c70)&~0x7777u)|0x1111;
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}
