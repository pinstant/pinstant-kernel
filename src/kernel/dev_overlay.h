// dev_overlay.h - the developer-build version tag (dev_overlay.c).
// GPL-2.0-or-later.
#ifndef DEV_OVERLAY_H
#define DEV_OVERLAY_H
// The line to show bottom-right over everything; "" or NULL = none (a store
// build). sysupdate.c sets it at boot from the developer-build markers.
void dev_overlay_set(const char *text);
// hvs.c build(): every display-list build (places the plane; paints once).
void dev_overlay_prepare(void);
#endif
