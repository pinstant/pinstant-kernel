/* Regression: 32 MiB resident/micro slots previously required 64 MiB heap. */
#include <assert.h>
#include <stdio.h>
#include "loader_layout.h"
#define MIB (1024ULL * 1024)
int main(void)
{
    uint64_t image, heap;
    // The actual DLNA image is about 1 MiB. Both UI and resident slots need
    // to admit it and leave the remainder to the app's allocator.
    assert(!loader_layout(32 * MIB, 1069216, &image, &heap));
    assert(image == 17 * 65536 && heap == image + LOADER_ENTRY_STACK);
    assert(32 * MIB - heap > 30 * MIB);
    // A slot must retain a usable heap even if the ELF fits by itself.
    assert(loader_layout(32 * MIB, 31 * MIB, &image, &heap) < 0);
    assert(!loader_layout(32 * MIB, 30 * MIB, &image, &heap));
    // Exact Ruffle v4 layout: image end just under 10 MiB, entry stack
    // crosses the 2 MiB AF block boundary. Clearing only image bytes leaves
    // the first context-switch stack access in an untouched block.
    assert(!loader_layout(1024 * MIB, 10398464, &image, &heap));
    assert(image < 10 * MIB && heap > 10 * MIB);
    assert((image - 1) / (2 * MIB) != (heap - 1) / (2 * MIB));
    assert(heap - image == LOADER_ENTRY_STACK);
    // Full-size game and shell slots keep their original 64 MiB reserve.
    assert(!loader_layout(1024 * MIB, 959 * MIB, &image, &heap));
    assert(loader_layout(1024 * MIB, 960 * MIB, &image, &heap) < 0);
    assert(loader_layout(1, 1, &image, &heap) < 0);
    assert(loader_layout(32 * MIB, 0, &image, &heap) < 0);
    assert(loader_layout(UINT64_MAX, UINT64_MAX, &image, &heap) < 0);
    puts("loader slot layout: passed");
    return 0;
}
