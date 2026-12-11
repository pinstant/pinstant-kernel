#ifndef DRAW_H
#define DRAW_H

// Colors are 0x00RRGGBB (32bpp, BGR pixel order -> byte0=blue).
void drawPixel(int x, int y, unsigned int color);
void fillRect(int x, int y, int w, int h, unsigned int color);
void drawRectOutline(int x, int y, int w, int h, unsigned int color);
void drawFilledCircle(int cx, int cy, int r, unsigned int color);
void drawRing(int cx, int cy, int r, unsigned int color);
void fillRoundRect(int x, int y, int w, int h, int r, unsigned int color);
int  insideRoundRect(int px, int py, int rx, int ry, int rw, int rh, int r);
// Fill a polygon given as (x,y) pairs in a 0..100 box, scaled by `scale`
// and offset by (ox,oy). Even-odd scanline fill (handles concave shapes).
void fillPoly100(const int *pts, int n, int ox, int oy, int scale, unsigned int color);
unsigned int mixColor(unsigned int bg, unsigned int color, int a);
void fillGradDiag(int x, int y, int w, int h, unsigned int c0, unsigned int c1);
void drawLine(int x0, int y0, int x1, int y1, unsigned int color);
void drawTriangle(int x0, int y0, int x1, int y1, int x2, int y2, unsigned int color);
void drawRoundRectOutline(int x, int y, int w, int h, int r, unsigned int color);
void drawChar(unsigned char ch, int x, int y, unsigned int color, int zoom);
void drawString(const char *s, int x, int y, unsigned int color, int zoom);
int  textWidth(const char *s, int zoom);
// Anti-aliased OpenSans (proportional). (x,y) = top-left of an 8*zoom box.
void drawCharAA(unsigned char ch, int x, int y, unsigned int color, int zoom);
void drawStringAA(const char *s, int x, int y, unsigned int color, int zoom);
int  textWidthAA(const char *s, int zoom);
void clearScreen(unsigned int color);

#endif
