// devmode.h - developer mode: the remote tools (pinctl, /view, pairing, input,
// deploy, logs) and, in libpinsys, the store's dev channel. Stored as
// "enabled" in system/remote.json (remote.c); this file holds the decision
// rules, kept free of FatFs/lwIP so test/devmode_host can check every path
// that could lock a developer out of a console.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef DEVMODE_H
#define DEVMODE_H

// remote.json "version" written since developer mode exists. Files with an
// older version (or none) predate it: a console that already has paired PCs
// is being used for development, so it migrates to developer mode ON (else
// every agent would lose pinctl); one without paired PCs keeps its setting.
#define DEVMODE_JSON_VERSION 2

// What remote.c read from system/remote.json.
struct devmode_file {
    int present;          // the file exists and parsed as JSON
    int version;          // its "version" (0 when missing)
    int enabled;          // its "enabled" (0 when missing or not a bool)
    int n_tokens;         // paired PCs listed in it
};

// The stored choice after migration (0/1). *save = 1 when the file should be
// rewritten now (migration done, so it isn't decided again).
int devmode_choice(const struct devmode_file *f, int *save);

// What the console does: on when chosen, or forced by the recovery key file
// (system/devmode on the system drive) or a REMOTE_FORCE kernel. Forced on
// can't be switched off from Settings; the choice is still stored.
int devmode_effective(int choice, int keyfile, int force_build);

// Path of the override, relative to the system drive root.
#define DEVMODE_KEYFILE "system/devmode"

#endif
