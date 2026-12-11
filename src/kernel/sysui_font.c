// sysui_font.c - the mini-dash's text faces: Plus Jakarta Sans from the
// recovery screen's generated font (recovery_font.h, OFL-1.1). Only the faces
// referenced here are linked in (the header's arrays are static, so this
// costs a second copy of three small faces, ~60 KB). Agent G.
#include "recovery_font.h"
#include "sysui_draw.h"

struct sfont sysui_f_title, sysui_f_body, sysui_f_small;

static void conv(struct sfont *o, const rf_face_t *f)
{
    o->g = (const struct sfont_glyph *)(const void *)f->g;   // same layout
    o->px = f->px;
    o->size = f->size; o->ascent = f->ascent; o->line = f->line;
}

void sysui_fonts_init(void)
{
    _Static_assert(sizeof(rf_glyph_t) == sizeof(struct sfont_glyph), "glyph layout");
    conv(&sysui_f_title, &RF_LABEL);     // page titles (24 px)
    conv(&sysui_f_body, &RF_BODY);       // list items (26 px)
    conv(&sysui_f_small, &RF_CAPTION);   // captions, hints (18 px)
}
