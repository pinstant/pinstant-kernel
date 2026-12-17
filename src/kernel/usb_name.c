// USB string descriptors (USB 2.0 section 9.6.7). GPL-2.0-or-later.
#include "usb_name.h"
#include <string.h>
#ifdef HOST
#include <strings.h>
#endif

// The reader provides 255 bytes, cleared before each transfer. A short
// response cannot expose a previous device's descriptor.
static int valid(const uint8_t *d)
{
    return d && d[1] == 3 && d[0] >= 4 && !(d[0] & 1);
}

static unsigned word(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }

// Fold UTF-16LE to the mini-dash font's printable repertoire. Treat control
// characters as spaces and avoid displaying a row of replacement glyphs.
static void decode(char out[64], const uint8_t *d)
{
    static const char latin[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    int n = 0, space = 0;
    out[0] = 0;
    if (!valid(d)) return;
    for (int i = 2; i < d[0] && n < 63; i += 2) {
        unsigned c = word(d + i);
        if (!c) break;
        if (c >= 0xc0 && c <= 0xff) c = latin[c - 0xc0];
        else if (c >= 0x2010 && c <= 0x2015) c = '-';
        else if (c == 0x2019) c = '\'';
        else if (c == 0xae || c == 0x2122) continue;
        if (c <= ' ' || c > '~') { space = n != 0; continue; }
        if (space) {
            if (n >= 62) break;
            out[n++] = ' ';
            space = 0;
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    if (!strcasecmp(out, "unknown") || !strcasecmp(out, "none") ||
        !strcasecmp(out, "generic") || !strcasecmp(out, "manufacturer") ||
        !strcasecmp(out, "product") || !strcasecmp(out, "USB"))
        out[0] = 0;
}

void usb_input_label(char out[64], uint8_t manufacturer, uint8_t product,
                     usb_read_string read_string, void *dev)
{
    out[0] = 0;
    if (!manufacturer && !product) return;
    const uint8_t *langs = read_string(dev, 0, 0);
    if (!valid(langs)) return;
    // Prefer US English if advertised, otherwise the first usable LANGID.
    unsigned lang = 0;
    for (int i = 2; i < langs[0]; i += 2) {
        unsigned id = word(langs + i);
        if (!lang || id == 0x0409) lang = id;
    }
    if (!lang) return;

    // Fetch the product first so it survives a faulty manufacturer request.
    if (product) {
        const uint8_t *d = read_string(dev, product, lang);
        if (!d) return;
        decode(out, d);
    }
    // A role alone is less informative than the existing role + VID/PID.
    // Keep it when paired with a brand (e.g. "Acme USB Keyboard").
    char maker[64] = {0};
    if (manufacturer && manufacturer != product)
        decode(maker, read_string(dev, manufacturer, lang));
    if (!maker[0]) {
        const char *role = !strncasecmp(out, "USB ", 4) ? out + 4 : out;
        if (!strcasecmp(role, "keyboard") || !strcasecmp(role, "mouse") ||
            !strcasecmp(role, "gamepad") || !strcasecmp(role, "controller"))
            out[0] = 0;
        return;
    }
    if (!out[0]) { strcpy(out, maker); return; }

    // "Logitech, Inc." + "Logitech G..." already has its brand. Prefer
    // keeping the full model name over a long corporate prefix.
    size_t brand = 0;
    while (maker[brand] && maker[brand] != ' ' && maker[brand] != ',') brand++;
    if (brand && !strncasecmp(out, maker, brand) &&
        (!out[brand] || out[brand] == ' ' || out[brand] == '-')) return;
    size_t m = strlen(maker), p = strlen(out);
    if (m + p + 2 > 64) m = brand;
    if (!m || m + p + 2 > 64) return;
    memmove(out + m + 1, out, p + 1);
    memcpy(out, maker, m);
    out[m] = ' ';
}
