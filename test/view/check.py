# Decode the encoder's output with PIL and compare with the same synthetic frame.
import sys
from PIL import Image
import numpy as np
W, H = 960, 540
im = np.asarray(Image.open(sys.argv[1]).convert('RGB')).astype(np.float64)
x = np.arange(W)[None, :].repeat(H, 0); y = np.arange(H)[:, None].repeat(W, 1)
r = x * 255 // W; g = y * 255 // H; b = np.where(((x // 40 + y // 40) & 1) == 1, 230, 30)
t = (y > 200) & (y < 260) & (x > 100) & (x < 860) & (((x // 3 + y // 5) % 7) == 0)
r = np.where(t, 255, r); g = np.where(t, 255, g); b = np.where(t, 255, b)
ref = np.stack([r, g, b], -1).astype(np.float64)
assert im.shape == ref.shape, im.shape
mse = ((im - ref) ** 2).mean()
psnr = 10 * np.log10(255 ** 2 / mse)
print("check.py: decoded %dx%d, PSNR %.1f dB" % (im.shape[1], im.shape[0], psnr))
sys.exit(0 if psnr > 28 else 1)
