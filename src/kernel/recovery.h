// recovery.h - the kernel's recovery screen (PLATFORM_PLAN.md 3a "No
// dashboard in the OS image"). The OS image carries no dashboard: when the
// boot flow (sysboot.c, agent E) can't start one, it shows this screen, which
// says why, shows the automatic download/install of the latest dashboard from
// the default store, offers the previous installed version, and shows the
// remote-tools pairing code + IP so a PC can still reach the console.
//
// The boot flow owns the logic (when to show it, the download, the install,
// what "previous" is); this module only draws the state it is given and turns
// keys into actions. Kernel-drawn on the CPU framebuffer, design-system look.
// GPL-2.0-or-later (this project). Agent D.
#ifndef RECOVERY_H
#define RECOVERY_H

#include <stdint.h>

enum recovery_reason {
    RECOVERY_NO_DASHBOARD,     // nothing installed under system/shells/
    RECOVERY_CHECKSUM,         // the installed dashboard failed its sha256 check
    RECOVERY_CRASHED,          // it stopped 3 times in a row
    RECOVERY_START_FAILED,     // it couldn't start (GPU init, bad ELF, ...)
    RECOVERY_NO_DRIVE,         // no system drive (USB key PINSTANTSYS)
    RECOVERY_USER,             // Esc held at boot
};

enum recovery_dl {
    RECOVERY_DL_IDLE,          // nothing running: status/status_sub say why (or a default)
    RECOVERY_DL_OFFLINE,       // waiting for the network
    RECOVERY_DL_CHECKING,      // asking the store for the latest version
    RECOVERY_DL_DOWNLOADING,   // permille / bytes / total valid
    RECOVERY_DL_INSTALLING,    // verifying + unpacking (permille valid)
    RECOVERY_DL_DONE,          // installed: the flow restarts the dashboard
    RECOVERY_DL_FAILED,        // error[] says why; Retry is offered
};

typedef struct {
    int reason;                // RECOVERY_*
    char detail[96];           // optional: what failed, e.g. "org.pinstant.dashboard 1.4.2"
    int dl;                    // RECOVERY_DL_*
    int permille;              // 0..1000 (DOWNLOADING, INSTALLING)
    uint64_t bytes, total;     // DOWNLOADING (total 0 = unknown)
    char version[24];          // version being installed ("" = unknown yet)
    char store[48];            // store name, e.g. "pinstant"
    char error[96];            // DL_FAILED
    char previous[24];         // previous installed version; "" = none (button hidden)
    char status[96];           // DL_IDLE: status line + sub line ("" = default text)
    char status_sub[160];
    int offer_install;         // DL_IDLE: show "Reinstall dashboard" (RECOVERY_ACT_RETRY)
    int builtin;               // show "Open the built-in dashboard" (while the image has one)
    int offer_wifi;            // show "Set up Wi-Fi" (offered while offline)
    char previous_os[40];      // os/previous version; "" = none (button hidden)
} recovery_state_t;

enum recovery_action {
    RECOVERY_ACT_NONE,
    RECOVERY_ACT_RETRY,        // retry the download (offered when DL_FAILED)
    RECOVERY_ACT_PREVIOUS,     // start state.previous
    RECOVERY_ACT_RESTART,      // restart the console
    RECOVERY_ACT_BUILTIN,      // leave recovery for the in-kernel dashboard
    RECOVERY_ACT_WIFI,         // open the mini-dash at its Wi-Fi page (agent G's sysui)
    RECOVERY_ACT_PREVIOUS_OS,  // start the previous system (os/previous, via tryboot)
    RECOVERY_ACT_DEVMODE,      // (agent C) developer mode on/off (shown while recovery_devmode_set is set)
};

// One frame: reads keys (kbd_poll() bits; acts on the press edge), draws the
// whole screen into the current back buffer (call between fb_begin_frame()
// and fb_present()) and returns the button activated this frame, if any.
// t = ms since the screen appeared (drives the fade-in).
int recovery_frame(long t, unsigned int keys, const recovery_state_t *st);

// recovery_run() (declared in sysboot.h, agent E's boot flow)
// is implemented in recovery.c: it maps the SYSREC_* reason onto this
// screen, installs the latest dashboard automatically once online
// (sysboot_install_latest), and handles "Try previous version"
// (sysboot_use_version), Restart and the built-in dashboard.

#endif
