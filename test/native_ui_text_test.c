#define main legacy_sysui_main
#include "sysui_test.c"
#undef main
#include "../src/kernel/native_ui_text.h"
#include "../src/kernel/pin_abi.h"
// HOST excludes the HVS glue; exercise the production page/session code.
void sysui_overlay_open(int page) { sysui_open(page,"Native app",0); }
void sysui_overlay_close(void) { sysui_close(); }
static struct prog *owner=(struct prog *)(uintptr_t)1;
static struct prog *other=(struct prog *)(uintptr_t)2;
static struct pin_ui_text_request req;
static struct pin_ui_text_result out;
static void begin(const char *initial,unsigned flags,unsigned max) {
    memset(&req,0,sizeof req);req.size=sizeof req;req.flags=flags;req.max_len=max;
    strcpy(req.title,"Connect to streaming host");strcpy(req.prompt,"Enter the host address or pairing code");strcpy(req.initial,initial);
    CHECK(native_ui_text_open(owner,&req)==0,"open native text");press(0);
}
static int take(struct prog *p) { memset(&out,0xa5,sizeof out);out.size=sizeof out;return native_ui_text_take(p,&out); }
int main(void) {
    // Keep all existing Wi-Fi, device and mini-dashboard behavior covered.
    CHECK(legacy_sysui_main()==0,"existing overlay regression");sysui_close();
    struct input_device old[INPUTDEV_MAX];int oldn=inputdev_list(old,INPUTDEV_MAX,0);
    for(int i=0;i<oldn;i++) inputdev_disconnect(old[i].id);
    uint32_t vk=inputdev_connect("osk-virtual",IDEV_KEYBOARD,IDEV_VIRTUAL,0,0,0,"Remote virtual keyboard",1);
    CHECK(!native_ui_keyboard_present(),"virtual keyboard is not physical");
    begin("192.168.0.",0,127);shot("native_grid");
    CHECK(take(owner)==0 && take(other)==0,"pending cannot leak result");
    CHECK(native_ui_text_open(other,&req)==PIN_E_BUSY,"active owner excludes others");
    press(K_USE); // pad A types q on the grid
    unsigned char bs[8]={0,0,0x2a,0,0,0,0,0};step(0,bs);
    type("10\n");CHECK(!sysui_active(),"confirm closes native overlay");
    CHECK(take(other)==0,"wrong owner cannot take");
    CHECK(take(owner)==1 && !strcmp(out.text,"192.168.0.10"),"initial physical input confirm");
    CHECK(take(owner)==0,"result is single use");
    uint32_t usb=inputdev_connect("osk-usb",IDEV_KEYBOARD,IDEV_USB,0,1,2,"USB keyboard",1);
    CHECK(native_ui_keyboard_present(),"USB keyboard detected");
    begin("paired-host",0,127);shot("native_compact");press(K_TAB_NEXT);shot("native_revealed");press(K_ESC);
    CHECK(take(owner)==2 && !out.text[0],"cancel clears text");
    begin("secret-code",PIN_UI_TEXT_SECRET|PIN_UI_TEXT_FORCE_KEYBOARD,127);shot("native_secret");
    int px,py,pw,ph,pitch,dirty;const uint32_t *secret_panel=sysui_panel(1920,1080,&px,&py,&pw,&ph,&pitch,&dirty);
    sysui_close();int cleared=1;for(int y=0;y<ph;y++)for(int x=0;x<pw;x++)if(secret_panel[y*(pitch/4)+x])cleared=0;
    CHECK(cleared,"closed text panel pixels wiped");CHECK(take(owner)==2 && !out.text[0],"Home/overlay close cancels");
    begin("",0,127);press(K_DOWN);press(K_USE);shot("native_selected_grid");press(K_ESC);CHECK(take(owner)==2,"compact row opens grid with pad A");
    begin("1234",0,4);type("zz\n");CHECK(take(owner)==1 && !strcmp(out.text,"1234"),"max length enforced");
    begin("truncate",0,3);type("\n");CHECK(take(owner)==1 && !strcmp(out.text,"tru"),"initial bounded by max");
    begin("gone",PIN_UI_TEXT_SECRET,127);native_ui_text_owner_gone(other);CHECK(sysui_active(),"other teardown leaves owner intact");
    native_ui_text_owner_gone(owner);CHECK(!sysui_active() && take(owner)==0,"owner teardown closes and wipes");
    begin("discard",0,127);press(K_ESC);CHECK(native_ui_text_open(other,&req)==0,"new owner discards stale completed result");press(0);press(K_ESC);CHECK(take(owner)==0 && take(other)==2,"new session owner isolated");
    inputdev_disconnect(usb);CHECK(!native_ui_keyboard_present(),"disconnected USB ignored");
    uint32_t bt=inputdev_connect("osk-bt",IDEV_KEYBOARD,IDEV_BT,0,1,2,"Bluetooth keyboard",1);
    CHECK(native_ui_keyboard_present(),"Bluetooth keyboard detected");inputdev_disconnect(bt);inputdev_disconnect(vk);
    sysui_open(SYSUI_PAGE_HOME,"Existing overlay",0);CHECK(native_ui_text_open(owner,&req)==PIN_E_BUSY,"nested overlay refused");sysui_close();
    req.size=0;CHECK(native_ui_text_open(owner,&req)==PIN_E_INVAL,"invalid request size");req.size=sizeof req;req.flags=8;CHECK(native_ui_text_open(owner,&req)==PIN_E_INVAL,"unknown flags");req.flags=0;req.max_len=128;CHECK(native_ui_text_open(owner,&req)==PIN_E_INVAL,"oversize length");req.max_len=127;memset(req.initial,'x',sizeof req.initial);CHECK(native_ui_text_open(owner,&req)==PIN_E_INVAL,"unterminated initial");
    printf("Native OSK tests: %s\n",fails?"FAIL":"PASS");return fails?1:0;
}
