/* Game-facing slots0..7 are assigned Players1..8. No physical identity leaks.
 * The registry's independent consumer preserves brief taps for both this old
 * event stream and rc15 snapshots. USB guard lives in inputdev sampling.
 * GPL-2.0-or-later. */
#include "legacy_input.h"
#include "pin_abi.h"
#include "gamepad.h"
#include <string.h>
#include <limits.h>
void legacy_input_reset(struct legacy_input *r) { memset(r,0,sizeof *r); }
static int delta(int64_t now,int64_t old) {
    if(now>=old){uint64_t n=(uint64_t)now-(uint64_t)old;return n>INT_MAX?INT_MAX:(int)n;}
    uint64_t n=(uint64_t)old-(uint64_t)now;return n>(uint64_t)INT_MAX?INT_MIN:-(int)n;
}
void legacy_input_neutral(struct legacy_input *r,uint8_t keys[32],void *ctx,legacy_emit_fn emit) {
    if(r->neutral)return;
    // Old runtimes only clear held keys on PAUSED. Live panels never
    // send PAUSED, so release each key that was down on the focus edge.
    for (unsigned k=0; k<256; k++)
        if (keys[k/8] & (1u<<(k%8))) emit(ctx,PIN_EV_KEY_UP,0,(int)k,0,0);
    memset(keys,0,32);
    for(int p=0;p<8;p++)emit(ctx,PIN_EV_DEVICE_REMOVED,p+1,1,0,0);
    for(int b=0;b<32;b++)emit(ctx,PIN_EV_MOUSE_BUTTON,0x80,b,0,0);
    legacy_input_reset(r);r->neutral=1;
}
void legacy_input_pad_emitted(struct legacy_input *r,const struct pm_event *e) {
    if(e->slot>=8)return;
    if(e->type==PADEV_BUTTON && e->code<32) {
        if(e->value){r->buttons[e->slot]|=1u<<e->code;r->filtered_taps[e->slot]|=1u<<e->code;}
        else r->buttons[e->slot]&=~(1u<<e->code);
    } else if(e->type==PADEV_AXIS && e->code<6)r->axis[e->slot][e->code]=(int16_t)e->value;
    else if(e->type==PADEV_REMOVED){r->buttons[e->slot]=0;r->filtered_taps[e->slot]=0;memset(r->axis[e->slot],0,sizeof r->axis[0]);}
}
// Embedded tabs own the same shortcuts on keyboard and controller.
// Hide both edges and the held state, including the snapshot API.
static void tab_keys(struct legacy_input *r, uint8_t keys[32], int sample)
{
    if (!r->steal) return;
    unsigned down = (keys[0x14 / 8] & (1u << (0x14 % 8)) ? 1u << PIN_PAD_LB : 0) |
                    (keys[0x08 / 8] & (1u << (0x08 % 8)) ? 1u << PIN_PAD_RB : 0);
    if (sample) {
        r->stolen |= down & ~r->tab_held;
        r->tab_held = down;
    }
    keys[0x14 / 8] &= ~(1u << (0x14 % 8));
    keys[0x08 / 8] &= ~(1u << (0x08 % 8));
}
void legacy_input_sample(struct legacy_input *r,uint8_t keys[32],void *ctx,legacy_emit_fn emit,legacy_pad_fn pad) {
    legacy_input_sample_ex(r,0,8,keys,ctx,emit,pad);
}
void legacy_input_sample_ex(struct legacy_input *r,unsigned base,unsigned count,uint8_t keys[32],void *ctx,legacy_emit_fn emit,legacy_pad_fn pad) {
    r->neutral=0;
    for(unsigned p=0;p<8;p++) {
        unsigned src=p+base;
        struct input_player_state n; uint32_t epoch;
        if(p<count && src<8) { if(inputdev_player_legacy(src,&n))continue; epoch=inputdev_player_epoch(src); }
        else { memset(&n,0,sizeof n); epoch=r->epoch[p]; }   // not this route's player: absent
        if(r->epoch[p]!=epoch) { padmedia_reset_slot(p); r->filtered_taps[p]=0; r->epoch[p]=epoch; }
        struct input_player_state old=r->previous[p];
        if(!p) { tab_keys(r, n.keys, 1); memcpy(keys,n.keys,32); }
        int on=(n.flags&1)!=0,was=(old.flags&1)!=0;
        r->kind[p]=on?(n.pad_kind?n.pad_kind:1):0;r->source[p]=n.pad_source;
        if(on&&!was){struct pm_event e={PADEV_ADDED,(uint8_t)p,r->kind[p],n.pad_source};pad(ctx,&e);}
        uint32_t buttons=on?n.buttons:0,changed=buttons^old.buttons;
        // Establish Start+Back before other buttons from the same report so
        // a simultaneous reserved media chord cannot leak its action button.
        for(unsigned pass=0;pass<2;pass++) for(unsigned b=0;b<32;b++)
            if(((b==PIN_PAD_START||b==PIN_PAD_BACK)?0u:1u)==pass && (changed&(1u<<b))) {
                if(r->steal&(1u<<b)){if((buttons>>b)&1)r->stolen|=1u<<b;continue;}
                struct pm_event e={PADEV_BUTTON,(uint8_t)p,(uint16_t)b,(buttons>>b)&1};pad(ctx,&e);
            }
        for(unsigned a=0;a<6;a++)if(n.axis[a]!=old.axis[a]){struct pm_event e={PADEV_AXIS,(uint8_t)p,(uint16_t)a,n.axis[a]};pad(ctx,&e);}
        if(!on&&was){struct pm_event e={PADEV_REMOVED,(uint8_t)p,old.pad_kind?old.pad_kind:1,0};pad(ctx,&e);}
        if(!p) {
            memcpy(keys,n.keys,32); // modifiers reflect the complete new P1 state
            for(unsigned k=0;k<256;k++)if((n.keys[k/8]^old.keys[k/8])&(1u<<(k%8)))
                emit(ctx,(n.keys[k/8]&(1u<<(k%8)))?PIN_EV_KEY_DOWN:PIN_EV_KEY_UP,0,(int)k,0,0);
            if(r->mouse_ready && (n.flags&4) && (old.flags&4)) {
                int dx=delta(n.mouse_x,old.mouse_x),dy=delta(n.mouse_y,old.mouse_y),wheel=delta(n.mouse_wheel,old.mouse_wheel);
                if(dx||dy)emit(ctx,PIN_EV_MOUSE_MOVE,0x80,0,dx,dy);
                if(wheel)emit(ctx,PIN_EV_MOUSE_WHEEL,0x80,0,wheel,0);
            }
            uint32_t changed_mouse=n.mouse_buttons^old.mouse_buttons;
            for(unsigned b=0;b<32;b++)if(changed_mouse&(1u<<b))emit(ctx,PIN_EV_MOUSE_BUTTON,0x80,(int)b,(n.mouse_buttons>>b)&1,0);
            r->mouse_ready=1;
        }
        r->previous[p]=n;
    }
}

void legacy_input_visible(struct legacy_input *r,unsigned p,struct input_player_state *out,int active) {
    if(p>=8)return;
    if(active) {
        const uint32_t reserved=(1u<<PIN_PAD_START)|(1u<<PIN_PAD_BACK)|(1u<<PIN_PAD_RB)|
            (1u<<PIN_PAD_LB)|(1u<<PIN_PAD_A)|(1u<<PIN_PAD_LT)|(1u<<PIN_PAD_RT);
        out->buttons=(out->buttons&~reserved)|((r->buttons[p]|r->filtered_taps[p])&reserved);
        out->axis[4]=r->axis[p][4];out->axis[5]=r->axis[p][5];
    }
    out->buttons&=~r->steal;
    tab_keys(r, out->keys, 0);
    r->filtered_taps[p]=0;
}
