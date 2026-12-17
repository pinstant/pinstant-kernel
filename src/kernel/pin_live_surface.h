/* pin_live_surface.h - optional shell-only game texture source. GPL-2.0-or-later. */
#ifndef PIN_LIVE_SURFACE_H
#define PIN_LIVE_SURFACE_H
#include <stdint.h>
#define PIN_LIVE_SURFACE_ABI UINT32_C(0x32534c50) /* PLS2 */
struct pin_live_surface_api {
    uint32_t abi_major, abi_minor, size, reserved;
    /* Shell main thread only. Resolve the running game's RGB layers,
     * including letterboxing and excluding system UI. Success replaces
     * PLV1 placement. 0 writes a new frame, 1 leaves the target untouched
     * (reuse the previous texture), negative results are PIN_E_* errors.
     * Initialize *serial to zero. Never pass a producer's buffer handle. */
    /* Write level zero of a shell-owned V3D RGBA8 UIF texture. Offset
     * is in bytes from the BO start, aligned to 4096. All writes finish
     * before return. Target 32..960 by 8..540. Radius is in destination
     * pixels, at most half the shorter side. Reset serial on layout or
     * radius changes. Negative results never advance the serial. */
    int (*resolve_uif)(uint32_t handle, uint32_t offset, uint32_t w, uint32_t h,
                       uint32_t radius, uint64_t *serial);
};
#endif
