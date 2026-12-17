// keylayout.c - the character a key types, per keyboard layout (text entry
// in the overlay). Games never see this: they get HID usages (positions).
// keylayout_char is ASCII only (keys whose character is not ASCII type
// nothing there); keylayout_cp also gives £, ß, é, € ... as code points.
// GPL-2.0-or-later.
#include "inputdev.h"

// US, HID usages 0x04..0x38 (unshifted / shifted). '\1' = types nothing.
static const char us_lo[] = "abcdefghijklmnopqrstuvwxyz1234567890\r\x1b\b\t -=[]\\\1;'`,./";
static const char us_hi[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\x1b\b\t _+{}|\1:\"~<>?";
_Static_assert(sizeof us_lo == 0x38 - 0x04 + 2 && sizeof us_hi == sizeof us_lo, "usage table");

struct ov { unsigned char usage; char lo, hi; };   // a key that differs from US
struct ag { unsigned char usage; char ch; };       // AltGr (right Alt)
#define NUSB 0x64                                  // the ISO key left of Z

static const struct ov uk[] = {
  {0x1F, '2', '"'}, {0x20, '3', '\1'}, {0x34, '\'', '@'}, {0x32, '#', '~'},
  {0x35, '`', '\1'}, {NUSB, '\\', '|'}, {0x31, '\\', '|'}, {0}};
static const struct ov de[] = {
  {0x1C, 'z', 'Z'}, {0x1D, 'y', 'Y'},
  {0x1F, '2', '"'}, {0x20, '3', '\1'}, {0x23, '6', '&'}, {0x24, '7', '/'}, {0x25, '8', '('},
  {0x26, '9', ')'}, {0x27, '0', '='}, {0x2D, '\1', '?'}, {0x2E, '\1', '`'}, {0x2F, '\1', '\1'},
  {0x30, '+', '*'}, {0x31, '#', '\''}, {0x32, '#', '\''}, {0x33, '\1', '\1'}, {0x34, '\1', '\1'},
  {0x35, '^', '\1'}, {0x36, ',', ';'}, {0x37, '.', ':'}, {0x38, '-', '_'}, {NUSB, '<', '>'}, {0}};
static const struct ag de_ag[] = {
  {0x14, '@'}, {0x24, '{'}, {0x25, '['}, {0x26, ']'}, {0x27, '}'}, {0x2D, '\\'}, {0x30, '~'},
  {NUSB, '|'}, {0}};
static const struct ov fr[] = {
  {0x04, 'q', 'Q'}, {0x14, 'a', 'A'}, {0x1A, 'z', 'Z'}, {0x1D, 'w', 'W'}, {0x33, 'm', 'M'},
  {0x10, ',', '?'},
  {0x1E, '&', '1'}, {0x1F, '\1', '2'}, {0x20, '"', '3'}, {0x21, '\'', '4'}, {0x22, '(', '5'},
  {0x23, '-', '6'}, {0x24, '\1', '7'}, {0x25, '_', '8'}, {0x26, '\1', '9'}, {0x27, '\1', '0'},
  {0x2D, ')', '\1'}, {0x2E, '=', '+'}, {0x2F, '^', '\1'}, {0x30, '$', '\1'}, {0x31, '*', '\1'},
  {0x32, '*', '\1'}, {0x34, '\1', '%'}, {0x35, '\1', '\1'}, {0x36, ';', '.'}, {0x37, ':', '/'},
  {0x38, '!', '\1'}, {NUSB, '<', '>'}, {0}};
static const struct ag fr_ag[] = {
  {0x1F, '~'}, {0x20, '#'}, {0x21, '{'}, {0x22, '['}, {0x23, '|'}, {0x24, '`'}, {0x25, '\\'},
  {0x26, '^'}, {0x27, '@'}, {0x2D, ']'}, {0x2E, '}'}, {0}};

const char *keylayout_name(int layout)
{
  switch (layout) {
  case INPUT_KBD_US: return "US";
  case INPUT_KBD_DE: return "German";
  case INPUT_KBD_FR: return "French";
  default: return "UK";
  }
}

// Keys that type a character outside ASCII (keylayout_cp, the on-screen
// keyboard's physical typing): lo / hi / AltGr code points, 0 = see the
// ASCII tables. Dead keys (^ ¨ ´ `) type themselves.
struct uc { unsigned char usage; unsigned short lo, hi, ag; };
static const struct uc uk_u[] = {
  {0x20, 0, 0x00A3, 0}, {0x21, 0, 0, 0x20AC}, {0x35, 0, 0x00AC, 0x00A6},
  {0x08, 0, 0, 0x00E9}, {0x04, 0, 0, 0x00E1}, {0x0C, 0, 0, 0x00ED}, {0x12, 0, 0, 0x00F3}, {0x18, 0, 0, 0x00FA}, {0}};
static const struct uc de_u[] = {
  {0x2D, 0x00DF, 0, 0}, {0x2F, 0x00FC, 0x00DC, 0}, {0x33, 0x00F6, 0x00D6, 0}, {0x34, 0x00E4, 0x00C4, 0},
  {0x20, 0, 0x00A7, 0x00B3}, {0x1F, 0, 0, 0x00B2}, {0x35, 0, 0x00B0, 0}, {0x2E, 0x00B4, 0, 0},
  {0x08, 0, 0, 0x20AC}, {0x10, 0, 0, 0x00B5}, {0}};
static const struct uc fr_u[] = {
  {0x1F, 0x00E9, 0, 0}, {0x24, 0x00E8, 0, 0}, {0x26, 0x00E7, 0, 0}, {0x27, 0x00E0, 0, 0},
  {0x34, 0x00F9, 0, 0}, {0x35, 0x00B2, 0, 0}, {0x2D, 0, 0x00B0, 0}, {0x30, 0, 0x00A3, 0x00A4},
  {0x31, 0, 0x00B5, 0}, {0x32, 0, 0x00B5, 0}, {0x38, 0, 0x00A7, 0}, {0x2F, 0, 0x00A8, 0},
  {0x08, 0, 0, 0x20AC}, {0}};

int keylayout_cp(int layout, unsigned usage, unsigned mods)
{
  if (layout <= 0 || layout >= INPUT_KBD_N) layout = INPUT_KBD_UK;
  int shift = (mods & 0x22) != 0, altgr = (mods & 0x40) != 0;
  const struct uc *u = layout == INPUT_KBD_UK ? uk_u : layout == INPUT_KBD_DE ? de_u : layout == INPUT_KBD_FR ? fr_u : 0;
  for (; u && u->usage; u++)
    if (u->usage == usage) {
      unsigned cp = altgr ? u->ag : shift ? u->hi : u->lo;
      if (cp) return (int)cp;
      break;
    }
  if (altgr && layout == INPUT_KBD_UK) return 0;   // UK AltGr: only the table above
  return keylayout_char(layout, usage, mods);
}

int keylayout_char(int layout, unsigned usage, unsigned mods)
{
  if (layout <= 0 || layout >= INPUT_KBD_N) layout = INPUT_KBD_UK;
  int shift = (mods & 0x22) != 0, altgr = (mods & 0x40) != 0;
  const struct ov *o = layout == INPUT_KBD_UK ? uk : layout == INPUT_KBD_DE ? de : layout == INPUT_KBD_FR ? fr : 0;
  const struct ag *a = layout == INPUT_KBD_DE ? de_ag : layout == INPUT_KBD_FR ? fr_ag : 0;
  char c = 0;
  if (altgr) {
    for (; a && a->usage; a++)
      if (a->usage == usage) return a->ch;
    return 0;
  }
  if (usage >= 0x04 && usage <= 0x38) c = (shift ? us_hi : us_lo)[usage - 0x04];
  for (; o && o->usage; o++)
    if (o->usage == usage) { c = shift ? o->hi : o->lo; break; }
  return c == '\1' ? 0 : (unsigned char)c;
}
