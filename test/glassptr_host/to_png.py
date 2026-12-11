"""PPMs from test_glassptr -> PNGs: each scene, plus a 2x crop strip like
BlobbyMouse's docs/glass-zoom.png."""
import sys, os
from PIL import Image
d = sys.argv[1]
names = ['light', 'dark', 'busy', 'swipe']
crops = []
for n in names:
    im = Image.open(os.path.join(d, 'glass_%s.ppm' % n)).convert('RGB')
    im.save(os.path.join(d, 'glass_%s.png' % n))
    cx = 150 if n != 'swipe' else 320
    crops.append(im.crop((cx - 70, 30, cx + 90, 190)).resize((320, 320), Image.NEAREST))
strip = Image.new('RGB', (320 * len(crops) + 8 * (len(crops) - 1), 320), (40, 40, 40))
for i, c in enumerate(crops):
    strip.paste(c, (i * 328, 0))
strip.save(os.path.join(d, 'glass_zoom.png'))
print('glassptr: PNGs in', d)
