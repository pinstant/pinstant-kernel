#pragma once
#include "board.h"
#include "draw.h"
#include "fb.h"
#include "logo.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
int storage_init(void);
int library_scan(void);
const char *library_name(int index);
#ifdef PIN_PROFILE_UEFI
const char *library_title(int index);
#endif
const void *library_open(int index,unsigned *size);
void library_close(void);
int nes_test(void);
void play(int index);
unsigned debounce(void);
void release(unsigned mask);
void present(void);
void desktop(void);
void menu(void);
void draw_home(int focus);
#define BG 0x0e0c13
#define INK 0xfcf9fc
#define MUTED 0xbcb6c7
#define PINK 0xf885ac
#define PANEL 0x211e2b
void label(int cx,int y,const char *s,unsigned color,int large);
struct pin_app_info;
int module_scan(void);
int module_find(const char *id);
int module_info(int index,struct pin_app_info *a);
int module_launch(int index);
int gb_play(int index,unsigned limit);
const char *library_format(int i);
const char *library_label(int i);
int atari_play(int index,unsigned limit);
int cartridge_play(int index,unsigned limit);
