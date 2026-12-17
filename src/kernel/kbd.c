// kbd.c - logical keyboard input for the Pi 400 console.
//
// kbd_poll() ORs together two sources and returns a bitmask of the logical
// keys currently held:
//   1. Serial console (PL011 / mini-UART RX) - for QEMU / dev. Reuses the
//      UART that kernel.c's uart_init() already configured.
//   2. USB HID keyboard (usbhid.c) - the Pi 400's built-in keyboard.
//
// Host build (-DHOST): kbd_poll() just returns host_keys so a test harness or
// the Doom engine can inject keys directly. All MMIO lives in usbhid.c.

#include "kbd.h"
#include "usbhid.h"
#if USE_PADS
#include "gamepad.h"         // pads feed the same logical keys (agent F)
#endif

// Host build (-DHOST): kbd_poll returns this; the harness sets it.
unsigned int host_keys = 0;

#ifndef HOST
// kernel.c's console-UART RX helper (PL011 / mini-UART). Returns a byte 0-255
// or -1 when the RX FIFO is empty. The UART is already initialised by the time
// kbd_init() runs (main() calls uart_init() first).
extern int serial_rx_byte(void);

static unsigned int serial_keys;  // latched serial-held keys
static int          esc_state;    // 0=none, 1=saw ESC, 2=saw ESC [
static int          last_param;   // last CSI digit param (for ESC[5~ etc.)
static unsigned char hid_report[8];

// Drain the serial RX FIFO and fold each byte into serial_keys.
// Letters/space/tab/enter latch their key on; backspace clears them all.
// Arrow keys and shift/ctrl arrive as CSI escape sequences (ESC [ ...).
static void serial_poll(void) {
    int b;
    while ((b = serial_rx_byte()) >= 0) {
        if (esc_state == 1) {
            if (b == '[')      { esc_state = 2; continue; }
            if (b == 0x1B)     { serial_keys |= K_ESC; }  // ESC ESC = literal Esc
            else               { serial_keys |= K_ESC; }  // lone ESC
            esc_state = 0;
            continue;
        }
        if (esc_state == 2) {
            if (b >= '0' && b <= '9') { last_param = b - '0'; continue; }
            if (b == ';')             { continue; }
            if (b == '~') {           // ESC[<param>~  (5=shift, 6=ctrl in xterm)
                if (last_param == 5)  serial_keys |= K_STRAFE;
                else if (last_param == 6) serial_keys |= K_TURN;
                esc_state = 0;
                continue;
            }
            switch (b) {              // final byte of a CSI sequence
                case 'A': serial_keys |= K_UP;    break;
                case 'B': serial_keys |= K_DOWN;  break;
                case 'C': serial_keys |= K_RIGHT; break;
                case 'D': serial_keys |= K_LEFT;  break;
                default:  break;
            }
            esc_state = 0;
            continue;
        }
        // esc_state == 0: plain byte
        switch (b) {
            case 0x1B:      esc_state = 1; break;
            case 'w': case 'W': serial_keys |= K_UP;    break;
            case 's': case 'S': serial_keys |= K_DOWN;  break;
            case 'a': case 'A': serial_keys |= K_LEFT;  break;
            case 'd': case 'D': serial_keys |= K_RIGHT; break;
            case ' ':       serial_keys |= K_FIRE;      break;
            case 'e': case 'E': serial_keys |= K_USE;   break;
            case 0x0D:      serial_keys |= K_USE;       break;  // Enter
            case 0x09:      serial_keys |= K_MENU;      break;  // Tab
            case 0x7F: case 0x08: serial_keys = 0;      break;  // backspace clears
            default:        break;
        }
    }
}

// Map a standard 8-byte HID boot-keyboard report to logical keys.
//   report[0]    = modifier byte (bit0=LCtrl bit1=LShift bit2=LAlt
//                  bit4=RCtrl bit5=RShift bit6=RAlt)
//   report[1]    = reserved
//   report[2..7] = up to 6 pressed keys, as HID usage IDs (USB HID Usage
//                  Tables, Keyboard/Keypad page 0x07)
static unsigned int hid_map(const unsigned char *r) {
    unsigned int k = 0;
    unsigned char mod = r[0];
    if (mod & (1u << 1 | 1u << 5)) k |= K_STRAFE;   // LShift / RShift
    if (mod & (1u << 0 | 1u << 4)) k |= K_TURN;     // LCtrl  / RCtrl
    for (int i = 2; i <= 7; i++) {
        switch (r[i]) {
            case 0x1A: case 0x52: k |= K_UP;     break;  // W, Up arrow
            case 0x16: case 0x51: k |= K_DOWN;   break;  // S, Down arrow
            case 0x04: case 0x50: k |= K_LEFT;   break;  // A, Left arrow
            case 0x07: case 0x4F: k |= K_RIGHT;  break;  // D, Right arrow
            case 0x2C:            k |= K_FIRE;   break;  // Space
            case 0x08: case 0x28:
            case 0x58:            k |= K_USE;    break;  // E, Enter, keypad Enter
            case 0x2B:                                    // Tab; Ctrl+(Shift+)Tab = next / previous tab
                if (mod & 0x11) k |= (mod & 0x22) ? K_TAB_PREV : K_TAB_NEXT;
                else k |= K_MENU;
                break;
            case 0x4B:            k |= K_PAGE_UP;   break;  // Page Up
            case 0x4E:            k |= K_PAGE_DOWN; break;  // Page Down
            case 0x29:            k |= K_ESC;    break;  // Escape
            default:              break;
        }
    }
    return k;
}

// HID keyboards only send a report when something changes, so the last
// mapped state stays "held" until the next report replaces it.
static unsigned int hid_keys;
#endif

// A nested foreground may have drained the opening key's release.
void kbd_rebase_report(const unsigned char report[8])
{
#ifndef HOST
    for (int i = 0; i < 8; ++i) hid_report[i] = report[i];
    hid_keys = hid_map(hid_report);
#else
    (void)report;
#endif
}

const unsigned char *kbd_report(void)
{
#ifndef HOST
    return hid_report;
#else
    return 0;
#endif
}

unsigned kbd_held(void)
{
#ifdef HOST
    return host_keys;
#else
    return serial_keys | hid_keys;
#endif
}

// 1 if HID usage `u` is held in the latest report (e.g. 0x14 = Q).
int kbd_key_held(unsigned u) {
#ifndef HOST
    for (int i = 2; i < 8; i++) if (hid_report[i] == u) return 1;
#else
    (void)u;
#endif
    return 0;
}

void kbd_init(void) {
#ifndef HOST
    serial_keys = 0;
    esc_state   = 0;
    last_param  = 0;
    usbhid_init();
#endif
}

void kbd_poll(unsigned int *keys) {
#ifdef HOST
    *keys = host_keys;
    return;
#endif
    unsigned int k = 0;
    serial_poll();
    k |= serial_keys;
#ifndef HOST
    if (usbhid_poll(hid_report))
        hid_keys = hid_map(hid_report);
    k |= hid_keys;
#if USE_PADS
    k = gamepad_merge_keys(k);   // + pad arrows/Enter/Esc/Tab, edges kept per device
#endif
#endif
    *keys = k;
}
