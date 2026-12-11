# The viewer's first frame (view_test.c): the 1920x1080 gradient/checker
# plane downscaled to 960x540, with the 64x64 overlay at (100, 200) whose
# left half is opaque white and right half transparent.
import sys
from PIL import Image
import numpy as np
im = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(np.float64)
assert im.shape == (540, 960, 3), im.shape
W, H = 960, 540
oy, ox = np.mgrid[0:H, 0:W]
sx = ox * 1920 // W
sy = oy * 1080 // H + 1
r = sx * 255 // 1919; g = sy * 255 // 1079; b = np.where(((sx // 120 + sy // 120) & 1) == 1, 200, 40)
ref = np.stack([r, g, b], -1).astype(np.float64)
ovl = (sx >= 100) & (sx < 132) & (sy >= 200) & (sy < 264)
ref[ovl] = 255
err = np.abs(im - ref).mean(-1)
# away from the sharp edges (JPEG rings there) the picture must match closely
mask = np.ones((H, W), bool)
for k in range(0, W, 60): mask[:, max(0, k - 3):k + 3] = False
for k in range(0, H, 60): mask[max(0, k - 3):k + 3, :] = False
mask[95:137, 45:71] = False
print("check_view.py: mean error %.1f (smooth areas %.1f); overlay %.0f, beside it %.0f" %
      (err.mean(), err[mask].mean(), im[110:120, 52:62].mean(), im[110:120, 70:80, 1].mean()))
assert err[mask].mean() < 6, "picture differs"
assert im[110:120, 52:62].mean() > 235, "overlay (opaque half) missing"
