// test_devmode.c - developer mode rules (src/net/devmode.h). The point: no
// console that is being developed on (paired PCs) loses its remote tools by
// updating, and every console has a way back in (key file, recovery).
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include "devmode.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int choice(int present, int version, int enabled, int ntok, int *save)
{
    struct devmode_file f = { present, version, enabled, ntok };
    return devmode_choice(&f, save);
}

int main(void)
{
    int save;
    // a new console (no remote.json): off, nothing written
    CHECK(choice(0, 0, 0, 0, &save) == 0 && save == 0);
    CHECK(devmode_choice(0, &save) == 0 && save == 0);
    // pre-developer-mode files (version 1 or none): paired PCs -> on, migrated once
    CHECK(choice(1, 1, 1, 3, &save) == 1 && save == 1);          // the Pi today: on, PCs paired
    CHECK(choice(1, 1, 0, 2, &save) == 1 && save == 1);          // switched off but paired: on (agents keep pinctl)
    CHECK(choice(1, 0, 0, 1, &save) == 1 && save == 1);          // no "version" member
    CHECK(choice(1, 1, 1, 0, &save) == 1 && save == 1);          // on without PCs: stays on
    CHECK(choice(1, 1, 0, 0, &save) == 0 && save == 1);          // off, nobody paired: stays off
    // after migration the file decides, both ways, and is not rewritten
    CHECK(choice(1, 2, 1, 0, &save) == 1 && save == 0);
    CHECK(choice(1, 2, 0, 4, &save) == 0 && save == 0);          // the user turned it off: tokens kept, closed
    CHECK(choice(1, 3, 1, 4, &save) == 1 && save == 0);          // a newer file
    CHECK(choice(1, 2, 0, 0, 0) == 0);                           // save may be NULL
    // effective: chosen, or forced by the key file or a REMOTE_FORCE kernel
    CHECK(devmode_effective(0, 0, 0) == 0);
    CHECK(devmode_effective(1, 0, 0) == 1);
    CHECK(devmode_effective(0, 1, 0) == 1);                      // recovery: system/devmode on the key
    CHECK(devmode_effective(0, 0, 1) == 1);                      // netboot dev kernel
    CHECK(devmode_effective(1, 1, 1) == 1);
    // the version the kernel writes is one that the rules treat as migrated
    CHECK(choice(1, DEVMODE_JSON_VERSION, 0, 5, &save) == 0 && save == 0);
    printf("devmode: %d/%d checks passed\n", checks - fails, checks);
    return fails != 0;
}
