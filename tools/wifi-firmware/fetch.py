#!/usr/bin/env python3
# fetch.py - fetch the Wi-Fi firmware for the Pi 400 (CYW43456) and Pi 4B/CM4
# (CYW43455) from a pinned Raspberry Pi firmware-nonfree commit, check every
# file against a pinned sha256, and lay it out as the system drive expects:
#
#   <out>/brcmfmac43456-sdio.{bin,clm_blob,txt}   chip 0x4345 rev 9 (Pi 400)
#   <out>/brcmfmac43455-sdio.{bin,clm_blob,txt}   chip 0x4345 rev 6 (Pi 4B, CM4)
#   <out>/LICENCE.synaptics, LICENCE.cypress       redistribution terms (verbatim)
#   <out>/manifest.json                            names, sizes, sha256, source
#
# <out> is normally <key>/system/firmware/wlan (docs/wifi-design.md 2).
# The blobs are NOT in git: the vendors' licences allow unmodified binary
# redistribution for use with their chips, and we ship them as separate files
# next to the GPL kernel, never inside it.
#
#   python tools/wifi-firmware/fetch.py --out E:/system/firmware/wlan
#   python tools/wifi-firmware/fetch.py --out dist/wlan --cache ~/.cache/pinstant-fw
#   python tools/wifi-firmware/fetch.py --check E:/system/firmware/wlan
#
# Standard library only. GPL-2.0-or-later (this project). Agent G.
import argparse, hashlib, json, os, sys, urllib.request

REPO = "RPi-Distro/firmware-nonfree"
COMMIT = "b1833f18a816cf8fd73ca86e27f9eecea11bf991"    # trixie, 2026-11-23
RAW = "https://raw.githubusercontent.com/%s/%s/" % (REPO, COMMIT)

# out name, source path in the repo, sha256, licence
FILES = [
    ("brcmfmac43456-sdio.bin", "debian/added-firmware/brcm/brcmfmac43456-sdio.bin",
     "dc4429f13b59f8c271e940c28b2a197455a8e02270fcc7a2f9036aa1e4c739fb", "synaptics"),
    ("brcmfmac43456-sdio.clm_blob", "debian/added-firmware/brcm/brcmfmac43456-sdio.clm_blob",
     "2dbd7d22fc9af0eb560ceab45b19646d211bc7b34a1dd00c6bfac5dd6ba25e8a", "synaptics"),
    ("brcmfmac43456-sdio.txt", "debian/added-firmware/brcm/brcmfmac43456-sdio.txt",
     "44e0bb322dc1f39a4b0a89f30ffdd28bc93f7d7aaf534d06d229fe56f6198194", "synaptics"),
    ("brcmfmac43455-sdio.bin", "debian/added-firmware/cypress/cyfmac43455-sdio-standard.bin",
     "eaff8d2b6d2501bb5c477ba343900c7487af915898eac13bc91b33b1285dadce", "cypress"),
    ("brcmfmac43455-sdio.clm_blob", "debian/added-firmware/cypress/cyfmac43455-sdio.clm_blob",
     "9823842cae9fb9a5dd1e5fb31f595516ec7deee341354bef30bb3026eee29cc1", "cypress"),
    ("brcmfmac43455-sdio.txt", "debian/added-firmware/brcm/brcmfmac43455-sdio.txt",
     "ca709be81a78bdb6932936374f39943acbd7af07fae6151011127599a3ce9e3d", "cypress"),
]
COPYRIGHT = ("debian/copyright",
             "07082fd0bb65e32c73af39a2292dd6c83f169be7427d338ba1fe34f9b86c0e30")
LICENCES = {"synaptics": "Synaptics", "cypress": "binary-redist-Cypress"}
CHIPS = {   # what the driver loads, keyed "chipid:rev" (hex id, decimal rev)
    "4345:9": "brcmfmac43456-sdio",
    "4345:6": "brcmfmac43455-sdio",
}


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def get(path, want, cache):
    if cache:
        cp = os.path.join(cache, COMMIT[:12], path.replace("/", "_"))
        if os.path.exists(cp):
            b = open(cp, "rb").read()
            if sha256(b) == want:
                return b
    req = urllib.request.Request(RAW + path, headers={"User-Agent": "pinstant-fw-fetch"})
    with urllib.request.urlopen(req, timeout=60) as r:
        b = r.read()
    got = sha256(b)
    if got != want:
        sys.exit("sha256 mismatch for %s: got %s, want %s" % (path, got, want))
    if cache:
        os.makedirs(os.path.dirname(cp), exist_ok=True)
        open(cp, "wb").write(b)
    return b


def licence_text(copyright_text, name):
    # The Debian copyright file holds each licence as a "License: <name>"
    # stanza whose body lines start with one space ("." = blank line).
    lines = copyright_text.splitlines()
    for i, l in enumerate(lines):
        if l.strip() == "License: " + name and i + 1 < len(lines) and lines[i + 1].startswith(" "):
            out = []
            for b in lines[i + 1:]:
                if not b.startswith(" "):
                    break
                out.append("" if b.strip() == "." else b[1:])
            return "\n".join(out).rstrip() + "\n"
    sys.exit("licence %r not found in debian/copyright" % name)


def write_atomic(path, data):
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def fetch(out, cache):
    os.makedirs(out, exist_ok=True)
    cr = get(COPYRIGHT[0], COPYRIGHT[1], cache).decode("utf-8")
    man = {"format": 1, "source": {"repo": "https://github.com/" + REPO, "commit": COMMIT},
           "chips": CHIPS, "files": {}}
    for name, path, want, lic in FILES:
        b = get(path, want, cache)
        write_atomic(os.path.join(out, name), b)
        man["files"][name] = {"size": len(b), "sha256": want, "source": path,
                              "licence": "LICENCE." + lic}
        print("  %-30s %7d  %s" % (name, len(b), want[:16]))
    for lic, stanza in LICENCES.items():
        write_atomic(os.path.join(out, "LICENCE." + lic), licence_text(cr, stanza).encode())
    write_atomic(os.path.join(out, "manifest.json"),
                 (json.dumps(man, indent=2, sort_keys=True) + "\n").encode())
    print("wrote %s (commit %s)" % (out, COMMIT[:12]))


def check(out):
    bad = 0
    for name, _path, want, _lic in FILES:
        p = os.path.join(out, name)
        if not os.path.exists(p):
            print("missing", name); bad += 1; continue
        if sha256(open(p, "rb").read()) != want:
            print("BAD    ", name); bad += 1; continue
        print("ok     ", name)
    for lic in LICENCES:
        if not os.path.exists(os.path.join(out, "LICENCE." + lic)):
            print("missing LICENCE." + lic); bad += 1
    return 1 if bad else 0


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1] if __doc__ else None)
    ap.add_argument("--out", help="output dir (e.g. <key>/system/firmware/wlan)")
    ap.add_argument("--cache", help="download cache dir")
    ap.add_argument("--check", metavar="DIR", help="verify an existing dir and exit")
    a = ap.parse_args()
    if a.check:
        sys.exit(check(a.check))
    if not a.out:
        ap.error("--out or --check is required")
    fetch(a.out, a.cache)
