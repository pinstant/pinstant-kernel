// sysupdate.h - installing system packages from the default store onto the
// system drive (PLATFORM_PLAN.md 3a, "Core image" v1.9d). Implements
// sysboot_install_latest() (sysboot.h) for the recovery screen.
// Always built. GPL-2.0-or-later (this project).
#ifndef SYSUPDATE_H
#define SYSUPDATE_H

#include <stddef.h>
#include <stdint.h>

#define SYSUPDATE_DEFAULT_STORE "https://pinstant.ezmuze.co.uk"   // = PINSYS_DEFAULT_STORE_URL (SDK)
#define SYSUPDATE_CHANNEL       "dev"

// The default store's base URL ("http://host[:port]", no trailing slash):
// the "url" of entry 0 of 1:/system/stores.json; the built-in default when
// the file is missing, unreadable or entry 0 has no usable http:// URL.
// Returns 1 if it came from stores.json, 0 for the built-in default.
int sysupdate_store_url(char *out, size_t n);

// Unpack + verify a downloaded shell package (.tar.zst) into tmpdir (which
// is created / emptied first): no absolute paths, no "..", every file
// except manifest.json matches the manifest's size + sha256, every listed
// file is present, the manifest is a shell called want_id with an integer
// version (*version) and its entry is listed. tick(pct 0..100) is called
// every 64 KB of input. 0 ok; < 0 = PIN_E_*, why says what.
// Boot updates (user, §3a). sysupdate_frame(): per frame once the dashboard
// runs - checks the default store in the background, downloads a newer
// dashboard / OS into system/tmp/update/ (installed at the next boot).
void sysupdate_frame(void);
// At boot, before the dashboard is picked: install what is waiting. Returns
// bit 0 = a dashboard version was installed (*id_out / *v_out: start it on
// trial), bit 1 = an OS is staged in os/next (tryboot into it). An OS
// package's certs/cacert.pem is installed as system/certs/cacert.pem then,
// if it is newer than the one there (agent C).
int  sysupdate_apply_pending(char *id_out, size_t idn, long *v_out);
// An OS update's trial (sysupdate.c "an OS update's trial"). Every ordinary
// boot, before sysupdate_apply_pending: trial_failed = the boot before was a
// tryboot of os/next that was not promoted. A store update whose trial fell
// back is parked (not downloaded or staged again until the store has a newer
// OS) and the dashboard downloaded with it is dropped. Returns 1 when a
// staged update's trial never ran: tryboot into os/next now.
int  sysupdate_os_boot(int trial_failed);
// Every boot, after the update steps: which of the running OS and dashboard
// are developer builds -> system/config/dev_builds_state.json and the
// bottom-right version tag (dev_overlay.c). tryboot: the OS runs from os/next.
void sysupdate_dev_state(int tryboot);
// 1 + the version when an OS update is parked here (the Status tab's row).
int  sysupdate_os_parked(char *ver, size_t n);
// A PC deploys its own kernel: the staged store update's trial is off.
void sysupdate_os_trial_forget(void);
// The version on trial did not start: park it (<v>.bad) so the previous one
// runs, and don't install the same package again.
void sysupdate_mark_failed(const char *id, long v);
int  sysupdate_busy(void);      // the background check is still running
int  sysupdate_migration_busy(void); /* actual transfer/write, excludes idle settle */
void sysupdate_rearm(void);     // run the check again once it is done

int sysupdate_unpack_shell(const char *pkg, const char *tmpdir, const char *want_id, long *version,
                           void (*tick)(int pct, void *ctx), void *ctx, char *why, size_t wsz);

// The "Certificate data from Mozilla as of" date of a curl root bundle
// (first bytes of cacert.pem) as YYYYMMDD; 0 if there is none.
uint32_t sysupdate_ca_date(const char *s, size_t n);

#endif
