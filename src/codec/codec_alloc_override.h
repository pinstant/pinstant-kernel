// Preserve host CRT declarations, then route codec-owned allocations through
// size headers. No upstream decoder sources need changes.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdlib.h>
#include "../kernel/codec_state.h"
#define malloc pin_codec_alloc
#define calloc pin_codec_calloc
#define realloc pin_codec_realloc
#define free pin_codec_free
