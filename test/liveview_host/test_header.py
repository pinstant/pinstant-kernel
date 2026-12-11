#!/usr/bin/env python3
"""The kernel's pin_live_view.h is the SDK's, byte for byte (line endings
aside), and the numbers pin_abi.h shares with it match. Skips the SDK
comparison when the SDK checkout is not beside the kernel."""
from pathlib import Path
import re
import sys

K = Path(__file__).resolve().parents[2] / "src" / "kernel"
SDK = Path(__file__).resolve().parents[3] / "sdk" / "include" / "pinstant"

def norm(p):
    return p.read_bytes().replace(b"\r\n", b"\n")

def defs(p, names):
    t = p.read_text(encoding="utf-8")
    out = {}
    for n in names:
        m = re.search(r"#define\s+" + n + r"\s+(.+?)\s*(?:/\*|$)", t, re.M)
        assert m, f"{p.name}: {n} missing"
        out[n] = m.group(1).strip()
    return out

names = ["PIN_EV_BACKGROUNDED", "PIN_EV_FOREGROUNDED", "PIN_EV_VIEW_CHANGED", "PIN_BG_NO_INPUT", "PIN_BG_THROTTLED",
         "PIN_SUSPEND_F_SAVES_CHANGED", "PIN_SUSPEND_F_STILL"]
k = defs(K / "pin_abi.h", names)
assert k["PIN_EV_BACKGROUNDED"] == "43" and k["PIN_EV_FOREGROUNDED"] == "44" and k["PIN_EV_VIEW_CHANGED"] == "45", k
assert "0x31564C50" in (K / "pin_live_view.h").read_text(encoding="utf-8")
if not SDK.exists():
    print("live view header: kernel numbers PASS (no SDK checkout beside the kernel: copies not compared)")
    sys.exit(0)
assert norm(K / "pin_live_view.h") == norm(SDK / "pin_live_view.h"), "pin_live_view.h differs between kernel and SDK"
s = defs(SDK / "pin_abi.h", names)
assert s == k, (s, k)
print("live view header: kernel and SDK copies match PASS")
