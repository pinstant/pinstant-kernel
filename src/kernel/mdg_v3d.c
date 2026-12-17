// mdg_v3d.c - the pgl-mini back end on the V3D 4.2 (mdg_be.h). GPL-2.0-or-later.
//
// A trimmed copy of src/pgl/pgl_v3d.c (GLQuake's and the kernel dashboard's
// back end; the packet sequence, shader records and uniforms follow Mesa's
// v3dv, see pgl_shaders.h): one shader variant (TEX: texture x vertex colour),
// blending always on, no depth, two single-level atlases, a scissor per batch.
// Composition adds fragment variants and private single-level render targets.
//
// Memory: one block of MDG_RESERVE_BYTES taken from the GPU pool at boot and
// never given back, so a game that fills the pool can't starve the mini-dash
// (and nothing here ever frees a BO: v3d_bo_free waits for the GPU to idle).
// Jobs: queued in the one V3D FIFO behind whatever the game (or its
// workers) queued; the frame waits up to its budget, then the caller draws it
// with the CPU and this back end reports busy until the job has ended.
#include <string.h>
#include <stdint.h>
#include "mdg_be.h"
#include "v3d.h"

#if USE_V3D
#include "kernel.h"
#include "v3d_cl.h"
#include "pgl_shaders.h"
#include "dbg.h"
#include "glass_shaders.h"
#include "scene.h"
#include "appplane.h"
#include "rgb_filter.h"

#define TILE 64
#define MAXW 640
#define MAXH 1080
#define JOB_DEADLINE_MS 250            // the queue's watchdog for our job (it resets a hung GPU)

static struct v3d_bo block;            // the reservation
static uint32_t block_used;
static int ok;

static uint32_t align_u(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static int sub(struct v3d_bo *bo, uint32_t size, uint32_t align)
{
    uint32_t off = align_u(block_used, align);
    if (off + size > block.size) return -1;
    bo->map = (uint8_t *)block.map + off;
    bo->offset = block.offset + off;
    bo->size = size;
    block_used = off + size;
    return 0;
}

// ---- textures (pgl_v3d.c: Mesa's slice layout and tiling, one level) ---------
enum { T_LT, T_UB1, T_UB2, T_UIF_NO_XOR, T_UIF_XOR };
struct vtex {
    struct v3d_bo bo, state;           // texels; TEXTURE_SHADER_STATE + SAMPLER_STATE + FS uniforms
    int w, h, tiling;
    uint32_t padded_h, ub_pad, unif_va;
};
static struct vtex tex[MDG_NTEX], reduced[2], half_res;
struct glass_pass {
    const uint64_t *code;
    unsigned bytes;
    const struct glass_word *words;
    unsigned count;
    uint32_t va;
};
#define PASS(name) {name##_code, sizeof(name##_code), name##_words, sizeof(name##_words)/sizeof(struct glass_word), 0}
enum { REDUCE, DOWN, FINISH, LAYER, PREVIEW, PLANE, CORNER };
static struct glass_pass passes[] = { PASS(reduce), PASS(blur_down), PASS(finish), PASS(layer), PASS(preview), PASS(plane), PASS(corner) };
#define FX_UNIF_OFFSET 16384
#define FX_UNIF_STRIDE 256
_Static_assert(FX_UNIF_OFFSET + SCENE_MAX*FX_UNIF_STRIDE <= 24576, "uniform slots exceed reservation");
#undef PASS
static int glass_ok;

#define PAGE_UB_ROWS_TIMES_1_5 6
#define PAGE_CACHE_UB_ROWS 32
#define PAGE_CACHE_MINUS_1_5_UB_ROWS 26
static uint32_t ub_pad_of(uint32_t height)
{
    uint32_t height_ub = height / 8, off = height_ub % PAGE_CACHE_UB_ROWS;
    if (off == 0) return 0;
    if (off < PAGE_UB_ROWS_TIMES_1_5) return height_ub < PAGE_CACHE_UB_ROWS ? 0 : PAGE_UB_ROWS_TIMES_1_5 - off;
    if (off > PAGE_CACHE_MINUS_1_5_UB_ROWS) return PAGE_CACHE_UB_ROWS - off;
    return 0;
}
static uint32_t level0_size(struct vtex *t)
{
    uint32_t lw = (uint32_t)t->w, lh = (uint32_t)t->h;
    if (lw <= 4 || lh <= 4) { t->tiling = T_LT; lw = align_u(lw, 4); lh = align_u(lh, 4); t->ub_pad = 0; }
    else if (lw <= 8) { t->tiling = T_UB1; lw = align_u(lw, 8); lh = align_u(lh, 8); t->ub_pad = 0; }
    else if (lw <= 16) { t->tiling = T_UB2; lw = align_u(lw, 16); lh = align_u(lh, 8); t->ub_pad = 0; }
    else {
        lw = align_u(lw, 32); lh = align_u(lh, 8);
        t->ub_pad = ub_pad_of(lh);
        lh += t->ub_pad * 8;
        t->tiling = ((lh / 8) % (32768 / 1024)) == 0 ? T_UIF_XOR : T_UIF_NO_XOR;
    }
    t->padded_h = lh;
    return align_u(lh * lw * 4, 4096);
}
static inline uint32_t utile_off(uint32_t x, uint32_t y) { return x * 4 + y * 16; }
static inline uint32_t lt_off(uint32_t x, uint32_t y) { return 64 * ((x >> 2) + (y >> 2)) + utile_off(x & 3, y & 3); }
static inline uint32_t ublinear_off(uint32_t x, uint32_t y, uint32_t ncol)
{
    return 256 * ((y >> 3) * ncol + (x >> 3)) + ((x & 4) ? 64 : 0) + ((y & 4) ? 128 : 0) + utile_off(x & 3, y & 3);
}
static inline uint32_t uif_off(uint32_t image_h, uint32_t x, uint32_t y, int do_xor)
{
    uint32_t mb_x = x >> 3, mb_y = y >> 3, px = x & 7, py = y & 7;
    if (do_xor && ((mb_x / 4) & 1)) mb_y ^= 0x10;
    uint32_t mb_h = align_u(image_h, 8) >> 3;
    uint32_t mb_id = ((mb_x / 4) * ((mb_h - 1) * 4)) + mb_x + mb_y * 4;
    return mb_id * 256 + ((py >= 4) ? 128 : 0) + ((px >= 4) ? 64 : 0) + utile_off(px & 3, py & 3);
}

static int tex_init(struct vtex *t, int w, int h, int linear)
{
    t->w = w; t->h = h;
    if (sub(&t->bo, level0_size(t), 4096) || sub(&t->state, 128, 64)) return -1;
    struct V3D42_TEXTURE_SHADER_STATE ts = {
        .level_0_is_strictly_uif = t->tiling == T_UIF_XOR || t->tiling == T_UIF_NO_XOR,
        .level_0_xor_enable = t->tiling == T_UIF_XOR,
        .base_level = 0, .max_level = 0,
        .swizzle_r = SWIZZLE_RED, .swizzle_g = SWIZZLE_GREEN, .swizzle_b = SWIZZLE_BLUE, .swizzle_a = SWIZZLE_ALPHA,
        .texture_type = 4,                                   // RGBA8
        .image_depth = 1, .image_height = (uint32_t)h, .image_width = (uint32_t)w,
        .array_stride_64_byte_aligned = align_u(t->padded_h * align_u((uint32_t)w, 4) * 4, 64) / 64,
        .texture_base_pointer = t->bo.offset,
    };
    if (ts.level_0_is_strictly_uif) { ts.level_0_ub_pad = t->ub_pad; ts.extended = 1; }
    uint8_t *cpu = t->state.map;
    V3D42_TEXTURE_SHADER_STATE_pack(0, cpu, &ts);
    struct V3D42_SAMPLER_STATE ss = {
        .mag_filter_nearest = !linear, .min_filter_nearest = !linear, .mip_filter_nearest = 1,
        .min_level_of_detail = 0, .max_level_of_detail = 0,
        .wrap_s = V3D_WRAP_MODE_CLAMP, .wrap_t = V3D_WRAP_MODE_CLAMP, .wrap_r = V3D_WRAP_MODE_CLAMP,
        .depth_compare_function = V3D_COMPARE_FUNC_NEVER,
    };
    V3D42_SAMPLER_STATE_pack(0, cpu + 32, &ss);
    const struct pgl_shader_variant *sv = &pgl_variants[PGL_VARIANT_TEX];
    volatile uint32_t *u = (volatile uint32_t *)(cpu + 64);
    for (uint32_t i = 0; i < sv->fs_unif_count; i++) {
        uint32_t d = sv->fs_unif[i].data;
        u[i] = sv->fs_unif[i].type == PGL_U_TMU_P0 ? t->state.offset + PGL_U_DATA_BITS(d)
             : sv->fs_unif[i].type == PGL_U_TMU_P1 ? t->state.offset + 32 + PGL_U_DATA_BITS(d) : d;
    }
    u[sv->fs_unif_count] = 0;
    t->unif_va = t->state.offset + 64;
    return 0;
}

void mdgb_tex_store(int which, int x0, int y0, int w, int h, const uint32_t *src, int sw)
{
    if (!ok || which < 0 || which >= MDG_NTEX) return;
    struct vtex *t = &tex[which];
    uint8_t *base = t->bo.map;
    for (int y = y0; y < y0 + h; y++) {
        if ((unsigned)y >= (unsigned)t->h) continue;
        const uint32_t *s = src + (size_t)(y - y0) * sw - x0;
        for (int x = x0; x < x0 + w; x++) {
            if ((unsigned)x >= (unsigned)t->w) continue;
            uint32_t o;
            switch (t->tiling) {
            case T_LT:  o = lt_off((uint32_t)x, (uint32_t)y); break;
            case T_UB1: o = ublinear_off((uint32_t)x, (uint32_t)y, 1); break;
            case T_UB2: o = ublinear_off((uint32_t)x, (uint32_t)y, 2); break;
            case T_UIF_XOR: o = uif_off(t->padded_h, (uint32_t)x, (uint32_t)y, 1); break;
            default:    o = uif_off(t->padded_h, (uint32_t)x, (uint32_t)y, 0); break;
            }
            *(volatile uint32_t *)(base + o) = s[x];
        }
    }
}

// ---- frame resources ------------------------------------------------------------
#define VB_BYTES    (1u << 20)
#define BCL_BYTES   (64u << 10)
#define REC_BYTES   (128u << 10)
#define TALLOC_BYTES (384u << 10)
static struct v3d_bo vb, bcl_bo, rec_bo, out[2], rcl_bo, gen_bo, talloc_bo, tsda_bo, code_bo, defattr_bo;
static int cur;
static uint32_t code_va[3];
static uint64_t pending;               // ticket of a frame that outlived its budget (0 = none)
static int pending_out;

uint64_t mdgb_now_us(void) { return v3d_clock_us(); }
int mdgb_up(void) { return ok && v3d_up(); }

int mdgb_init(int w, int hmax)
{
    if (ok) return 0;
    if (w > MAXW || hmax > MAXH || !v3d_up()) return -1;
    if (v3d_bo_create(&block, MDG_RESERVE_BYTES)) { dbg_log("mdg: no GPU memory for the mini-dash reservation"); return -1; }
    block_used = 0;
    int tx = (MAXW + TILE - 1) / TILE, ty = (MAXH + TILE - 1) / TILE;
    if (sub(&out[0], MAXW * MAXH * 4, 4096) || sub(&out[1], MAXW * MAXH * 4, 4096) ||
        tex_init(&tex[MDG_TEX_MASK], MDG_MASK_W, MDG_MASK_H, 0) || tex_init(&tex[MDG_TEX_IMAGE], MDG_IMG_W, MDG_IMG_H, 1) ||
        sub(&vb, VB_BYTES, 4096) || sub(&bcl_bo, BCL_BYTES, 4096) || sub(&rec_bo, REC_BYTES, 4096) ||
        sub(&talloc_bo, TALLOC_BYTES, 4096) || sub(&tsda_bo, (uint32_t)(tx * ty * 256 + 4096), 4096) ||
        sub(&rcl_bo, 8192, 4096) || sub(&gen_bo, 4096, 4096) || sub(&code_bo, 24576, 4096) || sub(&defattr_bo, 4096, 4096)) {
        dbg_log("mdg: the reservation is too small");    // keep the block: nothing else may count on it
        return -1;
    }
    const struct pgl_shader_variant *sv = &pgl_variants[PGL_VARIANT_TEX];
    const uint64_t *src[3] = { sv->vs_code, sv->cs_code, sv->fs_code };
    uint32_t len[3] = { sv->vs_len, sv->cs_len, sv->fs_len }, off = 0;
    for (int s = 0; s < 3; s++) {
        volatile uint64_t *d = (volatile uint64_t *)((uint8_t *)code_bo.map + off);
        for (uint32_t i = 0; i < len[s]; i++) d[i] = src[s][i];
        code_va[s] = code_bo.offset + off;
        off = align_u(off + len[s] * 8 + 64, 256);
    }
    // Optional targets. The control renderer remains available on allocation failure.
    glass_ok = !tex_init(&reduced[0], MDG_GLASS_W, MDG_GLASS_H, 1) &&
               !tex_init(&reduced[1], MDG_GLASS_W, MDG_GLASS_H, 1) &&
               !tex_init(&half_res, MDG_GLASS_W/2, (MDG_GLASS_H+1)/2, 1) &&
               !tex_init(&tex[MDG_TEX_GLASS], MDG_GLASS_W, MDG_GLASS_H, 1);
    for (unsigned i=0; glass_ok && i<sizeof passes/sizeof *passes; ++i) {
        struct glass_pass *p = passes+i;
        if (off + p->bytes + 64 > FX_UNIF_OFFSET) { glass_ok = 0; break; }
        memcpy((uint8_t *)code_bo.map + off, p->code, p->bytes);
        p->va = code_bo.offset + off;
        off = align_u(off + p->bytes + 64, 256);
    }
    volatile uint32_t *d = defattr_bo.map;
    for (int i = 0; i < 16; i++) { d[i * 4] = 0; d[i * 4 + 1] = 0; d[i * 4 + 2] = 0; d[i * 4 + 3] = 0x3f800000u; }
    ok = 1;
    dbg_logdec("mdg: mini-dash GPU renderer ready, KB reserved ", (long)(block.size >> 10));
    dbg_logdec("mdg: KB of it used ", (long)(block_used >> 10));
    return 0;
}

int mdgb_idle(void)
{
    if (!pending) return 1;
    int r = v3d_wait_ticket(pending, 0);
    if (r == 1) return 0;
    pending = 0;                              // done or failed: its buffers are free again
    (void)pending_out;
    return 1;
}

struct mdg_vtx *mdgb_vertices(int *cap)
{
    *cap = (int)(VB_BYTES / sizeof(struct mdg_vtx)) - 6;  // independent backdrop quad
    return vb.map;
}

static uint8_t *rec_p; static uint32_t rec_used;
static uint8_t *rec_alloc(uint32_t bytes, uint32_t align, uint32_t *va)
{
    uint32_t o = align_u(rec_used, align);
    if (o + bytes > REC_BYTES) return 0;
    rec_used = o + bytes;
    *va = rec_bo.offset + o;
    return rec_p + o;
}
static uint32_t f2u(float f) { union { float f; uint32_t u; } x = { f }; return x.u; }
static uint32_t write_unif(const struct pgl_uniform *un, uint32_t count, float w, float h)
{
    uint32_t va;
    volatile uint32_t *u = (volatile uint32_t *)rec_alloc((count + 1) * 4, 16, &va);
    if (!u) return 0;
    for (uint32_t i = 0; i < count; i++) {
        switch (un[i].type) {
        case PGL_U_VP_X_SCALE:  u[i] = f2u(w * 0.5f * 256.0f); break;
        case PGL_U_VP_Y_SCALE:  u[i] = f2u(h * 0.5f * 256.0f); break;
        case PGL_U_VP_Z_SCALE:  u[i] = f2u(1.0f); break;
        case PGL_U_VP_Z_OFFSET: u[i] = f2u(0.0f); break;
        default:                u[i] = un[i].data; break;
        }
    }
    u[count] = 0;
    return va;
}

static int draw(int W, int H, const struct mdg_batch *b, int nb, uint32_t budget_us, const uint32_t **outp,
                struct vtex *target, uint32_t fs_code, uint32_t fs_uniforms)
{
    *outp = 0;
    if (!ok || !v3d_up()) return MDG_FAILED;
    if (pending && !mdgb_idle()) return MDG_TIMEOUT;
    int TX = (W + TILE - 1) / TILE, TY = (H + TILE - 1) / TILE;
    struct v3d_bo *o = target ? &target->bo : &out[cur];
    struct v3d_cl bcl;
    cl_init(&bcl, bcl_bo.map, bcl_bo.offset, bcl_bo.size);
    rec_p = rec_bo.map; rec_used = 0;

    cl_emit(&bcl, NUMBER_OF_LAYERS, l) { l.number_of_layers = 1; }
    cl_emit(&bcl, TILE_BINNING_MODE_CFG, c) {
        c.width_in_pixels = (uint32_t)W;
        c.height_in_pixels = (uint32_t)H;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
        c.tile_allocation_initial_block_size = TILE_ALLOCATION_INITIAL_BLOCK_SIZE_128B;
        c.tile_allocation_block_size = TILE_ALLOCATION_BLOCK_SIZE_64B;
    }
    cl_emit(&bcl, FLUSH_VCD_CACHE, fl);
    cl_emit(&bcl, START_TILE_BINNING, sb);
    cl_emit(&bcl, CLIPPER_XY_SCALING, c) {
        c.viewport_half_width_in_1_256th_of_pixel = W * 0.5f * 256.0f;
        c.viewport_half_height_in_1_256th_of_pixel = H * 0.5f * 256.0f;
    }
    cl_emit(&bcl, CLIPPER_Z_SCALE_AND_OFFSET, c) { c.viewport_z_scale_zc_to_zs = 1.0f; c.viewport_z_offset_zc_to_zs = 0.0f; }
    cl_emit(&bcl, CLIPPER_Z_MIN_MAX_CLIPPING_PLANES, c) { c.minimum_zw = 0.0f; c.maximum_zw = 1.0f; }
    cl_emit(&bcl, VIEWPORT_OFFSET, c) { c.fine_x = W * 0.5f; c.coarse_x = 0; c.fine_y = H * 0.5f; c.coarse_y = 0; }
    cl_emit(&bcl, OCCLUSION_QUERY_COUNTER, q);
    cl_emit(&bcl, LINE_WIDTH, lw) { lw.line_width = 1.0f; }

    const struct pgl_shader_variant *sv = &pgl_variants[PGL_VARIANT_TEX];
    uint32_t vs_u = write_unif(sv->vs_unif, sv->vs_unif_count, (float)W, (float)H);
    uint32_t cs_u = write_unif(sv->cs_unif, sv->cs_unif_count, (float)W, (float)H);
    int clip_w = -1, clip_h = -1, overflow = !vs_u || !cs_u;
    for (int i = 0; i < nb && !overflow; i++) {
        const struct mdg_batch *k = &b[i];
        if (k->count < 3 || k->tex >= MDG_NTEX) continue;
        int cw = k->cw > W ? W : k->cw, ch = k->ch > H ? H : k->ch;
        if (cw <= 0 || ch <= 0) continue;
        if (cw != clip_w || ch != clip_h) {
            cl_emit(&bcl, CLIP_WINDOW, c) {
                c.clip_window_left_pixel_coordinate = 0;
                c.clip_window_bottom_pixel_coordinate = 0;    // V3D: top-left origin (as pgl_v3d.c)
                c.clip_window_width_in_pixels = (uint32_t)cw;
                c.clip_window_height_in_pixels = (uint32_t)ch;
            }
            clip_w = cw; clip_h = ch;
        }
        uint32_t rec_va, rec_len = V3D42_GL_SHADER_STATE_RECORD_length + sv->num_attrs * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length;
        uint8_t *r = rec_alloc(rec_len, 64, &rec_va);
        if (!r) { overflow = 1; break; }
        struct V3D42_GL_SHADER_STATE_RECORD rec = *sv->record;
        rec.address_of_default_attribute_values = defattr_bo.offset;
        rec.vertex_shader_code_address = code_va[0];
        rec.vertex_shader_uniforms_address = vs_u;
        rec.coordinate_shader_code_address = code_va[1];
        rec.coordinate_shader_uniforms_address = cs_u;
        int mask = target && k->tex == MDG_TEX_IMAGE;
        rec.fragment_shader_code_address = mask ? passes[CORNER].va : target ? fs_code : code_va[2];
        rec.fragment_shader_uniforms_address = target ? fs_uniforms + i*FX_UNIF_STRIDE : tex[k->tex].unif_va;
        uint8_t tmp[V3D42_GL_SHADER_STATE_RECORD_length + 4 * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length];
        V3D42_GL_SHADER_STATE_RECORD_pack(0, tmp, &rec);
        uint32_t vb_va = vb.offset + (uint32_t)k->first * (uint32_t)sizeof(struct mdg_vtx);
        for (uint32_t a = 0; a < sv->num_attrs; a++) {
            struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD at = sv->attrs[a];
            at.address = vb_va + sv->attr_offset[a];
            at.maximum_index = (uint32_t)k->count;
            V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_pack(0, tmp + V3D42_GL_SHADER_STATE_RECORD_length +
                                                        a * V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length, &at);
        }
        for (uint32_t n = 0; n < rec_len; n++) ((volatile uint8_t *)r)[n] = tmp[n];
        cl_emit(&bcl, VCM_CACHE_SIZE, vc) { vc.number_of_16_vertex_batches_for_binning = 4; vc.number_of_16_vertex_batches_for_rendering = 4; }
        cl_emit(&bcl, GL_SHADER_STATE, g) { g.address = rec_va; g.number_of_attribute_arrays = sv->num_attrs; }
        cl_emit(&bcl, CFG_BITS, c) {
            c.enable_forward_facing_primitive = 1;
            c.enable_reverse_facing_primitive = 1;
            c.clockwise_primitives = 1;
            c.line_rasterization = 1;
            c.depth_test_function = V3D_COMPARE_FUNC_ALWAYS;
            c.z_updates_enable = 0;
            c.early_z_enable = 0;
            c.early_z_updates_enable = 0;
            c.blend_enable = 1;
            c.direct3d_provoking_vertex = 1;
        }
        cl_emit(&bcl, ZERO_ALL_FLAT_SHADE_FLAGS, z);
        cl_emit(&bcl, ZERO_ALL_NON_PERSPECTIVE_FLAGS, z);
        cl_emit(&bcl, ZERO_ALL_CENTROID_FLAGS, z);
        cl_emit(&bcl, BLEND_ENABLES, be) { be.mask = 1; }
        cl_emit(&bcl, BLEND_CFG, bc) {
            int premul = target && (fs_code == passes[LAYER].va || fs_code == passes[PLANE].va);
            bc.color_blend_src_factor = mask ? V3D_BLEND_FACTOR_ZERO :
                premul ? V3D_BLEND_FACTOR_ONE : V3D_BLEND_FACTOR_SRC_ALPHA;
            bc.color_blend_dst_factor = mask ? V3D_BLEND_FACTOR_ONE : V3D_BLEND_FACTOR_INV_SRC_ALPHA;
            bc.color_blend_mode = 0;
            bc.alpha_blend_src_factor = V3D_BLEND_FACTOR_ONE;
            bc.alpha_blend_dst_factor = mask ? V3D_BLEND_FACTOR_ZERO : V3D_BLEND_FACTOR_INV_SRC_ALPHA;
            bc.alpha_blend_mode = 0;
            bc.render_target_mask = 1;
        }
        cl_emit(&bcl, POINT_SIZE, p) { p.point_size = 1.0f; }
        cl_emit(&bcl, SAMPLE_STATE, s) { s.mask = 15; s.coverage = 1.0f; }
        cl_emit(&bcl, COLOR_WRITE_MASKS, m) { m.mask = 0xFFF0u; }
        cl_emit(&bcl, VERTEX_ARRAY_PRIMS, d) { d.mode = V3D_PRIM_TRIANGLES; d.length = (uint32_t)k->count; d.index_of_first_vertex = 0; }
    }
    cl_emit(&bcl, FLUSH, fl2);

    struct v3d_cl rcl, gen;
    cl_init(&rcl, rcl_bo.map, rcl_bo.offset, rcl_bo.size);
    cl_init(&gen, gen_bo.map, gen_bo.offset, gen_bo.size);
    uint32_t gen_start = cl_addr(&gen);
    cl_emit(&gen, TILE_COORDINATES_IMPLICIT, t);
    cl_emit(&gen, END_OF_LOADS, e);
    cl_emit(&gen, PRIM_LIST_FORMAT, p) { p.primitive_type = LIST_TRIANGLES; }
    cl_emit(&gen, SET_INSTANCEID, si) { si.instance_id = 0; }
    cl_emit(&gen, BRANCH_TO_IMPLICIT_TILE_LIST, br);
    cl_emit(&gen, STORE_TILE_BUFFER_GENERAL, s) {
        s.buffer_to_store = RENDER_TARGET_0;
        s.address = o->offset;
        s.output_image_format = V3D_OUTPUT_IMAGE_FORMAT_RGBA8;
        s.memory_format = target ? (target->tiling == T_UIF_XOR ? V3D_MEMORY_FORMAT_UIF_XOR :
                                    V3D_MEMORY_FORMAT_UIF_NO_XOR) : V3D_MEMORY_FORMAT_RASTER;
        s.clear_buffer_being_stored = 1;
        s.r_b_swap = !target;                                   // XRGB words for the HVS
        s.height_in_ub_or_stride = target ? target->padded_h / 8 : (uint32_t)(W * 4);
        s.decimate_mode = V3D_DECIMATE_MODE_SAMPLE_0;
    }
    cl_emit(&gen, END_OF_TILE_MARKER, e2);
    cl_emit(&gen, RETURN_FROM_SUB_LIST, rt);
    uint32_t gen_end = cl_addr(&gen);

    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COMMON, c) {
        c.early_z_disable = 1;
        c.early_depth_stencil_clear = 1;
        c.internal_depth_type = V3D_INTERNAL_TYPE_DEPTH_24;
        c.image_width_pixels = (uint32_t)W;
        c.image_height_pixels = (uint32_t)H;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1, c) { c.clear_color_low_32_bits = 0xFF000000u; c.render_target_number = 0; }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COLOR, c) {
        c.render_target_0_internal_bpp = V3D_INTERNAL_BPP_32;
        c.render_target_0_internal_type = V3D_INTERNAL_TYPE_8;
        c.render_target_0_clamp = V3D_RENDER_TARGET_CLAMP_NONE;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES, c) { c.z_clear_value = 1.0f; c.stencil_clear_value = 0; }
    cl_emit(&rcl, TILE_LIST_INITIAL_BLOCK_SIZE, c) {
        c.use_auto_chained_tile_lists = 1;
        c.size_of_first_block_in_chained_tile_lists = TILE_ALLOCATION_BLOCK_SIZE_128B;
    }
    cl_emit(&rcl, MULTICORE_RENDERING_SUPERTILE_CFG, c) {
        c.number_of_bin_tile_lists = 1;
        c.total_frame_width_in_tiles = (uint32_t)TX;
        c.total_frame_height_in_tiles = (uint32_t)TY;
        c.supertile_width_in_tiles = 1;
        c.supertile_height_in_tiles = 1;
        c.total_frame_width_in_supertiles = (uint32_t)TX;
        c.total_frame_height_in_supertiles = (uint32_t)TY;
    }
    for (int i = 0; i < 2; i++) {                         // initial clear + GFXH-1742 dummy store
        cl_emit(&rcl, TILE_COORDINATES, t) { t.tile_column_number = 0; t.tile_row_number = 0; }
        cl_emit(&rcl, END_OF_LOADS, e);
        cl_emit(&rcl, STORE_TILE_BUFFER_GENERAL, s) { s.buffer_to_store = NONE; }
        if (i == 0) cl_emit(&rcl, CLEAR_TILE_BUFFERS, c) { c.clear_z_stencil_buffer = 0; c.clear_all_render_targets = 1; }
        cl_emit(&rcl, END_OF_TILE_MARKER, e);
    }
    cl_emit(&rcl, FLUSH_VCD_CACHE, f3);
    cl_emit(&rcl, MULTICORE_RENDERING_TILE_LIST_SET_BASE, l) { l.address = talloc_bo.offset; }
    cl_emit(&rcl, START_ADDRESS_OF_GENERIC_TILE_LIST, g) { g.start = gen_start; g.end = gen_end; }
    for (int y = 0; y < TY; y++)
        for (int x = 0; x < TX; x++)
            cl_emit(&rcl, SUPERTILE_COORDINATES, c) { c.column_number_in_supertiles = (uint32_t)x; c.row_number_in_supertiles = (uint32_t)y; }
    cl_emit(&rcl, END_OF_RENDERING, eor);
    if (overflow || bcl.overflow || rcl.overflow || gen.overflow) return MDG_FULL;

    struct v3d_submit_cl s = {
        .bcl_start = bcl.va, .bcl_end = cl_addr(&bcl),
        .rcl_start = rcl.va, .rcl_end = cl_addr(&rcl),
        .qma = talloc_bo.offset, .qms = talloc_bo.size,
        .qts = tsda_bo.offset,
    };
    uint64_t ticket = 0;
    int r = v3d_submit_cl_async(&s, JOB_DEADLINE_MS, &ticket);
    if (r == -11) return MDG_BUSY;           // the FIFO is full: the game has work queued
    if (r) return MDG_FAILED;
    r = v3d_wait_ticket(ticket, budget_us);
    // Passes borrowing scanout or shell memory cannot outlive the caller.
    // Queue deadlines and the ordinary GPU watchdog still apply.
    if (r == 1 && target && (fs_code == passes[REDUCE].va || fs_code == passes[LAYER].va || fs_code == passes[PREVIEW].va || fs_code == passes[PLANE].va)) r = v3d_wait_ticket(ticket, UINT64_MAX);
    if (r == 1) { pending = ticket; pending_out = cur; return MDG_TIMEOUT; }
    if (r) return MDG_FAILED;
    *outp = o->map;
    if (!target) cur ^= 1;
    return MDG_OK;
}

int mdgb_render(int w, int h, const struct mdg_batch *b, int nb, int nv, uint32_t us, const uint32_t **outp)
{
    (void)nv;
    return draw(w, h, b, nb, us, outp, 0, 0, 0);
}

// All three targets have their own state. Do not clobber the TEX uniforms
// of the final texture or the vertex list of a retained panel.
static int pass_uniforms(int index, unsigned slot, const struct vtex *a, const struct vtex *b,
                         uint32_t src, const uint32_t *params)
{
    const struct glass_pass *p = &passes[index];
    if (slot >= SCENE_MAX || p->count >= FX_UNIF_STRIDE/4) return -1;
    unsigned off = FX_UNIF_OFFSET + slot*FX_UNIF_STRIDE;
    volatile uint32_t *u = (volatile uint32_t *)((uint8_t *)code_bo.map + off);
    for (unsigned i=0; i<p->count; ++i) {
        uint32_t d = p->words[i].data;
        switch (p->words[i].kind) {
        case G_SRC:     u[i] = src; break;
        case G_PARAM:   u[i] = params[d]; break;
        case G_TEXTURE: u[i] = (d>>24 ? b : a)->state.offset + PGL_U_DATA_BITS(d); break;
        case G_SAMPLER: u[i] = ((d>>24)==3 ? b : a)->state.offset + 32 + PGL_U_DATA_BITS(d); break;
        default:        u[i] = d; break;
        }
    }
    u[p->count] = 0;
    return 0;
}

static int pass_draw(int index, struct vtex *dst, int count, unsigned radius)
{
    int first;
    struct mdg_vtx *v = mdgb_vertices(&first);
    static const struct mdg_vtx quad[] = {
        {-1,-1,0,1,0,0,1,1,1,1}, {1,-1,0,1,1,0,1,1,1,1}, {-1,1,0,1,0,1,1,1,1,1},
        {1,-1,0,1,1,0,1,1,1,1},  {1,1,0,1,1,1,1,1,1,1},  {-1,1,0,1,0,1,1,1,1,1}
    };
    memcpy(v+first, quad, sizeof quad);
    struct mdg_batch batch[SCENE_MAX];
    if (count <= 0 || count > SCENE_MAX) return -1;
    for (int i=0; i<count; ++i) batch[i] = (struct mdg_batch){0,0,0,dst->w,dst->h,first,6};
    if (radius) {
        uint32_t args[] = {f2u(dst->w),f2u(dst->h),f2u(radius)};
        if (pass_uniforms(CORNER,count,0,0,0,args)) return -1;
        batch[count] = batch[0];
        batch[count++].tex = MDG_TEX_IMAGE;   // alpha-only draw
    }
    const uint32_t *unused;
    return draw(dst->w, dst->h, batch, count, 6000, &unused, dst, passes[index].va, code_bo.offset+FX_UNIF_OFFSET);
}

static int glass_draw(int index, struct vtex *dst, const struct vtex *a, const struct vtex *b,
                      uint32_t src, const uint32_t *params)
{
    if (pass_uniforms(index,0,a,b,src,params)) return -1;
    return pass_draw(index,dst,1,0);
}

static int mapped_plane(const void *ptr, unsigned pitch, unsigned w, unsigned h)
{
    return ptr && !((uintptr_t)ptr & 3) && w && h && w <= 4096 && h <= 4096 &&
           !(pitch%4) && pitch >= 4*w && pitch <= 4096*4 &&
           v3d_pool_contains(ptr,(h-1)*pitch+4*w);
}

// One ordered draw per visible layer in the same tile list. No partial
// composition when a layer is in CPU-only memory.
static int reduce_layers(struct vtex *raw, const struct sg_plane *planes, int n, int left)
{
    unsigned pitch;
    const uint32_t *src = scene_opaque(planes,n,left,0,672,1080,&pitch);
    if (src && mapped_plane(src,pitch,672,1080)) {
        uint32_t stride = pitch/4;
        return glass_draw(REDUCE,raw,0,0,(uint32_t)(uintptr_t)src,&stride);
    }
    int count = 0;
    for (int i=0; i<n; ++i) {
        const struct sg_plane *q = &planes[i];
        if (!q->alpha12 || !q->dw || !q->dh || q->x >= left+672 || q->y >= 1080 ||
            (int64_t)q->x+q->dw <= left || (int64_t)q->y+q->dh <= 0) continue;
        if (!mapped_plane(q->buf,q->pitch,q->sw,q->sh)) return -1;
        uint32_t params[] = {f2u((float)left-q->x),f2u(-(float)q->y),f2u(q->dw),f2u(q->dh),
            f2u(q->sw),f2u(q->sh),q->pitch/4,f2u(q->alpha12/4095.f),f2u(q->argb ? 1.f : 0.f)};
        if (pass_uniforms(LAYER,count++,0,0,(uint32_t)(uintptr_t)q->buf,params)) return -1;
    }
    return pass_draw(LAYER,raw,count,0);
}

// The shell provides only a BO it owns. Derive the complete UIF layout
// here and verify the padded target against that allocation before use.
int mdgb_preview(const struct app_plane_hw *planes, int n, unsigned sw, unsigned sh,
                 uint32_t va, uint32_t available, unsigned w, unsigned h, unsigned radius)
{
    if (!glass_ok || !mdgb_up() || !mdgb_idle() || !planes || n<1 || n>APP_PLANES_MAX ||
        !va || (va&4095) || w<32 || h<8 || w>960 || h>540 || radius>w/2 || radius>h/2) return -1;
    struct vtex target = {.w=w, .h=h};
    uint32_t bytes = level0_size(&target);
    if (bytes>available || !v3d_pool_contains((void *)(uintptr_t)va,bytes)) return -1;
    target.bo.offset=va;
    target.bo.size=bytes;
    int pass = PLANE;
    for (int i=0; i<n; ++i) {
        const struct app_plane_hw *q = planes+i;
        if (!q->dw || !q->dh || !mapped_plane((const void *)(uintptr_t)q->addr,q->pitch,q->sw,q->sh)) return -1;
        if (n==1 && !q->argb && q->a12==4095 && !q->x && !q->y && q->dw==sw && q->dh==sh &&
            !(q->nearest && (q->sw<w || q->sh<h))) {
            pass = PREVIEW;
            uint32_t args[] = {f2u(q->sw), f2u(q->sh), q->pitch/4};
            if (pass_uniforms(pass,i,0,0,(uint32_t)q->addr,args)) return -1;
        } else {
            uint32_t args[] = {f2u(sw),f2u(sh),f2u(q->x),f2u(q->y),f2u(q->dw),f2u(q->dh),
                f2u(q->sw),f2u(q->sh),q->pitch/4,f2u(q->a12/4095.f),f2u(q->argb ? 1.f : 0.f),
                f2u(q->nearest ? 1.f : 0.f)};
            if (pass_uniforms(pass,i,0,0,(uint32_t)q->addr,args)) return -1;
        }
    }
    return pass_draw(pass,&target,n,radius);
}

// Compare only reduced texels, including deterministic padding in the
// zero-initialized allocation. Alternating scanout addresses are not damage.
static int same_scene(const struct vtex *a, const struct vtex *b)
{
    uint32_t x[128], y[128];
    for (unsigned i=0; i<a->bo.size/4; i+=128) {
        rgb_read_row(x, (const uint32_t *)a->bo.map+i, 128);
        rgb_read_row(y, (const uint32_t *)b->bo.map+i, 128);
        if (memcmp(x,y,sizeof x)) return 0;
    }
    return 1;
}

int mdgb_glass(const struct sg_plane *planes, int n, int left, int strength, uint32_t tint,
               unsigned keep, int light, int reuse)
{
    static int current;
    if (!glass_ok || !mdgb_up() || !mdgb_idle() || !planes || n<=0 || n>SCENE_MAX) return -1;
    struct vtex *raw = &reduced[current^1];
    uint32_t params[8] = {0};
    if (reduce_layers(raw,planes,n,left)) return -1;
    if (reuse && same_scene(raw, &reduced[current])) return 0;
    float radius = strength * 0.01f;
    float spread = 0.5f + 1.5f * radius;
    params[0] = f2u(spread / raw->w);
    params[1] = f2u(spread / raw->h);
    if (glass_draw(DOWN, &half_res, raw, 0, 0, params)) return -1;
    params[0] = f2u(0.5f * spread / half_res.w);
    params[1] = f2u(0.5f * spread / half_res.h);
    params[2] = f2u(radius < 0.4f ? radius * 2.5f : 1.0f);
    params[3] = f2u(light ? 1.0f : 0.0f);
    for (int i=0; i<3; ++i)
        params[4+i] = f2u(((tint>>(16-8*i))&255) * (256-keep) / (255.0f*256));
    params[7] = f2u(keep / 256.0f);
    if (glass_draw(FINISH, &tex[MDG_TEX_GLASS], &half_res, raw, 0, params)) return -1;
    current ^= 1;
    return 1;
}

// Rare panel-render fallback. Preserve the completed GPU backdrop even
// if an atlas overflow or a busy queue forces CPU text rendering.
void mdgb_glass_read(uint32_t *dst)
{
    const struct vtex *t = &tex[MDG_TEX_GLASS];
    for (int y=0; y<t->h; ++y)
        for (int x=0; x<t->w; ++x) {
            uint32_t off = uif_off(t->padded_h,x,y,t->tiling==T_UIF_XOR);
            uint32_t c = *(const uint32_t *)((const uint8_t *)t->bo.map+off);
            *dst++ = (c&255)<<16 | (c&0xff00) | ((c>>16)&255);
        }
}

#else   // no V3D: the CPU draws every frame
uint64_t mdgb_now_us(void) { return 0; }
int mdgb_up(void) { return 0; }
int mdgb_init(int w, int hmax) { (void)w; (void)hmax; return -1; }
int mdgb_idle(void) { return 0; }
void mdgb_tex_store(int t, int x, int y, int w, int h, const uint32_t *p, int s) { (void)t; (void)x; (void)y; (void)w; (void)h; (void)p; (void)s; }
struct mdg_vtx *mdgb_vertices(int *cap) { *cap = 0; return 0; }
int mdgb_render(int W, int H, const struct mdg_batch *b, int nb, int nv, uint32_t budget_us, const uint32_t **o)
{ (void)W; (void)H; (void)b; (void)nb; (void)nv; (void)budget_us; *o = 0; return MDG_FAILED; }
#endif
