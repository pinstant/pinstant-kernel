#!/usr/bin/env python3
"""Production boot animation on the host: renderer, timeline and rules.

Builds src/kernel/boot_motion.c + boot_anim.c + logo.c with a deterministic
clock and checks the 60 fps timeline, ownership, gate, recovery, audio and
absent-framebuffer rules; writes contact sheets; measures the per-frame cost.
--video also encodes build/boot-motion-host/preview-60fps.mp4 (ffmpeg).
"""
import hashlib, json, re, subprocess, sys
from pathlib import Path
from PIL import Image
import numpy as np
ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/boot-motion-host"; OUT.mkdir(parents=True, exist_ok=True)
def run(*args, **kw): return subprocess.run(list(map(str, args)), cwd=ROOT, check=True, **kw)
SRC = ["test/boot_motion_host/test.c", "src/kernel/boot_motion.c", "src/kernel/boot_anim.c", "src/kernel/logo.c"]
CC = ["clang", "-O2", "-Wall", "-Wextra", "-Werror", "-DBOOT_MOTION_HOST", "-D_CRT_SECURE_NO_WARNINGS"]

# The GIF is reference only: present, unchanged, and not linked into the kernel.
manifest = json.loads((ROOT / "assets/boot/manifest.json").read_text())
assert hashlib.sha256((ROOT / "assets/boot/user-boot.gif").read_bytes()).hexdigest() == manifest["source_sha256"]
assert not (ROOT / "assets/boot/frames.zst").exists()
assert "user-boot.gif" not in (ROOT / "build.sh").read_text()
for s in (ROOT / "src").rglob("*.S"): assert "assets/boot/" not in s.read_text(), s

run(*CC, *SRC, "-o", OUT / "test.exe")
for mode in ("timeline", "gate", "cancel", "recovery", "wide", "nofb", "anim", "yield"):
    dest = OUT / mode; dest.mkdir(exist_ok=True); run(OUT / "test.exe", mode, dest)
    if mode in ("timeline", "wide"):
        frames = []
        for t in (0, 1000, 2000, 2250, 2500, 2750, 2999, 3000):
            p = dest / f"render-{t:04}.ppm"; image = Image.open(p); image.save(p.with_suffix(".png")); p.unlink()
            frames.append(image.resize((320, 240 if mode == "wide" else 180)))
        sheet = Image.new("RGB", (4 * 320, 2 * frames[0].height))
        for n, image in enumerate(frames): sheet.paste(image, ((n % 4) * 320, (n // 4) * image.height))
        sheet.save(dest / "contact.png")
run("python", "test/boot_motion_host/check_guards.py")

# Look: dark before start, near-white first frame (the GIF's), dark end with
# a white bolt in the same place as the GIF's; the idle loop keeps moving
# and stays continuous across 3 s.
tl = OUT / "timeline"
f0 = np.asarray(Image.open(tl / "render-0000.png")).astype(int)
assert f0[:, :, :].mean() > 240, "frame 0 is the white void"
end = np.asarray(Image.open(tl / "render-3000.png")).astype(int)
assert end[:40].mean() < 20, "background ends near black"
gif = Image.open(ROOT / "assets/boot/user-boot.gif"); gif.seek(29)
gif_bolt = np.asarray(gif.convert("RGB")).min(axis=2) > 235
ours = np.asarray(Image.open(tl / "render-3000.png").resize((640, 360), Image.BOX)).min(axis=2) > 200
overlap = (gif_bolt & ours).sum() / gif_bolt.sum()
print(f"final bolt overlaps the GIF's final bolt: {overlap:.0%}")
assert overlap > 0.85, "white bolt where the GIF resolves it"
wide = np.asarray(Image.open(OUT / "wide/render-3000.png")).astype(int)
assert wide[:20].max() == 0 and wide[-20:].max() == 0, "letterbox bars stay black"

# Core 2 owns the whole clip: no jump into the idle loop at 3 s, still
# moving at 7 s, bolt steady; the foreground never painted (test.c asserts
# that and full-size SD reads throughout).
an = OUT / "anim"
fr = {ms: np.asarray(Image.open(an / f"render-{ms:04}.ppm")).astype(int) for ms in (2983, 3000, 3016, 7000)}
step = max(np.abs(fr[3000] - fr[2983]).mean(), np.abs(fr[3016] - fr[3000]).mean())
later = np.abs(fr[7000] - fr[3000]).mean()
print(f"mean change per frame around 3 s: {step:.2f}, 3 s -> 7 s: {later:.2f}")
assert step < 3, "no visible jump into the idle loop"
assert later > 0.2, "idle loop still moving"
assert np.asarray(Image.fromarray(fr[7000].astype(np.uint8)).resize((640, 360), Image.BOX)).min(axis=2)[gif_bolt].mean() > 200, "bolt steady in idle"
for q in an.glob("*.ppm"): q.unlink()

# Cost: whole render (procedural frame + 2x blit + wordmark), single thread.
r = run(OUT / "test.exe", "bench", OUT, capture_output=True, text=True)
print(r.stderr.strip().splitlines()[0])

CCA = CC + ["-DUSE_AUDIO=1"]
run(*CCA, *SRC, "-o", OUT / "test-audio.exe")
for mode in ("gate", "cancel", "recovery", "audiofail", "audionotready", "nofb"):
    dest = OUT / mode; dest.mkdir(exist_ok=True); run(OUT / "test-audio.exe", mode, dest)

if "--video" in sys.argv:
    raw = subprocess.Popen([str(OUT / "test.exe"), "video", str(OUT), "7400"], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    run("ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgr0", "-s", "1920x1080", "-r", "60", "-i", "-",
        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", "16", OUT / "preview-60fps.mp4", stdin=raw.stdout)
    assert raw.wait() == 0
    print("preview:", OUT / "preview-60fps.mp4")
print("procedural boot animation: 60 fps timeline, gate, reentrancy, cancel, aspect fit, audio, absent framebuffer passed")
