#include "draw.h"
#include "fb.h"
#include "../font/font.h"
#include "../font/font2.h"

void drawPixel(int x, int y, unsigned int color)
{
    if ((unsigned int)x >= width || (unsigned int)y >= height) return;
    *(unsigned int *)(fb + (y * pitch) + (x * 4)) = color;
}

// Clip once, then fill whole rows (was a bounds-checked drawPixel call per
// pixel - the single biggest cost in the dashboard).
void fillRect(int x, int y, int w, int h, unsigned int color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)width)  w = (int)width - x;
    if (y + h > (int)height) h = (int)height - y;
    if (w <= 0 || h <= 0) return;
    unsigned char *p = fb + (unsigned long)y * pitch + (unsigned long)x * 4;
    for (int j = 0; j < h; j++, p += pitch) {
        unsigned int *row = (unsigned int *)p;
        for (int i = 0; i < w; i++) row[i] = color;
    }
}

void drawRectOutline(int x, int y, int w, int h, unsigned int color)
{
    fillRect(x, y, w, 1, color);
    fillRect(x, y + h - 1, w, 1, color);
    fillRect(x, y, 1, h, color);
    fillRect(x + w - 1, y, 1, h, color);
}

// Small integer sqrt (Newton's method). n >= 0.
static int isqrt(int n)
{
    if (n <= 0) return 0;
    int x = n, y = (n + 1) >> 1;
    while (y < x) { x = y; y = (x + n / x) >> 1; }
    return x;
}

void drawFilledCircle(int cx, int cy, int r, unsigned int color)
{
    int r2 = r * r;
    for (int j = -r; j <= r; j++) {
        int half = isqrt(r2 - j * j);
        fillRect(cx - half, cy + j, half * 2 + 1, 1, color);
    }
}

void drawRing(int cx, int cy, int r, unsigned int color)
{
    int x = r, y = 0;
    while (x >= y) {
        drawPixel(cx + x, cy + y, color); drawPixel(cx + y, cy + x, color);
        drawPixel(cx - y, cy + x, color); drawPixel(cx - x, cy + y, color);
        drawPixel(cx - x, cy - y, color); drawPixel(cx - y, cy - x, color);
        drawPixel(cx + y, cy - x, color); drawPixel(cx + x, cy - y, color);
        y++;
        if (y * y > r * r - x * x) x--;
    }
}

// Blend `color` over `bg` with alpha in 0..1000 (0 = bg, 1000 = color).
// (a is rescaled to 0..256 so the blend is two multiplies and shifts, not
// three divides; R and B share one 32-bit multiply, weights sum to 256.)
static inline unsigned int mix256(unsigned int bg, unsigned int color, unsigned int a)
{
    unsigned int na = 256 - a;
    unsigned int rb = ((color & 0xFF00FF) * a + (bg & 0xFF00FF) * na) >> 8;
    unsigned int g  = ((color & 0x00FF00) * a + (bg & 0x00FF00) * na) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

unsigned int mixColor(unsigned int bg, unsigned int color, int a)
{
    if (a <= 0) return bg;
    if (a >= 1000) return color;
    return mix256(bg, color, ((unsigned int)a * 262 + 512) >> 10);   // *0.256
}

// Rounded rectangle: center + top/bottom strips + four quarter-circle corners.
void fillRoundRect(int x, int y, int w, int h, int r, unsigned int color)
{
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    fillRect(x + r, y, w - 2 * r, h, color);                 // center column
    fillRect(x, y + r, r, h - 2 * r, color);                 // left strip
    fillRect(x + w - r, y + r, r, h - 2 * r, color);         // right strip
    drawFilledCircle(x + r, y + r, r, color);                // corners
    drawFilledCircle(x + w - r, y + r, r, color);
    drawFilledCircle(x + r, y + h - r, r, color);
    drawFilledCircle(x + w - r, y + h - r, r, color);
}

// 1 if pixel (px,py) is inside the rounded rect (rx,ry,rw,rh,r), else 0.
// Same corner geometry as fillRoundRect (dx*dx+dy*dy <= r*r per corner).
int insideRoundRect(int px, int py, int rx, int ry, int rw, int rh, int r)
{
    if (px < rx || py < ry || px >= rx + rw || py >= ry + rh) return 0;
    if (r * 2 > rw) r = rw / 2;
    if (r * 2 > rh) r = rh / 2;
    int dx, dy;
    if (px < rx + r && py < ry + r)                    { dx = rx + r - px;         dy = ry + r - py; }
    else if (px >= rx + rw - r && py < ry + r)         { dx = px - (rx + rw - r);  dy = ry + r - py; }
    else if (px < rx + r && py >= ry + rh - r)         { dx = rx + r - px;         dy = py - (ry + rh - r); }
    else if (px >= rx + rw - r && py >= ry + rh - r)   { dx = px - (rx + rw - r);  dy = py - (ry + rh - r); }
    else return 1;
    return dx * dx + dy * dy <= r * r;
}

// Even-odd scanline fill of a polygon given as (x,y) pairs in a 0..100 box,
// scaled by `scale` and offset by (ox,oy). Handles concave shapes (the bolt).
void fillPoly100(const int *pts, int n, int ox, int oy, int scale, unsigned int color)
{
    int xs[64], ys[64];
    int miny = 1000, maxy = -1;
    for (int i = 0; i < n; i++) {
        xs[i] = ox + (pts[2 * i] * scale) / 100;
        ys[i] = oy + (pts[2 * i + 1] * scale) / 100;
        if (ys[i] < miny) miny = ys[i];
        if (ys[i] > maxy) maxy = ys[i];
    }
    for (int y = miny; y <= maxy; y++) {
        int xint[64];
        int cnt = 0;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            int y0 = ys[i], y1 = ys[j];
            if (y0 == y1) continue;                          // horizontal edge
            int top = y0 < y1 ? y0 : y1;
            int bot = y0 < y1 ? y1 : y0;
            if (y < top || (y == bot)) continue;             // half-open [top,bot)
            if (y > bot) continue;
            int x = xs[i] + (y - y0) * (xs[j] - xs[i]) / (y1 - y0);
            xint[cnt++] = x;
        }
        for (int i = 0; i + 1 < cnt; i += 2) {                // sort pairs
            for (int j = i + 1; j < cnt; j++)
                if (xint[j] < xint[i]) { int t = xint[i]; xint[i] = xint[j]; xint[j] = t; }
        }
        for (int i = 0; i + 1 < cnt; i += 2)
            fillRect(xint[i], y, xint[i + 1] - xint[i] + 1, 1, color);
    }
}

// Diagonal gradient across a rect (c0 top-left -> c1 bottom-right).
void fillGradDiag(int x, int y, int w, int h, unsigned int c0, unsigned int c1)
{
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int a = (w == h) ? i : (i + j) * w / (w + h);  // 0..w along the diag
            drawPixel(x + i, y + j, mixColor(c0, c1, a * 1000 / w));
        }
}

void drawLine(int x0, int y0, int x1, int y1, unsigned int color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        drawPixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

// Filled triangle via scanline (Bresenham edges).
void drawTriangle(int x0, int y0, int x1, int y1, int x2, int y2, unsigned int color)
{
    int minx = x0, maxx = x0, miny = y0, maxy = y0;
    if (x1 < minx) minx = x1; if (x1 > maxx) maxx = x1;
    if (x2 < minx) minx = x2; if (x2 > maxx) maxx = x2;
    if (y1 < miny) miny = y1; if (y1 > maxy) maxy = y1;
    if (y2 < miny) miny = y2; if (y2 > maxy) maxy = y2;
    for (int y = miny; y <= maxy; y++) {
        int xs[3]; int cnt = 0;
        // edge (x0,y0)-(x1,y1)
        if (y0 != y1 && (y >= (y0<y1?y0:y1)) && (y <= (y0<y1?y1:y0)))
            xs[cnt++] = x0 + (y - y0) * (x1 - x0) / (y1 - y0);
        // edge (x1,y1)-(x2,y2)
        if (y1 != y2 && (y >= (y1<y2?y1:y2)) && (y <= (y1<y2?y2:y1)))
            xs[cnt++] = x1 + (y - y1) * (x2 - x1) / (y2 - y1);
        // edge (x2,y2)-(x0,y0)
        if (y2 != y0 && (y >= (y2<y0?y2:y0)) && (y <= (y2<y0?y0:y2)))
            xs[cnt++] = x2 + (y - y2) * (x0 - x2) / (y0 - y2);
        if (cnt >= 2) {
            int lo = xs[0], hi = xs[0];
            for (int i = 1; i < cnt; i++) { if (xs[i] < lo) lo = xs[i]; if (xs[i] > hi) hi = xs[i]; }
            fillRect(lo, y, hi - lo + 1, 1, color);
        }
    }
}

// Rounded-rect outline (1px), using the same corner geometry as fillRoundRect.
void drawRoundRectOutline(int x, int y, int w, int h, int r, unsigned int color)
{
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    int x0 = x + r, x1 = x + w - r, y0 = y + r, y1 = y + h - r;
    drawLine(x0, y, x1, y, color);          // top
    drawLine(x0, y + h - 1, x1, y + h - 1, color); // bottom
    drawLine(x, y0, x, y1, color);          // left
    drawLine(x + w - 1, y0, x + w - 1, y1, color);  // right
    // corners: quarter arcs via Bresenham
    int cx, cy, xx, yy, d;
    cx = x0; cy = y + r;                    // top-left
    xx = r - 1; yy = 0; d = 3 - 2 * r;
    while (xx >= yy) { drawPixel(cx - xx, cy - yy, color); yy++; if (d < 0) d += 2*yy+1; else { d += 2*(yy-xx)+1; xx--; } }
    cx = x1; cy = y + r;                    // top-right
    xx = r - 1; yy = 0; d = 3 - 2 * r;
    while (xx >= yy) { drawPixel(cx + xx, cy - yy, color); yy++; if (d < 0) d += 2*yy+1; else { d += 2*(yy-xx)+1; xx--; } }
    cx = x0; cy = y1;                       // bottom-left
    xx = r - 1; yy = 0; d = 3 - 2 * r;
    while (xx >= yy) { drawPixel(cx - xx, cy + yy, color); yy++; if (d < 0) d += 2*yy+1; else { d += 2*(yy-xx)+1; xx--; } }
    cx = x1; cy = y1;                       // bottom-right
    xx = r - 1; yy = 0; d = 3 - 2 * r;
    while (xx >= yy) { drawPixel(cx + xx, cy + yy, color); yy++; if (d < 0) d += 2*yy+1; else { d += 2*(yy-xx)+1; xx--; } }
}

void drawChar(unsigned char ch, int x, int y, unsigned int color, int zoom)
{
    // Font is indexed by the full char value (0..223); bit 0 = leftmost column.
    int idx = ch;
    if (idx < 0 || idx > 223) return;
    for (int row = 0; row < 8; row++) {
        unsigned char bits = font[idx][row];
        for (int col = 0; col < 8; col++) {
            if (bits & (1 << col))
                fillRect(x + col * zoom, y + row * zoom, zoom, zoom, color);
        }
    }
}

void drawString(const char *s, int x, int y, unsigned int color, int zoom)
{
    while (*s) {
        drawChar((unsigned char)*s, x, y, color, zoom);
        x += 8 * zoom;
        s++;
    }
}

int textWidth(const char *s, int zoom)
{
    int n = 0;
    while (s[n]) n++;
    return n * 8 * zoom;
}

// --- anti-aliased OpenSans (font2) ---
// (x,y) is the top-left of a box 8*zoom px tall; the glyph baseline sits
// FONT2_ASCENT/FONT2_BASE_H of the way down it. Widths are proportional.

static int font2_adv(int adv, int zoom)
{
    return (int)((long)adv * 8 * zoom / FONT2_BASE_H);
}

void drawCharAA(unsigned char ch, int x, int y, unsigned int color, int zoom)
{
    int idx = ch;
    if (idx < FONT2_FIRST || idx > FONT2_LAST) return;
    const font2_glyph_t *g = &font2_glyphs[idx - FONT2_FIRST];
    if (g->w == 0) return;
    int gh = 8 * zoom;                              // scaled box height
    int gw = (int)((long)g->w * gh / FONT2_BASE_H); // scaled ink width
    if (gw <= 0) return;
    // Nearest-neighbour scale of the base glyph into a gw x gh box, blending
    // every screen pixel (no gaps even when gh < FONT2_BASE_H). Clipped per
    // glyph, 16.16 stepping and a 0..256 alpha instead of per-pixel divides.
    int x0 = x < 0 ? -x : 0, x1 = x + gw > (int)width ? (int)width - x : gw;
    int y0 = y < 0 ? -y : 0, y1 = y + gh > (int)height ? (int)height - y : gh;
    unsigned int step = ((unsigned int)g->w << 16) / (unsigned int)gw;
    for (int yy = y0; yy < y1; yy++) {
        int br = (yy * FONT2_BASE_H) / gh;
        if (br >= FONT2_BASE_H) br = FONT2_BASE_H - 1;
        const unsigned char *src = &g->px[br * g->w];
        unsigned int *row = (unsigned int *)(fb + (unsigned long)(y + yy) * pitch) + x;
        unsigned int fx = (unsigned int)x0 * step;
        for (int xx = x0; xx < x1; xx++, fx += step) {
            unsigned int v = src[fx >> 16];
            if (!v) continue;
            row[xx] = v == 255 ? color : mix256(row[xx], color, v + (v >> 7));
        }
    }
}

void drawStringAA(const char *s, int x, int y, unsigned int color, int zoom)
{
    while (*s) {
        drawCharAA((unsigned char)*s, x, y, color, zoom);
        int idx = (unsigned char)*s;
        if (idx >= FONT2_FIRST && idx <= FONT2_LAST)
            x += font2_adv(font2_glyphs[idx - FONT2_FIRST].adv, zoom);
        s++;
    }
}

int textWidthAA(const char *s, int zoom)
{
    int w = 0;
    while (*s) {
        int idx = (unsigned char)*s;
        if (idx >= FONT2_FIRST && idx <= FONT2_LAST)
            w += font2_adv(font2_glyphs[idx - FONT2_FIRST].adv, zoom);
        s++;
    }
    return w;
}

void clearScreen(unsigned int color)
{
    // Write whole rows as words for speed.
    int wordsPerRow = pitch / 4;
    for (int y = 0; y < (int)height; y++) {
        unsigned int *row = (unsigned int *)(fb + y * pitch);
        for (int i = 0; i < wordsPerRow; i++) row[i] = color;
    }
}
