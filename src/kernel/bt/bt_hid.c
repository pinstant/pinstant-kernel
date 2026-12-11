// HID1.11 short items, keyboard arrays/bitmaps/modifiers and relative mice.
// GPL-2.0-or-later.
#include "bt_hid.h"
#include <string.h>
static int report_slot(struct bt_hid *h, unsigned id) {
  for (int i = 0; i < h->reports; i++)
    if (h->report_id[i] == id)
      return i;
  if (h->reports == 16)
    return -1;
  h->report_id[h->reports] = (uint8_t)id;
  return h->reports++;
}
int bt_hid_parse(struct bt_hid *h, const uint8_t *d, size_t n) {
  memset(h, 0, sizeof *h);
  if (!d || !n)
    return -1;
  struct global {
    unsigned page, size, count, id;
  } g = {0}, saved[4];
  unsigned offsets[256] = {0}, usage[256], usages = 0, umin = 0, umax = 0;
  int depth = 0;
  for (size_t p = 0; p < n;) {
    uint8_t item = d[p++];
    if (item == 0xfe) {
      if (p + 2 > n)
        return -1;
      unsigned len = d[p];
      p += 2;
      if (len > n - p)
        return -1;
      p += len;
      continue;
    }
    unsigned size = item & 3;
    if (size == 3)
      size = 4;
    if (size > n - p)
      return -1;
    uint32_t value = 0;
    for (unsigned i = 0; i < size; i++)
      value |= (uint32_t)d[p++] << (8 * i);
    unsigned type = (item >> 2) & 3, tag = item >> 4;
    if (type == 1) {
      switch (tag) {
      case 0:
        g.page = value;
        break;
      case 7:
        g.size = value;
        break;
      case 8:
        if (!value || value > 255)
          return -1;
        g.id = value;
        h->uses_ids = 1;
        break;
      case 9:
        g.count = value;
        break;
      case 10:
        if (depth == 4)
          return -1;
        saved[depth++] = g;
        break;
      case 11:
        if (!depth)
          return -1;
        g = saved[--depth];
        break;
      }
      continue;
    }
    if (type == 2) {
      if (tag == 0) {
        if (usages < 256)
          usage[usages++] = value;
      } else if (tag == 1)
        umin = value;
      else if (tag == 2)
        umax = value;
      continue;
    }
    if (type != 0)
      continue;
    if (tag == 8) {
      if (g.size > 32 || g.count > 8192 ||
          g.size * g.count > 8192 - offsets[g.id])
        return -1;
      if (g.page == 7 && !(value & 1)) {
        int slot = report_slot(h, g.id);
        if (slot < 0)
          return -1;
        if (g.count > BT_HID_KEYS - (unsigned)h->fields)
          return -1;
        for (unsigned k = 0; k < g.count; k++) {
          unsigned u = k < usages
                           ? usage[k]
                           : (umax >= umin && umin + k <= umax ? umin + k : 0);
          if ((value & 2) && u > 255)
            continue;
          struct bt_hid_field *f = h->field + h->fields++;
          f->bit = (uint16_t)(offsets[g.id] + k * g.size);
          f->size = (uint8_t)g.size;
          f->usage = (uint16_t)u;
          f->array = !(value & 2);
          f->report = (uint8_t)slot;
        }
        h->keyboard = h->fields != 0;
      }
      offsets[g.id] += g.size * g.count;
    }
    usages = umin = umax = 0;
  }
  h->mouse = hid_find_mouse(d, n, &h->mouse_layout) == 0;
  return h->keyboard || h->mouse ? 0 : -1;
}
void bt_hid_boot(struct bt_hid *h, int keyboard, int mouse) {
  memset(h, 0, sizeof *h);
  h->keyboard = !!keyboard;
  h->mouse = !!mouse;
  if (mouse)
    hid_boot_mouse(&h->mouse_layout);
  if (keyboard) {
    h->reports = 1;
    for (int k = 0; k < 8; k++)
      h->field[h->fields++] =
          (struct bt_hid_field){(uint16_t)k, (uint16_t)(224 + k), 1, 0, 0};
    for (int k = 0; k < 6; k++)
      h->field[h->fields++] =
          (struct bt_hid_field){(uint16_t)(16 + k * 8), 0, 8, 1, 0};
  }
}
int bt_hid_decode(struct bt_hid *h, const uint8_t *p, size_t n,
                  uint8_t keys[32], struct hid_mouse_state *mouse) {
  if (!p || !n)
    return -1;
  int result = 0;
  if (h->mouse && mouse && hid_mouse_decode(&h->mouse_layout, p, n, mouse) == 0)
    result |= 2;
  unsigned id = h->uses_ids ? p[0] : 0;
  const uint8_t *data = p + (h->uses_ids ? 1 : 0);
  size_t len = n - (h->uses_ids ? 1 : 0);
  int slot = -1;
  for (int i = 0; i < h->reports; i++)
    if (h->report_id[i] == id)
      slot = i;
  if (slot >= 0 && h->keyboard) {
    uint8_t state[32] = {0};
    for (int i = 0; i < h->fields; i++) {
      const struct bt_hid_field *f = h->field + i;
      if (f->report != slot)
        continue;
      if (!f->size || (size_t)f->bit + f->size > len * 8)
        return -1;
      uint32_t value = (uint32_t)hid_bits(data, len, f->bit, f->size, 0);
      unsigned usage = f->array ? value : f->usage;
      if (f->array && value >= 1 && value <= 3)
        return -2;
      if (value && usage >= 4 && usage < 256)
        state[usage / 8] |= 1u << (usage % 8);
    }
    memcpy(h->keys[slot], state, 32);
    memset(keys, 0, 32);
    for (int i = 0; i < h->reports; i++)
      for (int j = 0; j < 32; j++)
        keys[j] |= h->keys[i][j];
    result |= 1;
  }
  return result;
}
void bt_hid_boot_report(const uint8_t keys[32], uint8_t report[8]) {
  memset(report, 0, 8);
  report[0] = keys[224 / 8];
  int at = 2;
  for (int u = 4; u < 224 && at < 8; u++)
    if (keys[u / 8] & (1u << (u % 8)))
      report[at++] = (uint8_t)u;
}
