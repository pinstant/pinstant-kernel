"""Sign and send a PS101 dashboard build directly from Home over USB."""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import time

import serial
from serial.tools.list_ports import comports
from install import boot_pair


def connect():
    devices = [p.device for p in comports() if (p.vid, p.pid) == (0x1209, 1)
               and p.serial_number in ("PS101SD1", "PS101U01")]
    if len(devices) != 1:
        raise SystemExit("Connect exactly one PS101 at Home.")
    return serial.Serial(devices[0], 115200, timeout=1, write_timeout=15)


def wait(s, prefix, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        line = s.readline().decode("ascii", "replace").strip()
        if not line:
            continue
        print(line, flush=True)
        if line.startswith(prefix):
            return line
        if line.startswith("SDU FAILED"):
            raise IOError(s.readline().decode("ascii", "replace").strip())
        if line.startswith("SDU "):
            raise IOError(line)
    raise TimeoutError("No confirmation. Check the PS101 screen before retrying.")


def query(s, request, prefix):
    s.reset_input_buffer()
    s.write(request)
    result = wait(s, prefix)
    if not re.fullmatch(prefix + "[0-9A-Fa-f]{8}", result):
        raise IOError(result)
    return int(result[-8:], 16)


def sign(old, image, install):
    data = struct.pack("<8sI4sIII", b"PS101UP1", int(install), b"UP01", 3, 0, old) + image
    if len(data) + 256 > 8 * 1024 * 1024:
        raise ValueError("Build exceeds the dashboard transfer limit")
    if os.name == "nt" and not os.environ.get("PIN_CART_KEY"):
        command = ["wsl.exe", "-d", "Ubuntu", "--exec", "sh", "-c",
                   'exec openssl dgst -sha256 -sign "$HOME/.config/pinstant/cart-signing.pem"']
    else:
        key = os.environ.get("PIN_CART_KEY", Path.home()/".config/pinstant/cart-signing.pem")
        command = ["openssl", "dgst", "-sha256", "-sign", str(key)]
    signature = subprocess.check_output(command, input=data)
    if len(signature) != 256:
        raise ValueError("Expected an RSA-2048 developer key")
    return data + signature


def send(s, old, blob):
    if query(s, b"SDU1", "SDU READY ") != old:
        raise IOError("Active starter changed")
    s.write(struct.pack("<I", len(blob)))
    wait(s, "SDU SEND")
    for i in range(0, len(blob), 4096):
        chunk = blob[i:i+4096]
        if s.write(chunk) != len(chunk):
            raise IOError("Incomplete upload")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--install", action="store_true", help="Commit, verify and restart")
    mode.add_argument("--status", action="store_true", help="Read active starter CRC only")
    args = parser.parse_args()
    with connect() as s:
        old = query(s, b"SDU?", "SDU CURRENT ")
        if args.status:
            return
        target, image = boot_pair()
        if old == target and args.install:
            print("Already installed")
            return
        print(f"Starter {old:08X} -> {target:08X}")
        send(s, old, sign(old, image, args.install))
        if not args.install:
            wait(s, f"SDU SIGNED {target:08X}", 40)
            return
        wait(s, f"SDU VERIFIED {target:08X}", 300)
        wait(s, "REBOOTING")
    deadline = time.monotonic() + 120
    while time.monotonic() < deadline:
        time.sleep(3)
        if not any(p.serial_number == "PS101SD1" for p in comports()):
            continue
        try:
            with connect() as s:
                if query(s, b"SDU?", "SDU CURRENT ") == target:
                    print("Dashboard running from the updated card")
                    return
        except (serial.SerialException, TimeoutError):
            pass
    raise TimeoutError("Could not confirm the new dashboard after reboot")


if __name__ == "__main__":
    main()
