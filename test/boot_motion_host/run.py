#!/usr/bin/env python3
"""Deterministic production renderer/timeline and exact asset verification."""
import hashlib,json,subprocess
from pathlib import Path
from PIL import Image
import zstandard
import numpy as np
ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/"build/boot-motion-host";OUT.mkdir(parents=True,exist_ok=True)
def run(*args): subprocess.run(list(map(str,args)),cwd=ROOT,check=True)
manifest=json.loads((ROOT/"assets/boot/manifest.json").read_text())
assert hashlib.sha256((ROOT/"assets/boot/user-boot.gif").read_bytes()).hexdigest()==manifest["source_sha256"]
blob=(ROOT/"assets/boot/frames.zst").read_bytes();d=zstandard.ZstdDecompressor();im=Image.open(ROOT/"assets/boot/user-boot.gif")
w,h=manifest["width"],manifest["height"];assert (w,h)==(1920,1080)
assert len(blob)==manifest['bytes'] and hashlib.sha256(blob).hexdigest()==manifest['compressed_sha256']
def decode(i):
 a,b=manifest['offsets'][i:i+2];dx=np.frombuffer(d.decompress(blob[a:b],max_output_size=w*h*4),dtype=np.uint8).reshape(h,w,4)
 q=np.cumsum(dx,axis=1,dtype=np.uint8);assert q.max()<=63 and not q[:,:,3].any()
 return (q<<2)|(q>>4)
for i in range(30):
 im.seek(i);assert im.info.get('duration')==100
 assert hashlib.sha256(im.convert('RGB').tobytes()).hexdigest()==manifest['source_rgb_sha256'][i]
 raw=decode(i);assert hashlib.sha256(raw.tobytes()).hexdigest()==manifest['frame_sha256'][i]
 assert manifest['quantization'][i]['max']<=3
# Compile real decompressor, real logo and timeline; no mock decoding/rendering.
run("clang","-O2","-w","-c","src/lib/zstddeclib.c","-o",OUT/"zstd.obj")
run("clang","-O2","-Wall","-Wextra","-Werror","-DBOOT_MOTION_HOST","-D_CRT_SECURE_NO_WARNINGS","test/boot_motion_host/test.c","src/kernel/boot_motion.c","src/kernel/logo.c","src/boot/boot_motion_asset.S",OUT/"zstd.obj","-o",OUT/"test.exe")
for mode in ("timeline","gate","cancel","recovery","wide","nofb"):
 dest=OUT/mode;dest.mkdir(exist_ok=True);run(OUT/"test.exe",mode,dest)
 if mode in ("timeline","wide"):
  frames=[]
  for t in (0,1000,2000,2250,2500,2750,2999,3000):
   p=dest/f"render-{t:04}.ppm";image=Image.open(p);image.save(p.with_suffix(".png"));frames.append(image.resize((320,180)))
  sheet=Image.new("RGB",(4*320,2*180))
  for n,image in enumerate(frames):sheet.paste(image,((n%4)*320,(n//4)*180))
  sheet.save(dest/"contact.png")
run("python", "test/boot_motion_host/check_guards.py")
# The native production C decoded/presented pixels match the restored asset
# before wordmark fade starts, independent of the Python inverse predictor.
for t in (0,100,1000,2000):
 raw=decode(t//100);expected=raw[:,:,:3][:,:,::-1].copy()
 assert np.array_equal(np.asarray(Image.open(OUT/"timeline"/f"render-{t:04}.ppm")),expected)
# Audio availability/start failure still preserves the visual timeline.
run("clang","-O2","-Wall","-Wextra","-Werror","-DBOOT_MOTION_HOST","-DUSE_AUDIO=1","-D_CRT_SECURE_NO_WARNINGS","test/boot_motion_host/test.c","src/kernel/boot_motion.c","src/kernel/logo.c","src/boot/boot_motion_asset.S",OUT/"zstd.obj","-o",OUT/"test-audio.exe")
for mode in ("gate","cancel","recovery","audiofail","audionotready","nofb"):
 dest=OUT/mode;dest.mkdir(exist_ok=True);run(OUT/"test-audio.exe",mode,dest)
print("all30 original GIF + restored1080p frame hashes exact; timeline, gate, reentrancy, cancel, aspect fit, absent framebuffer passed")
