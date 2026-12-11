// OS-owned native text sessions. GPL-2.0-or-later.
#include <string.h>
#include "native_ui_text.h"
#include "pin_abi.h"
#include "inputdev.h"
#include "sysui_int.h"
static struct prog *session_owner;
static int state; // 0 empty, -1 pending, 1 confirmed, 2 cancelled
static char result[128];
static void clear_result(void) {
    volatile char *p=result;
    for (unsigned i=0;i<sizeof result;i++) p[i]=0;
}
static void completed(const char *text,int status) {
    clear_result();
    if (state != -1) return;
    if (status == 1) memcpy(result,text,sizeof result);
    state=status;
    su_action(SYSUI_ACT_CLOSED);
}
int native_ui_keyboard_present(void) {
    // Foreground only, as enforced by the native UI ABI. Avoid a large kernel
    // stack allocation; inputdev_list obtains the registry's USB lock itself.
    static struct input_device devices[INPUTDEV_MAX];
    int n=inputdev_list(devices,INPUTDEV_MAX,0);
    for (int i=0;i<n;i++)
        if (devices[i].connected && devices[i].kind==IDEV_KEYBOARD &&
            (devices[i].source==IDEV_USB || devices[i].source==IDEV_BT)) return 1;
    return 0;
}
int native_ui_text_open(struct prog *owner,const struct pin_ui_text_request *r) {
    if (!owner || !r || r->size<sizeof *r ||
        (r->flags & ~(PIN_UI_TEXT_FORCE_KEYBOARD|PIN_UI_TEXT_SECRET)) ||
        r->max_len>PIN_UI_TEXT_MAX || !memchr(r->title,0,sizeof r->title) ||
        !memchr(r->prompt,0,sizeof r->prompt) || !memchr(r->initial,0,sizeof r->initial)) return PIN_E_INVAL;
    if (state==-1 || sysui_active()) return PIN_E_BUSY;
    clear_result(); session_owner=owner; state=-1;
    int max=r->max_len ? (int)r->max_len : (int)PIN_UI_TEXT_MAX;
    sysui_overlay_open(SYSUI_PAGE_HOME);
    su_text_open_native(r->title,r->prompt,r->initial,
                       !!(r->flags&PIN_UI_TEXT_SECRET),max,
                       !!(r->flags&PIN_UI_TEXT_FORCE_KEYBOARD) || !native_ui_keyboard_present(),completed);
    return 0;
}
int native_ui_text_take(struct prog *owner,struct pin_ui_text_result *out) {
    if (!owner || !out || out->size<sizeof *out) return PIN_E_INVAL;
    if (owner!=session_owner || state<=0) return 0;
    int status=state;
    memset(out,0,sizeof *out); out->size=sizeof *out;
    if (status==1) memcpy(out->text,result,sizeof result);
    clear_result(); state=0; session_owner=0;
    return status;
}
void native_ui_text_owner_gone(struct prog *owner) {
    if (owner!=session_owner) return;
    if (state==-1) sysui_overlay_close();
    clear_result(); session_owner=0; state=0;
}
