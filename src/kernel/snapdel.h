// snapdel.h - a quit game's suspend snapshot is removed in the background.
// GPL-2.0-or-later.
//
// Quitting a game whose snapshot is on the card used to delete the snapshot
// (hundreds of MB) before the dashboard came back. Now suspend_delete()
// renames the game's folder SUSPEND_DIR/<key> to a tombstone,
// SUSPEND_DIR/.deleting-<key>-<n>, which is one directory-entry write. From
// that moment nothing can see or resume it, and the game's next suspend
// writes a fresh SUSPEND_DIR/<key>. The tombstone's files are removed a small
// step at a time by core 0's chore loop (the frame path without one), and
// tombstones left by a power cut are swept the same way after the card
// mounts. docs/suspend-design.md 4.3.
#ifndef SNAPDEL_H
#define SNAPDEL_H

#include <stdint.h>

#define SNAPDEL_PREFIX ".deleting-"

// Rename the snapshot folder SUSPEND_DIR/<key> to a fresh tombstone and
// queue its removal. 0 = renamed, 1 = there was no folder, -1 = the
// rename failed (the caller deletes it the old way).
int snapdel_retire(const char *key);

// 1 if a SUSPEND_DIR entry name is a tombstone (listings skip these).
int snapdel_is_tombstone(const char *name);

// Bytes still held by the tombstone SUSPEND_DIR/<name>: space that is being
// freed, which the space budget counts as free.
uint64_t snapdel_bytes(const char *name);

// One small step of the removal: core 0's chore loop (smp.c).
void snapdel_chore(void);
// The frame path (abi pump): steps only when no chore loop runs.
void snapdel_frame(void);

// Host tests: one step now, ignoring the pacing. 1 = did work, 0 = idle.
int snapdel_step(void);
int snapdel_pending(void);

#endif
