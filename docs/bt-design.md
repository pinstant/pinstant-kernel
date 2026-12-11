# Bluetooth input: design

Status: design, 2026-12-05, by 🟫G. Nothing is built yet.

## Goal

Bluetooth gamepads, keyboards and mice on the Pi 400's CYW43456 (the same chip
as Wi-Fi). They feed the existing input paths:
- pads go to `gamepad.c`;
- keyboards go to the merged keyboard report;
- mice go to `vinput_hw_mouse`, the same path USB mice use.

Test devices, in this order:
1. DualShock 4.
2. GameSir T4n Lite in Bluetooth mode. It presents as a Switch Pro controller, 057e:2009, still to be checked.
3. Generic HID keyboards and mice.

The Logitech K400 is a USB device (Unifying receiver), not Bluetooth.

**Licensing.** Our own GPL-2.0 host stack, written from the Bluetooth Core
specification, the HID profile and BlueZ as a behavioural reference. No
NimBLE, Zephyr or BTstack code (see `docs/licence-audit.md`).

**Speed.** Wi-Fi throughput and frame time must not change. Bluetooth work
runs from the existing net/background tick. HCI receive is done by DMA, so the
CPU never spins on the UART. Both are measured before and after.

## Layers

```
bt_uart.c    PL011 UART0 (GPIO 30-33, ALT3, RTS/CTS), DMA receive ring, H4 framing
bt_chip.c    BT_ON, HCI reset, .hcd download, baud switch, BD_ADDR, coexistence
bt_hci.c     commands/events, flow control (ACL credits), connection table
bt_l2cap.c   signalling, channels for SDP (1), HID control (0x11) and interrupt (0x13)
bt_sdp.c     minimal server (our HID host record is not needed) + client (read a device's HID descriptor)
bt_sm.c      Classic pairing: SSP "just works" + passkey display; link keys
bt_hid.c     HID host: connect / accept, reports -> hidrep.c / gamepad.c
bt_pads.c    DS4 (0x11 reports), Switch Pro (handshake, 0x30 mode), Xbox One S
bt_store.c   sys:/system/config/bt.json (paired devices, link keys), like wifi_store.c
sysui_bt.c   Settings > Bluetooth, mini-dash entry
```

`bt_host/` (HCI and everything above it) has no kernel includes. It talks to
the transport and the input sinks through function-pointer tables, like
`vinput.c`'s `struct vin_sink`. So it is host-testable, and it can later move
into a separate service program.

## Transport

- UART0 (PL011) is routed to GPIO 30–33 in ALT3: TX, RX, CTS, RTS. The
  console log stays on the mini UART (GPIO 14/15).
- The link starts at 115200 baud and switches to 3 Mbaud after the firmware
  download (vendor command 0xFC18). At 3 Mbaud the PL011's 32-byte FIFO fills
  in about 0.1 ms, so receive goes through a **cyclic DMA ring** (4 KiB,
  DREQ = UART0 RX). Audio already uses DMA channel 4; Bluetooth takes a
  free channel.
- The tick reads the DMA write position and parses the H4 packets (event 0x04,
  ACL 0x02) up to it. Hardware RTS/CTS flow control means an overrun only
  stalls the chip, which never loses data.
- Transmit is small (commands and HID output reports), written straight into
  the TX FIFO, with a backlog queue.

## Chip bring-up

1. Use the mailbox SET_GPIO_STATE to drive BT_ON (expander line 0, GPIO 128)
   low for 10 ms, then high, then wait 100 ms. WL_ON (129) is left alone.
2. HCI_Reset at 115200 baud.
3. Vendor command 0xFC2E (download minidriver), then 50 ms.
4. The `.hcd` file is a sequence of HCI commands, mostly 0xFC4C (write RAM).
   Send them one by one, each waiting for its Command Complete. Finish with
   0xFC4E (launch), wait 250 ms, then reset again.
5. 0xFC18 sets 3 Mbaud. Switch the PL011 too, then HCI_Reset to check.
6. 0xFC01 writes BD_ADDR = Ethernet MAC + 2 (decided).
7. Read the local version, set the event mask, Write_Scan_Enable (page scan
   only while pairing or reconnecting), Write_Simple_Pairing_Mode = 1,
   and set the class of device to "console".

Firmware: `sys:/system/firmware/bt/BCM4345C5.hcd`, with its licence file
alongside, shipped through the system-drive store like the Wi-Fi firmware.
If it is missing, Bluetooth reports "firmware missing" and the rest of the
system carries on.

**Coexistence.** Wi-Fi and Bluetooth share one antenna. The chip arbitrates
between them in hardware once both firmwares are loaded. We check the Wi-Fi
link rate and loss with a pad connected and idle, then with it streaming,
using the existing `wifi: link rx` statistics.

## Classic HID

1. **Pairing.** The user starts a scan in Settings › Bluetooth. Inquiry runs
   for 10 s, listing devices by name and class (gamepad, keyboard, mouse).
   Pick one, then: Create_Connection, Authentication_Requested, then SSP.
   - IO capability "display only": pads and mice use just works. Keyboards
     show a passkey, displayed on screen, which the user types on the keyboard.
   - The link key and its type are stored in `bt.json` and **never logged**.
2. **HID.** Open L2CAP PSM 0x11 (control) and 0x13 (interrupt). The SDP
   client reads the HID descriptor list (attribute 0x0206). Then:
   - a pad kind is chosen from VID/PID (SDP attribute 0x0201/0x0202, or
     the Device ID record);
   - otherwise hidrep.c looks for a keyboard (boot keyboard first) or a mouse.
3. **Reconnect.** Paired pads page us when they are switched on. Page scan
   stays enabled while any device is paired, and the incoming connection is
   accepted if its link key is known. Keyboards and mice also reconnect this way.

### Pads

- **DS4:** the input report starts as 0x01 (basic). A GET_REPORT feature
  0x02 switches it to the full 0x11 report. Output 0x11 sets the
  light bar and rumble. Buttons and sticks map like the USB DS4 in gamepad.c.
- **Switch Pro / GameSir T4n Lite:** the pad starts in 0x3F simple mode.
  Subcommands go out as output report 0x01:
  - 0x03 with 0x30 selects full report mode;
  - 0x30 sets the player lights;
  - 0x48 turns vibration on.

  Reports 0x30 then arrive at 60–120 Hz. Sticks are 12-bit and use the
  calibration from SPI flash, read with subcommand 0x10. Face buttons are
  in Nintendo positions, so A is on the right; gamepad.c already maps the
  USB Switch Pro. Subcommand replies (0x21) are tracked with a timeout,
  because clones answer slowly or not at all.
- **Xbox One S (BT):** plain HID with a report descriptor; goes through
  gamepad.c's generic HID path.

## Bluetooth Low Energy HID (`bt_le.c`, 2026-12-11)

For LE-only keyboards and remotes (first device: the M3 air-mouse QWERTY
remote), and LE pads.

- **Scan.** Every Devices scan also runs an active LE scan for about 11 s.
  An advertiser that lists the HID service (0x1812), or advertises directed
  at us, becomes a row. Its scan response brings the name. Its class of
  device is made up from the appearance: 0x03C1 keyboard, 0x03C2 mouse,
  0x03C3/0x03C4 pad, anything else keyboard + pointer.
- **Connect.** We are the central. LE Create Connection goes to the
  selected address. A pending background connection is cancelled first,
  and the scan stops.
- **Pairing.** LE legacy, "just works": NoInputNoOutput, bonding, no MITM
  and no Secure Connections. c1/s1 use our own AES-128 (`bt_aes.c`). We
  ask for the device's encryption and identity keys. The LTK, EDIV and Rand
  go into `bt.json` (`"le": 1 + address type`, `"ediv"`, `"rand"`; the
  LTK goes in `"key"`), and they are never logged.
- **Reconnect.** Bonded LE devices go into the controller's accept list,
  with a standing LE Create Connection (filter policy 1). A remote that
  wakes and advertises is connected and encrypted with its stored LTK. If
  that fails, the remote is paired again.
- **HOGP.** After encryption the GATT client runs these steps:
  1. find the primary services and pick the HID one;
  2. find its characteristics, then its descriptors;
  3. read the report map (Read, then Read Blob);
  4. read each Report characteristic's Report Reference;
  5. write 0x0001 to the CCCD of each input report.

  Notifications are then passed up as `A1 <report id> data`, the same frame
  a Classic interrupt channel carries, so `bt_hid` and `hidkeys` decode them
  unchanged. ATT MTU stays 23. Our own GATT server is empty: MTU exchange
  is answered, every other request is refused.
- **LE signalling.** Connection parameter updates are accepted (LE
  Connection Update follows); anything else is refused.

Host tests: `test/bt_host/test_bt_le.c` covers the AES, c1 and s1 vectors,
a scripted M3-like pairing with discovery and notifications, and a bonded
reconnect through the accept list.

## Storage: `bt.json`

```json
{"version":1,"enabled":true,
 "devices":[{"addr":"aa:bb:cc:dd:ee:ff","name":"Wireless Controller","kind":"ds4",
             "key":"<32 hex>","key_type":4,"last":1733400000}]}
```

This file follows wifi_store.c's rules:
- a backup copy is kept, and identical saves are skipped;
- the key field is never printed;
- Forget deletes the device, and Off powers the chip down (BT_ON low).

## UI

**Settings › Bluetooth** has:
- an on/off switch;
- the paired devices, each showing connected or battery state;
- "Pair a device" (scan list, passkey prompt);
- Forget, through the Menu button, like the Wi-Fi page.

The mini-dash shows connected controllers and their battery.

## Stages

| Stage | Contents | Test |
|---|---|---|
| 1 | bt_uart + bt_chip: firmware, 3 Mbaud, BD_ADDR, version read | host: H4 framing, .hcd parser; Pi: version + address in the log |
| 2 | HCI, L2CAP, SDP, SSP, HID host; bt.json | host: L2CAP/SDP/SSP state machines on recorded traces; Pi: DS4 pairs and reconnects |
| 3 | DS4, then Switch Pro (T4n Lite), then generic HID keyboard / mouse | Pi: buttons, sticks, rumble |
| 4 | Settings › Bluetooth, mini-dash | sysui screenshots |
| later | BLE, HOGP (Xbox Series pads, BLE keyboards) | |

## Measurements to take

For each case, record frame time (p50 and p99) and Wi-Fi throughput:
- Bluetooth off;
- chip on but idle;
- one pad streaming at its full report rate.

The Bluetooth tick budget is under 20 µs per call with nothing to do.
