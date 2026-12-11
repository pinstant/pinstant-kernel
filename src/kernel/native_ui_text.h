// OS-owned native text sessions. GPL-2.0-or-later.
#ifndef NATIVE_UI_TEXT_H
#define NATIVE_UI_TEXT_H
#include "pin_native_ui.h"
struct prog;
int native_ui_text_open(struct prog *, const struct pin_ui_text_request *);
int native_ui_text_take(struct prog *, struct pin_ui_text_result *);
int native_ui_keyboard_present(void);
void native_ui_text_owner_gone(struct prog *);
#endif
