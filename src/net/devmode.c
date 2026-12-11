// devmode.c - developer mode decision rules (see devmode.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "devmode.h"

int devmode_choice(const struct devmode_file *f, int *save)
{
    if (save) *save = 0;
    if (!f || !f->present) return 0;                    // a new console: off
    if (f->version >= DEVMODE_JSON_VERSION) return f->enabled != 0;
    if (save) *save = 1;                                // migrate once, then the file decides
    return f->enabled || f->n_tokens > 0;
}

int devmode_effective(int choice, int keyfile, int force_build)
{
    return choice || keyfile || force_build;
}
