#!/usr/bin/env python3
"""Package a private USB preview without touching any devices."""
import hashlib
import argparse
import secrets
import os
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

root = Path(__file__).resolve().parents[2]
boot = "EFI/BOOT/BOOTX64.EFI"
native = root / "native"
payload = "EFI/PINSTANT/BASE.EFI"
prefix = Path(os.environ.get("EFI_PREFIX", "/usr"))
notices = {
    "lwip.txt": root / "kernel/src/net/lwip/COPYING",
    "ca-source.pem": root / "sdk/runtime/libpinhttp/ca/cacert.pem",
    "ca-README.md": root / "sdk/runtime/libpinhttp/ca/README.md",
    "mbedtls.txt": root / "kernel/src/mbedtls/LICENSE",
    "kernel.txt": root / "kernel/LICENSE",
    "dashboard.txt": root / "dashboard/LICENSE",
    "sdk.txt": root / "sdk/LICENSE",
    "fonts.txt": root / "dashboard/src/ui/fonts/OFL.txt",
    "snake-fonts.txt": root / "sdk/games/fonts/OFL.txt",
    "binjnes.txt": root / "projects/nes-engine/licenses/binjnes-MIT.txt",
    "gameboy.txt": root / "sdk/ports/gameboy/LICENSE",
    "sameboy.txt": root / "sdk/ports/gameboy/sameboy/LICENSE-SameBoy.txt",
    "atari2600.txt": root / "sdk/ports/atari2600/LICENSE",
    "gnu-efi.txt": prefix / "share/doc/gnu-efi/copyright",
}


def pairing_key(path):
    if root in path.resolve().parents:
        raise ValueError("keep the private key outside the source checkout")
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    if not path.exists():
        with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as f:
            f.write(secrets.token_bytes(32))
    data = path.read_bytes()
    if len(data) != 32:
        raise ValueError("expected a 32-byte PC key")
    return data


def package(path, key_path=None):
    files = {name: (native / "uefi" / name).read_bytes() for name in (boot, payload)}
    if any(data[:2] != b"MZ" for data in files.values()) or b"PINSTANT-PC64-APPLICATION-v1" not in files[payload]:
        raise ValueError("build both x64 EFI applications first")
    if key_path:
        if root in path.resolve().parents or path.exists():
            raise ValueError("choose a fresh private ZIP path outside the checkout")
        files["EFI/PINSTANT/LAN.KEY"] = pairing_key(key_path)
    handle = os.open(path, os.O_CREAT | os.O_WRONLY | (os.O_EXCL if key_path else os.O_TRUNC), 0o600)
    with os.fdopen(handle, "wb") as out, ZipFile(out, "w", compression=ZIP_DEFLATED, compresslevel=9) as z:
        for name, data in files.items():
            z.writestr(name, data)
        z.writestr("SHA256SUMS.txt", "".join(hashlib.sha256(files[name]).hexdigest()+"  "+name+"\n"
                                              for name in (boot, payload)))
        z.write(Path(__file__).with_name("USB.txt"), "README.txt")
        for name, source in notices.items():
            z.write(source, "licenses/" + name)
        for fmt in ("nes", "gb", "gbc", "a26"):
            z.writestr("roms/" + fmt + "/", "")
    print("Paired private kit" if key_path else "Unpaired build", path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pair", type=Path, help="private key path to create or reuse for a specific PC")
    parser.add_argument("--out", type=Path, default=native/"Pinstant-PC64-USB.zip")
    args = parser.parse_args()
    package(args.out, args.pair)
