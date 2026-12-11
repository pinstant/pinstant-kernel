// pgl.c - the GL front-end of "pgl", a small OpenGL 1.1 subset for GLQuake.
//
// Everything GL-shaped happens here on the CPU: state tracking, the
// modelview/projection matrix stacks, immediate mode (glBegin/glVertex/
// glEnd), transformation to clip space, primitive assembly into triangle
// lists, texture objects (an RGBA8 CPU copy of every level). Consecutive
// primitives with the same state are batched into one draw. A back-end
// (pgl_backend.h) rasterises the batches: the V3D GPU on the Pi.
//
// GPL-2.0-or-later (this project).

#include <GL/gl.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "pgl_backend.h"

struct pgl_stats pgl_stats;

// ------------------------------------------------------------------ state
#define MV_DEPTH 32
#define PR_DEPTH 4

static float mv[MV_DEPTH][16], pr[PR_DEPTH][16];
static int mv_top, pr_top;
static GLenum mat_mode = GL_MODELVIEW;
static float mvp[16];
static int mvp_dirty = 1;

static int fb_w, fb_h;

static struct {
    int texture_2d, blend, depth_test, alpha_test, cull_face;
    GLenum blend_src, blend_dst, depth_func, cull_mode, env_mode, alpha_func;
    float alpha_ref;
    int depth_mask;
    unsigned color_mask;
    float depth_n, depth_f;
    int vp[4];
    float clear_color[4], clear_depth;
} gs;

static float cur_col[4] = { 1, 1, 1, 1 };
static float cur_tc[2];

// textures
#define MAX_TEX 16384
static struct pgl_tex *texs[MAX_TEX];
static unsigned bound_tex;

// immediate mode
static GLenum prim = 0xFFFF;              // 0xFFFF = outside glBegin
static struct pgl_vtx *imm;
static int imm_n, imm_cap;

// current batch
static struct pgl_state batch_st;
static struct pgl_vtx *batch_first;
static int batch_n;
static int frame_open;

// ------------------------------------------------------------------ matrices
static void mat_ident(float *m)
{
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1;
}

// r = a * b (column-major, as OpenGL)
static void mat_mul(float *r, const float *a, const float *b)
{
    float t[16];
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++)
            t[c * 4 + rr] = a[0 * 4 + rr] * b[c * 4 + 0] + a[1 * 4 + rr] * b[c * 4 + 1] +
                            a[2 * 4 + rr] * b[c * 4 + 2] + a[3 * 4 + rr] * b[c * 4 + 3];
    memcpy(r, t, sizeof t);
}

static float *cur_mat(void)
{
    return mat_mode == GL_PROJECTION ? pr[pr_top] : mv[mv_top];
}

static void mult_cur(const float *m)
{
    float *c = cur_mat();
    mat_mul(c, c, m);
    mvp_dirty = 1;
}

void glMatrixMode(GLenum mode) { mat_mode = mode; }
void glLoadIdentity(void) { mat_ident(cur_mat()); mvp_dirty = 1; }
void glLoadMatrixf(const GLfloat *m) { memcpy(cur_mat(), m, 16 * sizeof(float)); mvp_dirty = 1; }
void glMultMatrixf(const GLfloat *m) { mult_cur(m); }

void glPushMatrix(void)
{
    if (mat_mode == GL_PROJECTION) {
        if (pr_top + 1 < PR_DEPTH) { memcpy(pr[pr_top + 1], pr[pr_top], sizeof pr[0]); pr_top++; }
    } else if (mv_top + 1 < MV_DEPTH) {
        memcpy(mv[mv_top + 1], mv[mv_top], sizeof mv[0]);
        mv_top++;
    }
}

void glPopMatrix(void)
{
    if (mat_mode == GL_PROJECTION) { if (pr_top) pr_top--; }
    else if (mv_top) mv_top--;
    mvp_dirty = 1;
}

void glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    float m[16];
    mat_ident(m);
    m[0] = (float)(2 / (r - l));
    m[5] = (float)(2 / (t - b));
    m[10] = (float)(-2 / (f - n));
    m[12] = (float)(-(r + l) / (r - l));
    m[13] = (float)(-(t + b) / (t - b));
    m[14] = (float)(-(f + n) / (f - n));
    mult_cur(m);
}

void glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
    float m[16];
    memset(m, 0, sizeof m);
    m[0] = (float)(2 * n / (r - l));
    m[5] = (float)(2 * n / (t - b));
    m[8] = (float)((r + l) / (r - l));
    m[9] = (float)((t + b) / (t - b));
    m[10] = (float)(-(f + n) / (f - n));
    m[11] = -1;
    m[14] = (float)(-2 * f * n / (f - n));
    mult_cur(m);
}

void glRotatef(GLfloat a, GLfloat x, GLfloat y, GLfloat z)
{
    float len = sqrtf(x * x + y * y + z * z);
    if (len == 0) return;
    x /= len; y /= len; z /= len;
    float rad = a * (float)(M_PI / 180.0);
    float c = (float)cos(rad), s = (float)sin(rad), ic = 1 - c;
    float m[16];
    m[0] = x * x * ic + c;     m[4] = x * y * ic - z * s; m[8] = x * z * ic + y * s;  m[12] = 0;
    m[1] = y * x * ic + z * s; m[5] = y * y * ic + c;     m[9] = y * z * ic - x * s;  m[13] = 0;
    m[2] = x * z * ic - y * s; m[6] = y * z * ic + x * s; m[10] = z * z * ic + c;     m[14] = 0;
    m[3] = 0;                  m[7] = 0;                  m[11] = 0;                  m[15] = 1;
    mult_cur(m);
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    float *c = cur_mat();
    for (int i = 0; i < 4; i++)
        c[12 + i] += c[i] * x + c[4 + i] * y + c[8 + i] * z;
    mvp_dirty = 1;
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    float *c = cur_mat();
    for (int i = 0; i < 4; i++) { c[i] *= x; c[4 + i] *= y; c[8 + i] *= z; }
    mvp_dirty = 1;
}

void glGetFloatv(GLenum pname, GLfloat *p)
{
    switch (pname) {
    case GL_MODELVIEW_MATRIX:  memcpy(p, mv[mv_top], 16 * sizeof(float)); break;
    case GL_PROJECTION_MATRIX: memcpy(p, pr[pr_top], 16 * sizeof(float)); break;
    case GL_VIEWPORT: for (int i = 0; i < 4; i++) p[i] = (float)gs.vp[i]; break;
    default: p[0] = 0; break;
    }
}

void glGetIntegerv(GLenum pname, GLint *p)
{
    switch (pname) {
    case GL_VIEWPORT: for (int i = 0; i < 4; i++) p[i] = gs.vp[i]; break;
    case GL_MAX_TEXTURE_SIZE: p[0] = 2048; break;
    default: p[0] = 0; break;
    }
}

// ------------------------------------------------------------------ state setters
static int *cap_ptr(GLenum cap)
{
    switch (cap) {
    case GL_TEXTURE_2D: return &gs.texture_2d;
    case GL_BLEND:      return &gs.blend;
    case GL_DEPTH_TEST: return &gs.depth_test;
    case GL_ALPHA_TEST: return &gs.alpha_test;
    case GL_CULL_FACE:  return &gs.cull_face;
    }
    return 0;
}
void glEnable(GLenum cap)  { int *p = cap_ptr(cap); if (p) *p = 1; }
void glDisable(GLenum cap) { int *p = cap_ptr(cap); if (p) *p = 0; }
GLboolean glIsEnabled(GLenum cap) { int *p = cap_ptr(cap); return p ? (GLboolean)*p : 0; }
void glBlendFunc(GLenum s, GLenum d) { gs.blend_src = s; gs.blend_dst = d; }
void glAlphaFunc(GLenum f, GLclampf ref) { gs.alpha_func = f; gs.alpha_ref = ref; }
void glDepthFunc(GLenum f) { gs.depth_func = f; }
void glDepthMask(GLboolean f) { gs.depth_mask = f != 0; }
void glDepthRange(GLclampd n, GLclampd f) { gs.depth_n = (float)n; gs.depth_f = (float)f; }
void glCullFace(GLenum m) { gs.cull_mode = m; }
void glFrontFace(GLenum m) { (void)m; }
void glPolygonMode(GLenum f, GLenum m) { (void)f; (void)m; }
void glShadeModel(GLenum m) { (void)m; }
void glHint(GLenum t, GLenum m) { (void)t; (void)m; }
void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    gs.color_mask = (r ? 1u : 0) | (g ? 2u : 0) | (b ? 4u : 0) | (a ? 8u : 0);
}
void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { gs.vp[0] = x; gs.vp[1] = y; gs.vp[2] = w; gs.vp[3] = h; }
void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }
void glTexEnvf(GLenum t, GLenum p, GLfloat v) { if (t == GL_TEXTURE_ENV && p == GL_TEXTURE_ENV_MODE) gs.env_mode = (GLenum)v; }
void glTexEnvi(GLenum t, GLenum p, GLint v) { glTexEnvf(t, p, (GLfloat)v); }
void glFogf(GLenum p, GLfloat v) { (void)p; (void)v; }
void glFogi(GLenum p, GLint v) { (void)p; (void)v; }
void glFogfv(GLenum p, const GLfloat *v) { (void)p; (void)v; }
void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    gs.clear_color[0] = r; gs.clear_color[1] = g; gs.clear_color[2] = b; gs.clear_color[3] = a;
}
void glClearDepth(GLclampd d) { gs.clear_depth = (float)d; }
void glDrawBuffer(GLenum m) { (void)m; }
void glReadBuffer(GLenum m) { (void)m; }
void glPixelStorei(GLenum p, GLint v) { (void)p; (void)v; }
GLenum glGetError(void) { return GL_NO_ERROR; }

void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    (void)x; (void)y; (void)format; (void)type;
    memset(pixels, 0, (size_t)w * (size_t)h * 3);
}

const GLubyte *glGetString(GLenum name)
{
    switch (name) {
    case GL_VENDOR:   return (const GLubyte *)"Pi400 Console OS";
    case GL_RENDERER: return (const GLubyte *)"pgl on Broadcom V3D 4.2";
    case GL_VERSION:  return (const GLubyte *)"1.1 pgl";
    default:          return (const GLubyte *)"";
    }
}

// ------------------------------------------------------------------ textures
int pgl_tex_overflow;                       // texture names >= MAX_TEX (drawn untextured)

static struct pgl_tex *tex_get(unsigned id)
{
    if (id >= MAX_TEX) { pgl_tex_overflow++; return 0; }
    if (!texs[id]) {
        struct pgl_tex *t = calloc(1, sizeof *t);
        if (!t) return 0;
        t->id = id;
        t->min_filter = GL_NEAREST_MIPMAP_LINEAR;   // GL defaults
        t->mag_filter = GL_LINEAR;
        t->wrap_s = t->wrap_t = GL_REPEAT;
        texs[id] = t;
    }
    return texs[id];
}

void glGenTextures(GLsizei n, GLuint *t)
{
    static unsigned next = 12000;           // GLQuake picks its own numbers below this
    for (int i = 0; i < n; i++) t[i] = next < MAX_TEX ? next++ : 0;
}
static void flush_batch(void);
void glDeleteTextures(GLsizei n, const GLuint *ids)
{
    for (int i = 0; i < n; i++) {
        unsigned id = ids[i];
        if (id == 0 || id >= MAX_TEX || !texs[id]) continue;
        struct pgl_tex *t = texs[id];
        if (batch_n && batch_st.tex == t) flush_batch();
        pglb_tex_delete(t);                 // back-end frees its storage once the GPU is done
        for (int l = 0; l < PGL_MAX_LEVELS; l++) free(t->data[l]);
        free(t);
        texs[id] = 0;
    }
}
void glBindTexture(GLenum target, GLuint id) { (void)target; bound_tex = id; }

// Convert one row of client pixels to RGBA8 (byte 0 = R).
static void convert_row(uint32_t *d, const uint8_t *s, int w, GLenum format)
{
    switch (format) {
    case GL_RGBA:
        memcpy(d, s, (size_t)w * 4);
        break;
    case GL_RGB:
        for (int i = 0; i < w; i++, s += 3)
            d[i] = (uint32_t)s[0] | ((uint32_t)s[1] << 8) | ((uint32_t)s[2] << 16) | 0xFF000000u;
        break;
    case GL_LUMINANCE:
        for (int i = 0; i < w; i++)
            d[i] = (uint32_t)s[i] * 0x010101u | 0xFF000000u;
        break;
    case GL_INTENSITY:
        for (int i = 0; i < w; i++)
            d[i] = (uint32_t)s[i] * 0x01010101u;
        break;
    case GL_ALPHA:
        for (int i = 0; i < w; i++)
            d[i] = (uint32_t)s[i] << 24;
        break;
    case GL_LUMINANCE_ALPHA:
        for (int i = 0; i < w; i++, s += 2)
            d[i] = (uint32_t)s[0] * 0x010101u | ((uint32_t)s[1] << 24);
        break;
    default:
        memset(d, 0xFF, (size_t)w * 4);
        break;
    }
}
static int bytes_pp(GLenum format)
{
    switch (format) {
    case GL_RGBA: return 4;
    case GL_RGB: return 3;
    case GL_LUMINANCE_ALPHA: return 2;
    default: return 1;
    }
}

static void flush_batch(void);

void glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h,
                  GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    (void)target; (void)ifmt; (void)border; (void)type;
    struct pgl_tex *t = tex_get(bound_tex);
    if (!t || level < 0 || level >= PGL_MAX_LEVELS || w <= 0 || h <= 0) return;
    if (batch_n && batch_st.tex == t) flush_batch();
    if (t->w[level] != w || t->h[level] != h || !t->data[level]) {
        free(t->data[level]);
        t->data[level] = malloc((size_t)w * (size_t)h * 4);
        t->w[level] = w;
        t->h[level] = h;
        if (level == 0) {               // a new level 0 invalidates the old chain
            for (int l = 1; l < PGL_MAX_LEVELS; l++) { free(t->data[l]); t->data[l] = 0; t->w[l] = t->h[l] = 0; }
            t->levels = 0;
        }
    }
    if (!t->data[level]) return;
    if (pixels) {
        const uint8_t *s = pixels;
        int bpp = bytes_pp(format);
        for (int y = 0; y < h; y++) convert_row(t->data[level] + (size_t)y * w, s + (size_t)y * w * bpp, w, format);
    } else {
        memset(t->data[level], 0, (size_t)w * (size_t)h * 4);
    }
    if (level + 1 > t->levels) t->levels = level + 1;
    pglb_tex_update(t, level, 0, 0, w, h);
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                     GLenum format, GLenum type, const GLvoid *pixels)
{
    (void)target; (void)type;
    struct pgl_tex *t = tex_get(bound_tex);
    if (!t || level < 0 || level >= t->levels || !t->data[level] || !pixels) return;
    if (x < 0 || y < 0 || x + w > t->w[level] || y + h > t->h[level]) return;
    if (batch_n && batch_st.tex == t) flush_batch();
    const uint8_t *s = pixels;
    int bpp = bytes_pp(format);
    for (int r = 0; r < h; r++)
        convert_row(t->data[level] + (size_t)(y + r) * t->w[level] + x, s + (size_t)r * w * bpp, w, format);
    pglb_tex_update(t, level, x, y, w, h);
}

void glTexParameterf(GLenum target, GLenum p, GLfloat v)
{
    (void)target;
    struct pgl_tex *t = tex_get(bound_tex);
    if (!t) return;
    if (batch_n && batch_st.tex == t) flush_batch();
    switch (p) {
    case GL_TEXTURE_MIN_FILTER: t->min_filter = (int)v; break;
    case GL_TEXTURE_MAG_FILTER: t->mag_filter = (int)v; break;
    case GL_TEXTURE_WRAP_S:     t->wrap_s = (int)v; break;
    case GL_TEXTURE_WRAP_T:     t->wrap_t = (int)v; break;
    }
}
void glTexParameteri(GLenum target, GLenum p, GLint v) { glTexParameterf(target, p, (GLfloat)v); }

// ------------------------------------------------------------------ batching
static void make_state(struct pgl_state *st)
{
    memset(st, 0, sizeof *st);
    struct pgl_tex *t = gs.texture_2d ? (bound_tex < MAX_TEX ? texs[bound_tex] : 0) : 0;
    if (t && t->levels == 0) t = 0;
    st->tex = t;
    st->variant = !t ? PGL_V_COLOR : (gs.alpha_test ? PGL_V_TEX_ATEST : PGL_V_TEX);
    st->blend = (uint8_t)gs.blend;
    st->blend_src = (uint16_t)gs.blend_src;
    st->blend_dst = (uint16_t)gs.blend_dst;
    st->depth_test = (uint8_t)gs.depth_test;
    st->depth_write = (uint8_t)(gs.depth_test && gs.depth_mask);
    st->depth_func = (uint16_t)gs.depth_func;
    st->cull = gs.cull_face ? (uint8_t)(gs.cull_mode == GL_FRONT ? 1 : gs.cull_mode == GL_BACK ? 2 : 3) : 0;
    st->color_mask = (uint8_t)gs.color_mask;
    st->depth_n = gs.depth_n;
    st->depth_f = gs.depth_f;
    st->vp_x = gs.vp[0]; st->vp_y = gs.vp[1]; st->vp_w = gs.vp[2]; st->vp_h = gs.vp[3];
}

static void flush_batch(void)
{
    if (batch_n) {
        pglb_draw(&batch_st, batch_first, batch_n);
        pgl_stats.draws++;
        pgl_stats.verts += (unsigned)batch_n;
    }
    batch_n = 0;
    batch_first = 0;
}

static void open_frame(void)
{
    if (!frame_open) {
        pglb_begin_frame();
        frame_open = 1;
    }
}

// ------------------------------------------------------------------ immediate mode
void glBegin(GLenum mode)
{
    open_frame();
    prim = mode;
    imm_n = 0;
    if (mvp_dirty) {
        mat_mul(mvp, pr[pr_top], mv[mv_top]);
        mvp_dirty = 0;
    }
}

// Set by a back-end that wants Vulkan clip space (y down, z in [0, w]).
int pgl_clip_vk;

static void emit(float x, float y, float z)
{
    if (prim == 0xFFFF) return;
    if (imm_n == imm_cap) {
        int nc = imm_cap ? imm_cap * 2 : 256;
        struct pgl_vtx *n = realloc(imm, (size_t)nc * sizeof *n);
        if (!n) return;
        imm = n;
        imm_cap = nc;
    }
    struct pgl_vtx *v = &imm[imm_n++];
    const float *m = mvp;
    v->x = m[0] * x + m[4] * y + m[8] * z + m[12];
    v->y = m[1] * x + m[5] * y + m[9] * z + m[13];
    v->z = m[2] * x + m[6] * y + m[10] * z + m[14];
    v->w = m[3] * x + m[7] * y + m[11] * z + m[15];
    if (pgl_clip_vk) {
        v->y = -v->y;
        v->z = 0.5f * (v->z + v->w);
    }
    v->s = cur_tc[0];
    v->t = cur_tc[1];
    if (gs.texture_2d && gs.env_mode == GL_REPLACE) {
        v->r = v->g = v->b = v->a = 1;
    } else {
        v->r = cur_col[0]; v->g = cur_col[1]; v->b = cur_col[2]; v->a = cur_col[3];
    }
}

void glVertex2f(GLfloat x, GLfloat y) { emit(x, y, 0); }
void glVertex3f(GLfloat x, GLfloat y, GLfloat z) { emit(x, y, z); }
void glVertex3fv(const GLfloat *v) { emit(v[0], v[1], v[2]); }
void glTexCoord2f(GLfloat s, GLfloat t) { cur_tc[0] = s; cur_tc[1] = t; }
void glTexCoord2fv(const GLfloat *v) { cur_tc[0] = v[0]; cur_tc[1] = v[1]; }
void glColor3f(GLfloat r, GLfloat g, GLfloat b) { cur_col[0] = r; cur_col[1] = g; cur_col[2] = b; cur_col[3] = 1; }
void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { cur_col[0] = r; cur_col[1] = g; cur_col[2] = b; cur_col[3] = a; }
void glColor4fv(const GLfloat *v) { glColor4f(v[0], v[1], v[2], v[3]); }
void glColor3ubv(const GLubyte *v) { glColor4f(v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f, 1); }
void glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) { glColor4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f); }
void glColor4ubv(const GLubyte *v) { glColor4ub(v[0], v[1], v[2], v[3]); }

static int ntris(GLenum mode, int n)
{
    switch (mode) {
    case GL_TRIANGLES: return n / 3;
    case GL_TRIANGLE_STRIP: case GL_TRIANGLE_FAN: case GL_POLYGON: return n >= 3 ? n - 2 : 0;
    case GL_QUADS: return (n / 4) * 2;
    case GL_QUAD_STRIP: return n >= 4 ? ((n - 2) / 2) * 2 : 0;
    }
    return 0;
}

void glEnd(void)
{
    GLenum mode = prim;
    prim = 0xFFFF;
    int nt = ntris(mode, imm_n);
    if (nt <= 0) return;

    struct pgl_state st;
    make_state(&st);
    if (batch_n && memcmp(&st, &batch_st, sizeof st)) {
        flush_batch();
        pgl_stats.flushes_state++;
    }
    struct pgl_vtx *o = pglb_alloc(nt * 3);
    if (!o) {                               // frame vertex memory exhausted
        pgl_stats.dropped++;
        return;
    }
    if (!batch_n) {
        batch_st = st;
        batch_first = o;
    } else if (o != batch_first + batch_n) {   // not contiguous (new chunk)
        struct pgl_state keep = batch_st;
        flush_batch();
        batch_st = keep;
        batch_first = o;
    }
    const struct pgl_vtx *v = imm;
    int k = 0;
    switch (mode) {
    case GL_TRIANGLES:
        memcpy(o, v, (size_t)nt * 3 * sizeof *o);
        k = nt * 3;
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i < nt; i++) {
            if (i & 1) { o[k++] = v[i + 1]; o[k++] = v[i]; o[k++] = v[i + 2]; }
            else       { o[k++] = v[i];     o[k++] = v[i + 1]; o[k++] = v[i + 2]; }
        }
        break;
    case GL_TRIANGLE_FAN: case GL_POLYGON:
        for (int i = 0; i < nt; i++) { o[k++] = v[0]; o[k++] = v[i + 1]; o[k++] = v[i + 2]; }
        break;
    case GL_QUADS:
        for (int q = 0; q + 3 < imm_n; q += 4) {
            o[k++] = v[q]; o[k++] = v[q + 1]; o[k++] = v[q + 2];
            o[k++] = v[q]; o[k++] = v[q + 2]; o[k++] = v[q + 3];
        }
        break;
    case GL_QUAD_STRIP:
        for (int q = 0; q + 3 < imm_n; q += 2) {
            o[k++] = v[q]; o[k++] = v[q + 1]; o[k++] = v[q + 3];
            o[k++] = v[q]; o[k++] = v[q + 3]; o[k++] = v[q + 2];
        }
        break;
    }
    batch_n += k;
}

// ------------------------------------------------------------------ frame
void glClear(GLbitfield mask)
{
    open_frame();
    flush_batch();
    pglb_clear(mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT), gs.clear_color, gs.clear_depth);
}

void glFlush(void) { }
void glFinish(void) { flush_batch(); pglb_finish(); }

void pgl_swap(void)
{
    open_frame();
    flush_batch();
    pglb_end_frame();
    frame_open = 0;
    pgl_stats.frames++;
}

void pgl_shutdown(void)
{
    batch_n = 0;
    frame_open = 0;
    for (unsigned id = 0; id < MAX_TEX; id++)
        if (texs[id]) { GLuint i = id; glDeleteTextures(1, &i); }
    pglb_shutdown();
    free(imm);
    imm = 0;
    imm_cap = imm_n = 0;
    batch_first = 0;
}

int pgl_width(void) { return fb_w; }
int pgl_height(void) { return fb_h; }

void pgl_init(int width, int height)
{
    fb_w = width;
    fb_h = height;
    mat_ident(mv[0]);
    mat_ident(pr[0]);
    gs.blend_src = GL_ONE; gs.blend_dst = GL_ZERO;
    gs.depth_func = GL_LESS;
    gs.depth_mask = 1;
    gs.color_mask = 15;
    gs.cull_mode = GL_BACK;
    gs.env_mode = GL_MODULATE;
    gs.alpha_func = GL_ALWAYS;
    gs.depth_n = 0; gs.depth_f = 1;
    gs.vp[2] = width; gs.vp[3] = height;
    gs.clear_depth = 1;
    pglb_init(width, height);
}
