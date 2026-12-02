# SPDX-License-Identifier: GPL-2.0-or-later
# Test images for imgcompare.py and imgfuzz: PNG in every colour type and bit
# depth (plain and Adam7 interlaced), JPEG baseline and progressive, greyscale
# and colour, with and without subsampling and restart markers.
#   python3 imggen.py OUTDIR      (needs Pillow; ImageMagick for the interlaced and restart files)
import os, subprocess, sys
from PIL import Image
out = sys.argv[1]
os.makedirs(out, exist_ok=True)
W, H = 37, 23
base = Image.new('RGBA', (W, H))
px = base.load()
for y in range(H):
    for x in range(W):
        px[x, y] = ((x * 7) % 256, (y * 11) % 256, (x * y) % 256, (x * 13 + y * 5) % 256)
pngs = {
    'rgba8': base, 'rgb8': base.convert('RGB'), 'gray8': base.convert('L'), 'graya8': base.convert('LA'),
    'pal8': base.convert('RGB').convert('P', palette=Image.ADAPTIVE, colors=200), 'bw1': base.convert('1'),
    'gray16': base.convert('I;16'),
}
for name, im in pngs.items(): im.save(f'{out}/{name}.png')
base.convert('RGB').convert('P', palette=Image.ADAPTIVE, colors=16).save(f'{out}/pal4.png', bits=4)
base.convert('RGB').convert('P', palette=Image.ADAPTIVE, colors=4).save(f'{out}/pal2.png', bits=2)
base.convert('RGB').convert('P', palette=Image.ADAPTIVE, colors=32).save(f'{out}/paltrns.png', transparency=3)
photo = Image.new('RGB', (333, 151))
pp = photo.load()
for y in range(151):
    for x in range(333):
        pp[x, y] = (int(40 + 200 * y / 151), int(40 + 90 * y / 151 + (x % 40)), int(90 - 40 * y / 151 + (y % 20)))
photo.save(f'{out}/j444.jpg', quality=90, subsampling=0)
photo.save(f'{out}/j420.jpg', quality=85, subsampling=2)
photo.save(f'{out}/j422.jpg', quality=85, subsampling=1)
photo.convert('L').save(f'{out}/jgray.jpg', quality=90)
photo.save(f'{out}/jprog.jpg', quality=80, progressive=True)
photo.save(f'{out}/jprog444.jpg', quality=88, progressive=True, subsampling=0)
photo.convert('L').save(f'{out}/jproggray.jpg', quality=88, progressive=True)
def magick(*a):
    try: subprocess.run(['magick', *a], check=True, capture_output=True)
    except Exception: print('imggen: ImageMagick missing, skipped', a[-1])
for name in ['rgba8', 'rgb8', 'gray8', 'pal8', 'graya8']: magick(f'{out}/{name}.png', '-interlace', 'PNG', f'PNG:{out}/{name}-adam7.png')
magick(f'{out}/j420.jpg', '-define', 'jpeg:restart-interval=3', f'{out}/jrst.jpg')
magick(f'{out}/j420.jpg', '-interlace', 'JPEG', '-define', 'jpeg:restart-interval=2', f'{out}/jprogrst.jpg')
