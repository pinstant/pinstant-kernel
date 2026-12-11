// appmgr.h - storage management for Settings > Storage (PIN ABI rc7, the
// "apps.manage" calls storage_device, app_usage, app_uninstall, app_move,
// app_clear_saves, job_status). Owner: agent E. GPL-2.0-or-later (this project).
//
// Nothing here blocks a frame:
//   * sizes (app_usage) are counted in the background, a little per frame,
//     and cached until the card, the app list or the app changes;
//   * uninstall and clear-saves first rename the folders into a trash folder
//     (/pinstant/trash/ on the card, 1:/system/trash/ on the system key), so
//     the app is gone from the list at once and a power cut leaves only
//     trash; the trash is then deleted a little per frame (uninstall: as a job
//     with progress in job_status; leftovers: quietly, whenever idle).
// The pin_abi.h structs are filled directly; abi.c only checks permissions.
#ifndef APPMGR_H
#define APPMGR_H

#include <stdint.h>
#include "pin_abi.h"

int appmgr_device(uint32_t i, struct pin_storage_device *out);   // 0 ok, PIN_E_NOENT past the end
int appmgr_usage(const char *id, struct pin_app_usage *out);     // 0 ok, PIN_E_AGAIN (counting), PIN_E_NOENT
int appmgr_uninstall(const char *id, uint32_t flags);            // job; 0 started, PIN_E_BUSY/NOENT/IO
int appmgr_move(const char *id, uint32_t device);                // PIN_E_INVAL: no other device takes apps yet
int appmgr_clear_saves(const char *id);                          // 0 ok (deleted in the background), PIN_E_BUSY
int appmgr_job(struct pin_job_status *out);                      // 0
void appmgr_forget(const char *id);                              // its sizes changed (suspend deleted, ...)

// Once per frame (any program). Returns 1 when a job finished this frame
// (*result = 0 or PIN_E_*) so the caller can send PIN_EV_JOB_DONE.
int appmgr_frame(int *result);

// Provided by the kernel (abi.c / loader), or by the host test:
int appmgr_app_in_use(const char *id);         // 1: running, or suspended in RAM or on the card
int games_engine_users(const char *engine_id, char *title, int tsz);   // games.c: installed games run by it

#endif
