// USB input name discovery with a scripted device. GPL-2.0-or-later.
#include "usb_name.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct fixture {
    const char *maker, *model;
    unsigned lang, calls, failed;
    uint8_t buffer[255];
};

// Re-use one buffer like the hardware. Fixture strings are Latin-1.
static const uint8_t *read_desc(void *ctx, uint8_t index, uint16_t lang)
{
    struct fixture *f = ctx;
    unsigned char *p = f->buffer;
    memset(p, 0, sizeof f->buffer);
    if (++f->calls == f->failed) return NULL;
    assert(index <= 2);
    p[1] = 3;
    if (!index) {
        assert(!lang && f->calls == 1);
        p[0] = 6;
        p[2] = 7; p[3] = 4;
        p[4] = f->lang; p[5] = f->lang >> 8;
    } else {
        assert(lang == (f->lang == 0x409 ? 0x409 : 0x407));
        const char *s = index == 1 ? f->maker : f->model;
        if (!s) return p;
        p[0] = 2;
        while (*s && p[0] < 254) {
            p[p[0]] = *s++;
            p[0] += 2;
        }
    }
    return p;
}

static const uint8_t *malformed(void *ctx, uint8_t index, uint16_t lang)
{
    struct fixture *f = ctx;
    const uint8_t *data = read_desc(ctx, index, lang);
    if (index == 2) f->buffer[0] = 255; // odd bLength
    if (index == 1) f->buffer[1] = 2;   // wrong descriptor type
    return data;
}

int main(void)
{
    char name[64];
    struct fixture f = {.maker=" Logitech, Inc. ",.model="logitech  G305",.lang=0x409};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "logitech G305") && f.calls == 3);
    f = (struct fixture){.maker="Acme",.model="\tCaf\xe9  Keyboard\r",.lang=0x411};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "Acme Cafe Keyboard"));
    f.calls = 0;
    usb_input_label(name, 0, 0, read_desc, &f);
    assert(!*name && !f.calls);
    usb_input_label(name, 1, 1, read_desc, &f);
    assert(!strcmp(name, "Acme") && f.calls == 2);
    f.calls = 0;
    usb_input_label(name, 1, 2, malformed, &f);
    assert(!*name);
    for (unsigned failure = 1; failure <= 3; failure++) {
        f = (struct fixture){.maker="Acme",.model="Pad",.failed=failure};
        usb_input_label(name, 1, 2, read_desc, &f);
        assert(f.calls == failure);
        assert(!strcmp(name, failure == 3 ? "Pad" : ""));
    }
    f = (struct fixture){.maker="Logitech",.model="USB Receiver"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "Logitech USB Receiver"));
    f = (struct fixture){.maker="   ",.model="Raspberry Pi Internal Keyboard"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "Raspberry Pi Internal Keyboard"));
    f = (struct fixture){.maker="Generic",.model="USB Keyboard"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!*name);
    f = (struct fixture){.maker="Acme",.model="USB Keyboard"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "Acme USB Keyboard"));
    f = (struct fixture){.maker="Generic",.model="Unknown"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!*name);
    f = (struct fixture){.maker="Company With An Extremely Long Registered Corporate Name",.model="Model 1234"};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(!strcmp(name, "Company Model 1234"));
    char huge[128];
    memset(huge, 'a', sizeof huge - 1);
    huge[127] = 0;
    f = (struct fixture){.maker="Maker",.model=huge};
    usb_input_label(name, 1, 2, read_desc, &f);
    assert(strlen(name) == 63 && !strncmp(name, huge, 63));
    puts("USB labels: language, fallback, whitespace, deduplication and descriptor limits passed");
}
