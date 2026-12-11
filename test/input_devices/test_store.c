#include "inputdev.h"
#include "storage_int.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t tm = 10000;
int sysdrive_mounted(void) { return 1; }
uint32_t sysdrive_generation(void) { return 1; }
uint64_t st_ms(void) { return tm; }
void *st_read_file(const char *ignored, size_t max, size_t *len) {
  (void)ignored;
  FILE *f = fopen(getenv("INPUT_TEST_CONFIG"), "rb");
  if (!f)
    return 0;
  char *s = calloc(1, max + 1);
  *len = fread(s, 1, max, f);
  fclose(f);
  return s;
}
int st_write_atomic(const char *ignored, const void *data, size_t n) {
  (void)ignored;
  FILE *f = fopen(getenv("INPUT_TEST_CONFIG"), "wb");
  if (!f)
    return -1;
  int ok = fwrite(data, 1, n, f) == n;
  fclose(f);
  return ok ? 0 : -1;
}
FRESULT f_mkdir(const TCHAR *p) {
  (void)p;
  return FR_OK;
}
int main(int argc, char **argv) {
  assert(argc == 2);
  uint32_t k, m, a, b;
  struct input_device d;
  if (!strcmp(argv[1], "legacy")) {
    inputdev_settings_poll();
    a=inputdev_pad_bind(0,"usb:ds4",IDEV_USB,0x054c,0x05c4,"Legacy DS4");
    b=inputdev_pad_bind(1,"bt:ds4",IDEV_BT,0x054c,0x09cc,"Invalid speed DS4");
    assert(a==3&&b==4);
    assert(!inputdev_get(a,&d)&&d.player==2&&d.touch_speed==0);
    assert(!inputdev_get(b,&d)&&d.player==4&&d.touch_speed==0);
    assert(inputdev_pad_touch_speed(0)==INPUT_TOUCH_DEFAULT&&inputdev_pad_touch_speed(1)==INPUT_TOUCH_DEFAULT);
    tm+=1000;inputdev_settings_poll();
  } else if (!strcmp(argv[1], "save")) {
    k = inputdev_connect("usb:keyboard", IDEV_KEYBOARD, IDEV_USB, 0, 1, 2,
                         "Keyboard", 1);
    m = inputdev_connect("usb:mouse", IDEV_MOUSE, IDEV_USB, 1, 2, 3, "Mouse",
                         1);
    assert(k == 1 && m == 2);
    inputdev_assign(k, 8);
    inputdev_assign(m, 7);
    a=inputdev_pad_bind(0,"usb:ds4",IDEV_USB,0x054c,0x05c4,"USB DS4");
    b=inputdev_pad_bind(1,"bt:ds4",IDEV_BT,0x054c,0x09cc,"BT DS4");
    assert(a==3&&b==4);
    assert(inputdev_pad_touch_speed(0)==INPUT_TOUCH_DEFAULT&&inputdev_pad_touch_speed(1)==INPUT_TOUCH_DEFAULT);
    assert(!inputdev_set_touch_speed(a,50)&&!inputdev_set_touch_speed(b,125));
    assert(inputdev_set_touch_speed(a,24)<0&&inputdev_set_touch_speed(b,151)<0&&inputdev_set_touch_speed(k,50)<0);
    assert(!inputdev_assign(a,2)&&!inputdev_assign(b,4));
    inputdev_settings_poll();
  } else {
    m = inputdev_connect("usb:mouse", IDEV_MOUSE, IDEV_USB, 1, 2, 3, "Mouse",
                         1);
    k = inputdev_connect("usb:keyboard", IDEV_KEYBOARD, IDEV_USB, 0, 1, 2,
                         "Keyboard", 1);
    assert(m == 1 && k == 2);
    b=inputdev_pad_bind(0,"bt:ds4",IDEV_BT,0x054c,0x09cc,"BT DS4");
    a=inputdev_pad_bind(1,"usb:ds4",IDEV_USB,0x054c,0x05c4,"USB DS4");
    assert(b==3&&a==4);
    // Reports may arrive before deferred settings load.
    assert(inputdev_pad_touch_speed(0)==INPUT_TOUCH_DEFAULT&&inputdev_pad_touch_speed(1)==INPUT_TOUCH_DEFAULT);
    inputdev_settings_poll();
    assert(inputdev_lookup("usb:keyboard") == 1 &&
           inputdev_lookup("usb:mouse") == 2);
    assert(!inputdev_get(1, &d) && d.player == 8 && d.connected);
    assert(!inputdev_get(2, &d) && d.player == 7 && d.connected);
    assert(inputdev_pad_id(0)==4&&inputdev_pad_id(1)==3);
    assert(!inputdev_get(3,&d)&&d.player==2&&d.touch_speed==50);
    assert(!inputdev_get(4,&d)&&d.player==4&&d.touch_speed==125);
    assert(inputdev_pad_touch_speed(0)==125&&inputdev_pad_touch_speed(1)==50);
    inputdev_pad_gone(1);
    assert(inputdev_pad_bind(2,"usb:ds4",IDEV_USB,0x054c,0x05c4,"USB DS4")==3);
    assert(inputdev_pad_touch_speed(2)==50);
  }
  puts("production settings: player assignments, touchpad sensitivities and stable IDs survive process "
       "reboot with reversed enumeration order");
}
