# PS101 Wi-Fi and Pinstant dev tools

## Connect for a development session

Start Home on the card and plug the PS101 into a trusted PC. Close any
other program using the serial port. From `kernel/ps101` run the following
with Python 3 and pyserial installed, replacing the network name.

```powershell
python -B wireless.py "Your network"
```

Enter the passphrase at the hidden prompt. Use a visible 2.4 GHz network
with WPA2-Personal, CCMP, optional management frame protection and DHCP.
The PC and handheld need to be able to reach each other locally. The tool
prints the address and verifies the console identity and authenticated
status. It saves a session token by console ID in the SDK's pinctl settings,
leaving other consoles and the default host alone. USB can now be unplugged.
From the same directory, substitute the current address for the example.

```powershell
$ip = "192.168.0.10"
$ctl = "../../sdk/tools/pinctl/pinctl.py"
python $ctl --host $ip status
python $ctl --host $ip perf --json
python $ctl --host $ip shot home.png
python $ctl --host $ip pad a --hold 250
python $ctl --host $ip release
```

Use `pad lb --down`, then `pad rb`, then `release` to return from the game.
Held remote buttons expire after 30 seconds. The physical pad stays active.
**Select** at Home shows the network and address. **B** closes the panel.
Highlight **Disconnect** and press **A** to disconnect. The USB equivalent is `python wireless.py --disconnect`.
After a restart or disconnect, pair again. If pairing is interrupted after
DHCP, disconnect before retrying. Use the explicit host address. There is
no mDNS, network installer, Store transport or remote shell on this build.

Only use trusted LANs. Like the SDK client, the server uses plain HTTP on
port 7800. It accepts local subnet connections, exposes hello without a
token and requires a bearer token for control, status and screen capture.
The PC derives a WPA2 key locally and sends it over USB with fresh entropy
and a hash of a random session token. Neither the passphrase nor the key
is saved to the card. Never share a USB trace or capture of this traffic.

## Connect without a PC

Open **Settings > Network** or press **Select** at Home. The shared
dashboard uses the WFI1 interface to display up to 32 visible networks
by signal strength. Scanning takes a few seconds. The PS101 skips hidden
and non-ASCII names and keeps the strongest entry for each name.

Use **Up / Down** to highlight a WPA2-Personal network and **A** to open
the keyboard. **X** rescans from the list and **B** returns to Home.
On the keyboard use **A** to type, **X** to shift, **Y** for space,
**B** to delete, **L1 / R1** to move the cursor, **Start** to submit or
**Select** to cancel. Enter 8 to 63 printable ASCII characters.

A local join is session-only. It leaves developer access disabled.
Disconnect first to switch networks or pair with the PC.

## Hardware path

1. Read the LK-selected MSDC0 eMMC with CMD17. The sector range is
   restricted to the stock system partition at 0x05000000–0x64ffffff.
   The reader handles the observed ext4 layout with 4 KiB blocks, 256-byte
   inodes and inline extents. Unexpected formats fail closed.
2. Stage the two ROM patches, WLAN firmware and clock configuration
   from the system firmware directory at 0x82000000–0x821fffff. Validate
   expected sizes and CRC32 against this console. No firmware is
   distributed in the package.
3. Reserve 0x82400000–0x824fffff for shared EMI. Check the shared-clock
   configuration and idle supply registers, power CONNSYS and verify
   0x6592 through MMIO and BTIF. Negotiate full STP framing with CRC16,
   enable DLM and load the patches in header order.
4. Run the board's calibration command. This firmware returned a
   630-byte WMT event. Enable function 3 and check the host interface
   at 0x180f0000. Transfer the four firmware sections in up to 2048-byte
   chunks with per-packet acknowledgement. Start at the first section's
   destination. WCIR changed from 0x00106592 to 0x00306592.
5. Query NIC capability, request a passive scan and process management
   frames through the matching scan completion event. Check rail and
   power restoration in the probe logs.

6. For a provisioned session, select the strongest exact SSID with a
   compatible RSN element. Request the channel and associate through HIF.
   Run the shared WPA state machine and install pairwise and group keys.
7. Keep CONNSYS powered while linked. Pump Ethernet RX, lwIP timeouts,
   DHCP and the remote API from the dashboard and game input loop.
   Disconnect tears down the interface and restores the power state.

The hardware-specific bring-up code uses polling. An additional board or
firmware version needs its own power and firmware checks.

## Bench reproduction

Use U01 in recovery on a trusted USB host. Run from kernel/ps101.

```powershell
wsl.exe -d Ubuntu --exec bash handheld/probe.sh -DWIFI_TEST -DCONN_TEST -DWMT_PATCH_TEST -DWLAN_TEST
if ($LASTEXITCODE -eq 0) { python send.py out/profile.pin --run }
```

Check WIFI READY, SCAN DONE, WLAN OFF and RETURN. The final VCN18,
VCN33, power and EMI values on the bench were 0, 0x1c, 0x112 and 0.

For an isolated association test, build the trusted station probe immediately
before running it. It powers down after the handshake and returns to U01.

```powershell
wsl.exe -d Ubuntu --exec env PROBE_MAIN=handheld/station-probe.c bash handheld/probe.sh -Ihandheld ../src/kernel/wifi_crypto.c
if ($LASTEXITCODE -eq 0) { python -B wireless.py "Your network" --probe }
```

Run `python -B test-wireless.py` for offline framing and provisioning tests.
On the bench the PS101 received a DHCP lease, answered 50 consecutive
pings and rejected unauthenticated status requests. A paired PC captured
Home, launched the game with A, read back a 640×480 frame, moved the
player and returned to Home with the shoulder buttons.

Reference material includes MediaTek's [MT6592 connectivity power sequence](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/drivers/misc/mediatek/connectivity/conn_soc/common/mt6592/mtk_wcn_consys_hw.c),
[WMT protocol](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/drivers/misc/mediatek/connectivity/conn_soc/common/core/wmt_ic_soc.c)
and [WLAN command definitions](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/drivers/misc/mediatek/connectivity/conn_soc/drv_wlan/mt_wifi/wlan/include/nic_cmd_event.h).
