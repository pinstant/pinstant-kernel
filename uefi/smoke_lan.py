#!/usr/bin/env python3
"""Authenticated hot update and rollback tests on a disposable virtual boot disk."""
import contextlib
import hashlib
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'sdk/tools/pinctl'))
import pc64

PORT = int(os.getenv("TEST_PORT", "27802"))
ADDR = ("127.0.0.1", PORT)


@contextlib.contextmanager
def boot(disk, monitor=None):
    forward = ",".join(f"hostfwd={proto}:127.0.0.1:{PORT}-:7801" for proto in ("udp", "tcp"))
    data = ["-L", os.environ["QEMU_DATA_DIR"]] if "QEMU_DATA_DIR" in os.environ else []
    rom = os.getenv("IPXE_ROM", "/usr/lib/ipxe/qemu/efi-e1000.rom")
    args = ["qemu-system-x86_64", *data, "-machine", "q35", "-m", "768M",
            "-accel", "tcg", "-cpu", "max", "-bios", os.getenv("OVMF", "/usr/share/ovmf/OVMF.fd"),
            "-netdev", "user,id=nic,"+forward, "-device", "e1000,netdev=nic,romfile="+rom,
            "-display", "none", "-vga", "std", "-device", "qemu-xhci", "-device", "usb-kbd",
            "-drive", f"if=none,format=raw,file={disk},id=usb", "-device", "usb-storage,drive=usb,bootindex=1",
            "-no-reboot"]
    if monitor is not None and monitor is not True:
        args += ["-monitor", f"unix:{monitor},server,nowait"]
    if monitor is True:
        args.extend(["-monitor", "stdio"])
    vm = subprocess.Popen(args, stdin=subprocess.PIPE if monitor is True else None,
                          stdout=subprocess.DEVNULL if monitor is True else None)
    try:
        yield vm
    finally:
        vm.terminate()
        try:
            vm.wait(timeout=4)
        except subprocess.TimeoutExpired:
            vm.kill()
            vm.wait()


def reject_bad_uploads(key):
    for why in ("wrong MAC", "wrong digest", "wrong image", "interrupted"):
        with socket.create_connection(ADDR, 5) as s:
            nonce = pc64.exact(s, 112)[8:40]
            data = bytes(5000)
            want = hashlib.sha256(data).digest() if why != "wrong digest" else bytes(32)
            head = struct.pack("<II32s", pc64.TRIAL, len(data), want)
            s.sendall(head + (bytes(32) if why == "wrong MAC" else pc64.digest(key, nonce+head)))
            if why == "wrong MAC":
                try:
                    assert s.recv(64) == b""
                except ConnectionResetError:
                    pass
            else:
                assert pc64.exact(s, 64).startswith(b"READY")
                s.sendall(data[:500] if why == "interrupted" else data)
                if why != "interrupted":
                    expected = b"BAD_DIGEST" if why == "wrong digest" else b"BAD_IMAGE"
                    assert pc64.exact(s, 64).startswith(expected)
        time.sleep(.15)
        assert not pc64.exchange(ADDR, key)["trial"]
        print("PASS rejected", why, flush=True)


def make_disk(folder):
    disk = folder / "usb.img"
    with ZipFile(ROOT / "native/Pinstant-PC64-USB.zip") as archive:
        archive.extractall(folder)
    key = os.urandom(32)
    (folder / "EFI/PINSTANT/LAN.KEY").write_bytes(key)
    with disk.open("xb") as f:
        f.truncate(160 << 20)
    subprocess.run(["mformat", "-i", disk, "-F", "::"], check=True)
    subprocess.run(["mcopy", "-s", "-i", disk, folder/"EFI", "::/"], check=True)
    original = (folder / "EFI/PINSTANT/BASE.EFI").read_bytes()
    return disk, key, original


def check(folder):
    disk, key, original = make_disk(folder)
    initial = hashlib.sha256(original).digest()
    # An overlay byte after the final PE section distinguishes the two test images.
    image = original + b"LAN trial"
    target = hashlib.sha256(image).digest()
    with boot(disk):
        pc64.wait_for(ADDR, key, False, initial)
        assert pc64.discover(key, PORT, ADDR[0]) == ADDR[0]
        print("PASS DHCP, paired discovery and status", flush=True)
        reject_bad_uploads(key)
        pc64.exchange(ADDR, key, pc64.TRIAL, image)
        pc64.wait_for(ADDR, key, True, target)
        pc64.exchange(ADDR, key, pc64.REVERT, expected=target)
        pc64.wait_for(ADDR, key, False, initial)
        print("PASS hot trial and live revert", flush=True)
        pc64.exchange(ADDR, key, pc64.TRIAL, image)
        pc64.wait_for(ADDR, key, True, target)
        pc64.exchange(ADDR, key, pc64.CONFIRM, expected=target)
        assert pc64.wait_for(ADDR, key, False, target)["generation"] == 1
        print("PASS confirmed to first slot", flush=True)
    with boot(disk):
        assert pc64.wait_for(ADDR, key, False, target)["generation"] == 1
        print("PASS cold boot", flush=True)
        pc64.exchange(ADDR, key, pc64.TRIAL, original)
        pc64.wait_for(ADDR, key, True, initial)
        pc64.exchange(ADDR, key, pc64.CONFIRM, expected=initial)
        assert pc64.wait_for(ADDR, key, False, initial)["generation"] == 2
        print("PASS confirmed to second slot", flush=True)
    broken = folder / "bad.pin"
    broken.write_bytes(bytes(512))
    subprocess.run(["mcopy", "-o", "-i", disk, broken, "::/EFI/PINSTANT/B.PIN"], check=True)
    with boot(disk):
        assert pc64.wait_for(ADDR, key, False, target)["generation"] == 1
        print("PASS damaged newest slot falls back", flush=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pc64-lan-") as td:
        check(Path(td))
