// usbmsc.h - USB mass storage (bulk-only transport + SCSI) on the xHCI stack
// in usbhid.c. Always built.
//
// Layers:
//   usbhid.c + usbmsc_hc.inc  xHCI side: finds class 8 / subclass 6 (SCSI) /
//                             protocol 0x50 (BOT) interfaces while enumerating,
//                             configures the bulk IN/OUT endpoints, runs one
//                             bulk transfer at a time, clears halts.
//   usbmsc.c                  BOT (CBW/CSW, reset recovery) + SCSI (INQUIRY,
//                             TEST UNIT READY, REQUEST SENSE, READ CAPACITY,
//                             READ(10), WRITE(10)) + per-unit state machine,
//                             512-byte-sector block API for FatFs.
//
// Everything is polled from the main loop (usbmsc_poll once per frame);
// every wait has a timeout. GPL-2.0-or-later (this project).
#ifndef USBMSC_H
#define USBMSC_H

#include <stdint.h>

#define USBMSC_MAX 2                   // units (interfaces) handled at once

// ---- host-controller side (usbmsc_hc.inc, compiled inside usbhid.c) ----
// Unit u (0..USBMSC_MAX-1) present? *gen changes on every (re)attach.
int  usbmsc_hc_present(int u, uint32_t *gen);
// One bulk transfer. buf must be DMA memory (.dma section; non-cacheable),
// len <= 65536 and buf must not cross a 64 KB boundary. *actual = bytes
// moved. Returns 0 ok, -1 timeout, -2 stalled (halt already cleared on
// both the host and the device), -3 other error, -4 gone.
int  usbmsc_hc_bulk(int u, int in, void *buf, uint32_t len, uint32_t *actual, uint32_t timeout_ms);
// The same split in two, so a caller can wait without blocking: submit
// (0 ok, -3/-4 as above), then check: 1 = still running, otherwise the
// result as usbmsc_hc_bulk. abort gives up on a running transfer.
int  usbmsc_hc_submit(int u, int in, void *buf, uint32_t len);
int  usbmsc_hc_check(int u, uint32_t *actual);
void usbmsc_hc_abort(int u);
// BOT reset recovery: Bulk-Only Mass Storage Reset + clear both halts
// (endpoints re-initialised on the host). 0 ok.
int  usbmsc_hc_reset(int u);
// Get Max LUN (0 if the device stalls it).
int  usbmsc_hc_max_lun(int u);
uint32_t usbmsc_hc_last_cc(int u);     // xHCI completion code of the last bulk transfer (0 = timeout)
// "vvvv:pppp" etc. for logs.
void usbmsc_hc_desc(int u, char *out, int n);

// ---- block layer (usbmsc.c) ----
enum { MSC_NONE = 0, MSC_PROBING, MSC_READY, MSC_NOMEDIUM, MSC_FAILED };
void     usbmsc_poll(void);            // once per frame: bring-up of new units
int      usbmsc_state(int u);
uint64_t usbmsc_sectors(int u);        // 512-byte sectors, 0 if not ready
int      usbmsc_read(int u, uint64_t lba, uint32_t n, void *buf);         // 0 ok
int      usbmsc_write(int u, uint64_t lba, uint32_t n, const void *buf);  // 0 ok
// Write without waiting for the key (at most USBMSC_ASYNC_MAX sectors; buf
// is copied). start: 0 started, -1 not ready/busy. poll: 1 still running,
// 0 done, < 0 failed (the caller retries with usbmsc_write). Any other
// command on the unit first waits for a running write to finish.
#define USBMSC_ASYNC_MAX 128
int      usbmsc_write_start(int u, uint64_t lba, uint32_t n, const void *buf);
int      usbmsc_write_poll(int u);
int      usbmsc_write_busy(int u);
const char *usbmsc_desc(int u);        // "Vendor Product (vvvv:pppp)"
const char *usbmsc_error(int u);       // last transport error, "" if none
uint32_t usbmsc_generation(void);      // changes when any unit's state changes

#endif
