// Compositor for system surfaces. GPL-2.0-or-later.
#include "scene.h"
#include "hvs.h"
#include "guest.h"
#include "toast.h"
#include "sysui.h"

int scene_below(enum scene_layer layer, struct sg_plane out[SCENE_MAX])
{
    struct hvs_plane hp[SCENE_MAX];
    int count = hvs_planes(hp, SCENE_MAX), n = 0;
    // The GPU BO pool is non-cacheable. CPU overlays are coherent on this
    // core. No full scanout cache walk, readback or retained framebuffer.
    for (int i = 0; i < count; ++i) {
        const struct hvs_plane *q = hp + i;
        int slot = q->overlay;
        // The embedded guest is above the panel, including its glass.
        // Stop at our own plane even when more windows follow in the list.
        if ((layer == SCENE_GUEST && slot == -2) || (layer == SCENE_PANEL && slot == 3)) break;
        if (layer == SCENE_PANEL && slot == -2) continue;
        if (slot >= (layer == SCENE_PANEL ? 3 : 4) && slot != 8) continue;
        if (!q->buf || !q->sw || !q->sh || q->sw > 4096 || q->sh > 4096 ||
            q->pitch < q->sw * 4 || !q->dw || !q->dh) continue;
        out[n++] = (struct sg_plane){ q->buf, q->sw, q->sh, q->pitch, q->x, q->y,
                                     q->dw, q->dh, q->alpha12, q->argb };
    }
    return n;
}

const uint32_t *scene_opaque(const struct sg_plane *p, int n, int x, int y, int w, int h, unsigned *pitch)
{
    if (w<=0 || h<=0) return 0;
    while (n>0) {
        const struct sg_plane *q = p + --n;
        int64_t dx=(int64_t)x-q->x, dy=(int64_t)y-q->y;
        if (dx>=q->dw || dy>=q->dh || dx+w<=0 || dy+h<=0) continue;
        if (q->argb || q->alpha12!=4095 || q->sw!=q->dw || q->sh!=q->dh ||
            dx<0 || dy<0 || dx+w>q->dw || dy+h>q->dh || q->pitch%4 ||
            q->pitch>4096*4 || q->pitch/4<q->sw || !q->buf) return 0;
        *pitch=q->pitch;
        return q->buf + dy*(q->pitch/4) + dx;
    }
    return 0;
}

void scene_card(const struct guest_theme *t, int x, int y, int w, int h, uint32_t *pixels)
{
    uint32_t tint = t->color[GTC_RAISED] & 0xffffff;
    if (t->flags & GUEST_THEME_GLASS) {
        unsigned sw, sh;
        struct sg_plane layers[SCENE_MAX];
        hvs_screen_size(&sw, &sh);
        int n = scene_below(SCENE_CARD, layers);
        if (n && !sg_build_window(layers, n, sw, sh, x, y, w, h, 0, guest_blur_pct(t),
                                  tint, t->mode == GUEST_THEME_LIGHT, t->glass_dim, pixels, w)) return;
    }
    for (int i = 0; i < w*h; i++) pixels[i] = tint;
}

// Called once per application commit after the previous flip has settled.
// Only stage overlay pointers here. A nested flip would cost another vblank.
void scene_prepare(void)
{
    sysui_prepare_frame();
    toast_prepare_frame();
}
