/*
sys_pi.c - Quake system driver for the bare-metal Pi 400 (and host tests).
Based on id Software's sys_null.c (GPL-2.0, Copyright (C) 1996-1997 Id
Software, Inc.); the file layer sits on libc's RAM file system, where the
kernel registers id1/pak0.pak (loaded into RAM by the firmware).

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

#include "quakedef.h"
#include "pi_platform.h"

qboolean isDedicated = false;

#define MAX_HANDLES 32
static FILE *sys_handles[MAX_HANDLES];

static int findhandle(void)
{
	int i;
	for (i = 1; i < MAX_HANDLES; i++)
		if (!sys_handles[i])
			return i;
	Sys_Error("out of handles");
	return -1;
}

static int filelength(FILE *f)
{
	int pos = ftell(f), end;
	fseek(f, 0, SEEK_END);
	end = ftell(f);
	fseek(f, pos, SEEK_SET);
	return end;
}

int Sys_FileOpenRead(char *path, int *hndl)
{
	FILE *f;
	int i = findhandle();
	f = fopen(path, "rb");
	if (!f) {
		*hndl = -1;
		return -1;
	}
	sys_handles[i] = f;
	*hndl = i;
	return filelength(f);
}

int Sys_FileOpenWrite(char *path)
{
	FILE *f;
	int i = findhandle();
	f = fopen(path, "wb");
	if (!f)
		Sys_Error("Error opening %s", path);
	sys_handles[i] = f;
	return i;
}

void Sys_FileClose(int handle)
{
	fclose(sys_handles[handle]);
	sys_handles[handle] = NULL;
}

void Sys_FileSeek(int handle, int position) { fseek(sys_handles[handle], position, SEEK_SET); }
int  Sys_FileRead(int handle, void *dest, int count) { return (int)fread(dest, 1, count, sys_handles[handle]); }
int  Sys_FileWrite(int handle, void *data, int count) { return (int)fwrite(data, 1, count, sys_handles[handle]); }

int Sys_FileTime(char *path)
{
	FILE *f = fopen(path, "rb");
	if (f) {
		fclose(f);
		return 1;
	}
	return -1;
}

void Sys_mkdir(char *path) { (void)path; }
void Sys_MakeCodeWriteable(unsigned long startaddr, unsigned long length) { (void)startaddr; (void)length; }

void Sys_Error(char *error, ...)
{
	va_list argptr;
	static char text[1024];
	va_start(argptr, error);
	vsnprintf(text, sizeof(text), error, argptr);
	va_end(argptr);
	plat_error(text);
}

void Sys_Printf(char *fmt, ...)
{
	va_list argptr;
	static char text[2048];
	va_start(argptr, fmt);
	vsnprintf(text, sizeof(text), fmt, argptr);
	va_end(argptr);
	plat_print(text);
}

void Sys_Quit(void)
{
	Host_Shutdown();
	plat_quit();
}

double Sys_FloatTime(void) { return plat_time(); }
char *Sys_ConsoleInput(void) { return NULL; }
void Sys_Sleep(void) { }

void Sys_SendKeyEvents(void)
{
	int key, down;
	while (plat_key_event(&key, &down))
		Key_Event(key, down);
}

void Sys_HighFPPrecision(void) { }
void Sys_LowFPPrecision(void) { }

/* Quake's entry point on this platform: never returns. */
void quake_main(void)
{
	static quakeparms_t parms;
	static char cmdline[512];
	static char *argv[MAX_NUM_ARGVS];
	int argc = 0;
	char *p;
	double time, oldtime, newtime;

	/* argv: "quake" + plat_cmdline() split on spaces */
	argv[argc++] = "quake";
	strncpy(cmdline, plat_cmdline(), sizeof(cmdline) - 1);
	for (p = cmdline; *p && argc < MAX_NUM_ARGVS; ) {
		while (*p == ' ')
			*p++ = 0;
		if (!*p)
			break;
		argv[argc++] = p;
		while (*p && *p != ' ')
			p++;
	}

	parms.memsize = 96 * 1024 * 1024;
	parms.membase = malloc(parms.memsize);
	if (!parms.membase)
		plat_error("quake: no memory for the hunk");
	parms.basedir = ".";
	COM_InitArgv(argc, argv);
	parms.argc = com_argc;
	parms.argv = com_argv;

	Sys_Printf("Host_Init\n");
	Host_Init(&parms);

	oldtime = Sys_FloatTime() - 0.1;
	while (1) {
		plat_frame();
		newtime = Sys_FloatTime();
		time = newtime - oldtime;
		oldtime = newtime;
		Host_Frame(time);
	}
}
