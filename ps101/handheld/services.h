#pragma once
#include <stdint.h>
#define ENGINE_BASE 0x8a000000u
#define ENGINE_LIMIT (4u<<20)
struct pgl_state;
struct pgl_vtx;
struct pgl_tex;
struct mali_ops {
    int (*begin)(void);
    void (*clear)(unsigned,unsigned,float);
    void (*tri)(const struct pgl_state *,const struct pgl_vtx *,const float *);
    void (*invalidate)(struct pgl_tex *);
    const uint32_t *(*submit)(void);
};
extern const struct mali_ops *mali;
struct ps101_services {
    unsigned version;
    double (*time)(void);
    void (*yield)(void);
    unsigned (*input)(void);
    void (*present)(const uint32_t *,int,int);
    void (*log)(const char *);
    void (*error)(const char *);
    void (*player)(void (*)(const char *));
    void *pak;
    unsigned pak_size;
    int emu;
    const struct mali_ops *gpu;
    /* Service version 3. Stereo S16 streams, counts in frames. */
    int (*stream_open)(unsigned rate);
    int (*stream_write)(const int16_t *,unsigned frames);
    int (*stream_queued)(void);
    void (*stream_close)(void);
};
