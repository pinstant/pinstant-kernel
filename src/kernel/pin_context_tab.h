/* Pinstant contextual mini-dash tab, optional PCT1 ABI. SPDX-License-Identifier: MIT */
#ifndef PIN_CONTEXT_TAB_H
#define PIN_CONTEXT_TAB_H
#include <stdint.h>
#define PIN_CONTEXT_TAB_ABI 0x50435431u /* PCT1 */
#define PIN_CONTEXT_TAB_MAX_ROWS 16u
/* LIVE: owner continues cooperatively while mini-dash is open. The app must
 * suppress its own input/actions, yield/present normally and service its session.
 * Without LIVE the OS pauses as before. Only use LIVE while necessary. */
#define PIN_CONTEXT_TAB_F_LIVE 1u
#define PIN_CONTEXT_ROW_F_DISABLED 1u
#define PIN_CONTEXT_ROW_F_ON 2u
#define PIN_CONTEXT_ROW_F_DANGER 4u
/* Minor 1: CHOICE values are 2..8 non-empty pipe-separated labels.
 * Bits 8..10 specify the selected index; event.value is the chosen index. */
#define PIN_CONTEXT_CHOICE_MASK (7u<<8)
#define PIN_CONTEXT_CHOICE_INDEX(n) (((uint32_t)(n)&7u)<<8)
#define PIN_CONTEXT_CHOICE_SELECTED(f) (((f)>>8)&7u)
enum { PIN_CONTEXT_INFO=1, PIN_CONTEXT_ACTION, PIN_CONTEXT_TOGGLE, PIN_CONTEXT_CHOICE };
struct pin_context_row {
    uint32_t id,type,flags; /* zero id for info, unique nonzero ID for actionable rows */
    char label[64],value[64];
};
struct pin_context_tab {
    uint32_t size,flags,count;
    char title[24]; /* short tab caption, e.g. MoonStream */
    struct pin_context_row rows[PIN_CONTEXT_TAB_MAX_ROWS];
};
static inline unsigned pin_context_choice_count(const char *value) {
    unsigned count=1,len=0;
    for(unsigned i=0;i<64;i++) {
        if(!value[i])return len&&count>=2&&count<=8?count:0;
        if(value[i]=='|'){if(!len||count==8)return 0;count++;len=0;}else len++;
    }
    return 0;
}
static inline void pin_context_choice_label(const char *value,unsigned index,char out[64]) {
    unsigned n=0,i=0;while(n<index&&i<64&&value[i]){if(value[i++]=='|')n++;}
    unsigned j=0;while(i<64&&value[i]&&value[i]!='|'&&j<63)out[j++]=value[i++];out[j]=0;
}
struct pin_context_event { uint32_t size,id,value; }; /* toggle target, action 1, or choice index */
struct pin_context_tab_api {
    uint32_t abi_major,abi_minor,size,reserved;
    int (*publish)(const struct pin_context_tab *tab); /* copies whole snapshot */
    int (*take)(struct pin_context_event *event); /* 1 event, 0 none, <0 error */
    int (*clear)(void);
    int (*is_open)(void); /* any system mini-dash overlay open for this owner */
};
#endif
