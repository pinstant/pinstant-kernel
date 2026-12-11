/* Slot-aware ELF image/stack/heap planning. GPL-2.0-or-later. */
#ifndef LOADER_LAYOUT_H
#define LOADER_LAYOUT_H
#include <stdint.h>
#define LOADER_ENTRY_STACK (256ULL * 1024)
#define LOADER_MIN_HEAP_LARGE (64ULL * 1024 * 1024)
#define LOADER_MIN_HEAP_SMALL (1ULL * 1024 * 1024)

static inline int loader_layout(uint64_t slot_bytes, uint64_t image_hi,
                                uint64_t *image_bytes, uint64_t *heap_offset)
{
    if (!image_hi || image_hi > UINT64_MAX - 0xffff) return -1;
    uint64_t image = (image_hi + 0xffff) & ~0xffffULL;
    uint64_t minimum = slot_bytes <= LOADER_MIN_HEAP_LARGE ? LOADER_MIN_HEAP_SMALL : LOADER_MIN_HEAP_LARGE;
    if (slot_bytes < LOADER_ENTRY_STACK + minimum || image > slot_bytes - LOADER_ENTRY_STACK - minimum) return -1;
    *image_bytes = image;
    *heap_offset = image + LOADER_ENTRY_STACK;
    return 0;
}
#endif
