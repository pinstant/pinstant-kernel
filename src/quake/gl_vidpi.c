/*
gl_vidpi.c - GLQuake video driver for the bare-metal Pi 400: "pgl" (our GL
1.1 subset on the V3D GPU) instead of a window system. Structure follows id
Software's gl_vidlinux.c (GPL-2.0, Copyright (C) 1996-1997 Id Software, Inc.).

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#include "quakedef.h"
#include "pi_platform.h"
#include "../pgl/pgl_backend.h"

#define WARP_WIDTH  320
#define WARP_HEIGHT 200

unsigned short d_8to16table[256];
unsigned       d_8to24table[256];
unsigned char  d_15to8table[65536];

cvar_t vid_mode = {"vid_mode", "0", false};
cvar_t gl_ztrick = {"gl_ztrick", "0"};

int texture_mode = GL_LINEAR;
int texture_extension_number = 1;
float gldepthmin, gldepthmax;

const char *gl_vendor;
const char *gl_renderer;
const char *gl_version;
const char *gl_extensions;

qboolean is8bit = false;
qboolean gl_mtexable = false;
qboolean isPermedia = false;
static int scr_width, scr_height;
static float vid_gamma = 1.0;

void D_BeginDirectRect(int x, int y, byte *pbitmap, int width, int height) { }
void D_EndDirectRect(int x, int y, int width, int height) { }
void VID_HandlePause(qboolean pause) { }
void VID_Shutdown(void) { }
void VID_ShiftPalette(unsigned char *p) { }
qboolean VID_Is8bit(void) { return false; }
void VID_Init8bitPalette(void) { }

void VID_SetPalette(unsigned char *palette)
{
	byte *pal = palette;
	unsigned r, g, b, v;
	int i;
	unsigned *table = d_8to24table;

	for (i = 0; i < 256; i++) {
		r = pal[0];
		g = pal[1];
		b = pal[2];
		pal += 3;
		v = (255u << 24) + (r << 0) + (g << 8) + (b << 16);
		*table++ = v;
	}
	d_8to24table[255] &= 0xffffff;	// 255 is transparent

	// d_15to8table: only used by the 8-bit palette texture path (off here),
	// so skip id's 8M-step nearest-colour search.
}

void GL_Init(void)
{
	gl_vendor = (const char *)glGetString(GL_VENDOR);
	Con_Printf("GL_VENDOR: %s\n", gl_vendor);
	gl_renderer = (const char *)glGetString(GL_RENDERER);
	Con_Printf("GL_RENDERER: %s\n", gl_renderer);
	gl_version = (const char *)glGetString(GL_VERSION);
	Con_Printf("GL_VERSION: %s\n", gl_version);
	gl_extensions = (const char *)glGetString(GL_EXTENSIONS);

	glClearColor(1, 0, 0, 0);
	glCullFace(GL_FRONT);
	glEnable(GL_TEXTURE_2D);

	glEnable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.666);

	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glShadeModel(GL_FLAT);

	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}

void GL_BeginRendering(int *x, int *y, int *width, int *height)
{
	*x = *y = 0;
	*width = scr_width;
	*height = scr_height;
}

void GL_EndRendering(void)
{
	pgl_swap();
}

static void Check_Gamma(unsigned char *pal)
{
	float f, inf;
	unsigned char palette[768];
	int i;

	if ((i = COM_CheckParm("-gamma")) == 0)
		vid_gamma = 0.7;
	else
		vid_gamma = Q_atof(com_argv[i + 1]);

	for (i = 0; i < 768; i++) {
		f = pow((pal[i] + 1) / 256.0, vid_gamma);
		inf = f * 255 + 0.5;
		if (inf < 0)
			inf = 0;
		if (inf > 255)
			inf = 255;
		palette[i] = inf;
	}
	memcpy(pal, palette, sizeof(palette));
}

void VID_Init(unsigned char *palette)
{
	int i;
	int width = 1280, height = 720;

	Cvar_RegisterVariable(&vid_mode);
	Cvar_RegisterVariable(&gl_ztrick);

	vid.maxwarpwidth = WARP_WIDTH;
	vid.maxwarpheight = WARP_HEIGHT;
	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong(*((int *)vid.colormap + 2048));

	plat_render_size(&width, &height);
	if ((i = COM_CheckParm("-width")) != 0)
		width = atoi(com_argv[i + 1]);
	if ((i = COM_CheckParm("-height")) != 0)
		height = atoi(com_argv[i + 1]);

	if ((i = COM_CheckParm("-conwidth")) != 0)
		vid.conwidth = Q_atoi(com_argv[i + 1]);
	else
		vid.conwidth = 640;
	vid.conwidth &= 0xfff8;
	if (vid.conwidth < 320)
		vid.conwidth = 320;
	vid.conheight = vid.conwidth * height / width;
	if ((i = COM_CheckParm("-conheight")) != 0)
		vid.conheight = Q_atoi(com_argv[i + 1]);
	if (vid.conheight < 200)
		vid.conheight = 200;

	scr_width = width;
	scr_height = height;
	pgl_init(width, height);

	if (vid.conheight > height)
		vid.conheight = height;
	if (vid.conwidth > width)
		vid.conwidth = width;
	vid.width = vid.conwidth;
	vid.height = vid.conheight;
	vid.aspect = ((float)vid.height / (float)vid.width) * (320.0 / 240.0);
	vid.numpages = 2;

	GL_Init();

	Check_Gamma(palette);
	VID_SetPalette(palette);

	Con_SafePrintf("Video mode %dx%d initialized.\n", width, height);
	vid.recalc_refdef = 1;
}
