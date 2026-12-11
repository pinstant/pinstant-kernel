#ifndef CONTEXT_TAB_H
#define CONTEXT_TAB_H
#include "pin_context_tab.h"
struct prog;
int context_tab_publish(struct prog *,const struct pin_context_tab *);
int context_tab_take(struct prog *,struct pin_context_event *);
int context_tab_clear(struct prog *);
void context_tab_owner_gone(struct prog *);
int context_tab_live(struct prog *);
const struct pin_context_tab *context_tab_visible(void);
int context_tab_select(uint32_t id); /* 1 queued (close panel), 0 refused */
int context_tab_select_choice(uint32_t id,uint32_t index);
#endif
