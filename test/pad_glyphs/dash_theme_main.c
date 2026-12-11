// dash_theme_main.c - runs the dashboard's own host preview (dashboard
// test/ui_host/ui_host.c, built with -Dmain=ui_host_main) with a theme.json
// behind its settings store, so its hint bar can be captured in the light
// theme too. Nothing of the dashboard is changed. Used by preview.py.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern int (*ui_store_read)(const char *name, char *buf, int cap);
int ui_host_main(int argc, char **argv);
static int theme_read(const char *name, char *buf, int cap)
{
    const char *mode = getenv("PAD_GLYPHS_THEME");
    if (strcmp(name, "theme.json") || !mode) return -1;
    return snprintf(buf, (size_t)cap, "{\"mode\": \"%s\"}", mode);
}
int main(int argc, char **argv)
{
    ui_store_read = theme_read;
    return ui_host_main(argc, argv);
}
