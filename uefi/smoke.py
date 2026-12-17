#!/usr/bin/env python3
"""Boot the packaged preview in disposable OVMF. No host disks or networking."""
from pathlib import Path
from zipfile import ZipFile
import hashlib
import json
import os
import subprocess
import tempfile
import time

from PIL import Image

archive = Path(__file__).resolve().parents[2] / "native/Pinstant-PC64-USB.zip"


def test_usb(folder):
    disk = folder / "test.img"
    with ZipFile(archive) as z:
        assert z.testzip() is None
        z.extractall(folder)
    for line in (folder / "SHA256SUMS.txt").read_text().splitlines():
        expected, name = line.split()
        assert hashlib.sha256((folder / name).read_bytes()).hexdigest() == expected
    with disk.open("xb") as f:
        f.truncate(96 << 20)
    subprocess.run(["mformat", "-i", disk, "-F", "-v", "PINSTANT", "::"], check=True)
    items = [f for f in folder.iterdir() if f != disk]
    subprocess.run(["mcopy", "-s", "-i", disk, *items, "::/"], check=True)
    data = ["-L", os.environ["QEMU_DATA_DIR"]] if "QEMU_DATA_DIR" in os.environ else []
    args = ["qemu-system-x86_64", *data, "-machine", "q35", "-m", "768M",
            "-accel", "tcg", "-cpu", "max", "-bios", os.getenv("OVMF", "/usr/share/ovmf/OVMF.fd"),
            "-net", "none", "-display", "none", "-vga", "std", "-device", "qemu-xhci",
            "-device", "usb-kbd", "-drive", f"if=none,format=raw,readonly=on,file={disk},id=usb",
            "-device", "usb-storage,drive=usb,bootindex=1", "-qmp", "stdio", "-no-reboot"]
    vm = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def qmp(action, **args):
        vm.stdin.write(json.dumps(dict(execute=action, arguments=args)) + "\n")
        vm.stdin.flush()
        while True:
            raw = vm.stdout.readline()
            if not raw:
                raise RuntimeError("VM stopped")
            reply = json.loads(raw)
            if "error" in reply:
                raise RuntimeError(reply)
            if "return" in reply:
                return reply["return"]

    def key(name):
        qmp("send-key", keys=[dict(type="qcode", data=name)])
        time.sleep(.69)

    def screen(name, check, timeout=8):
        path = folder / "frame.ppm"
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            time.sleep(.3)
            qmp("screendump", filename=str(path))
            with Image.open(path) as original:
                im = original.resize((800, 450), Image.Resampling.NEAREST)
            if check(im):
                print("PASS", name, flush=True)
                return
        if os.getenv("FAILURE_PNG"):
            im.save(os.environ["FAILURE_PNG"])
        raise AssertionError("Timed out on " + name)

    def home(im):
        # The full dashboard has a centred tab strip and a separate Play
        # button above the shelf. Either hero can be focused after a launch.
        pill = im.crop((43,148,101,205))
        return (sum(r>120 and g<85 and 45<b<155 for r,g,b in pill.getdata()) > 530
                and bright(im,(259,15,542,45))>100
                and bright(im,(565,408,770,441))>90)

    def bright(im, area):
        return sum(x > 135 for x in im.crop(area).convert("L").getdata())

    try:
        qmp("qmp_capabilities")
        screen("USB dashboard", home, 35)
        key("ret")
        screen("Starline score and playfield", lambda im: bright(im,(180,22,625,50))>130 and
               im.getpixel((190,230))[0]<5 and bright(im,(240,355,560,432))>15)
        key("f1")
        screen("back to dashboard", home)
        key("down")  # from Play into the actual library shelf
        key("right")
        key("ret")
        screen("Snake title", lambda im: bright(im,(266,135,550,215))>1100 and not home(im))
        key("ret")
        key("up")
        key("esc")
        screen("pause menu", lambda im: bright(im,(300,150,500,193))>450 and
               im.getpixel((330,210))[0]>110)
        key("f1")
        screen("return from Snake", home)
        key("f1")
        screen("system check", lambda im: bright(im,(120,15,314,63))>460 and
               bright(im,(170,266,640,372))>420 and not home(im))
        key("f1")
        screen("exit system check", home)
        key("f10")
        screen("leave dashboard", lambda im: not home(im) and im.getpixel((39,26))[0]<10)
    finally:
        vm.terminate()
        try:
            vm.wait(timeout=4)
        except subprocess.TimeoutExpired:
            vm.kill()
            vm.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pinstant-uefi-") as td:
        test_usb(Path(td))
