// wifi_store_host.h - what src/kernel/wifi_store.c needs from the kernel,
// provided by test/wifi_store_host/test_wifi_store.c. GPL-2.0-or-later. Agent G.
#ifndef WIFI_STORE_HOST_H
#define WIFI_STORE_HOST_H
#include <stdint.h>
#include <stddef.h>
uint64_t read_cntpct(void);
uint64_t read_cntfrq(void);
void dbg_log(const char *s);
void *st_read_file(const char *path, size_t max, size_t *n);
int st_write_atomic(const char *path, const void *data, size_t n);
int f_mkdir(const char *path);
#endif
