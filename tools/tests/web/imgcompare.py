# SPDX-License-Identifier: GPL-2.0-or-later
# Compare libweb's image decoders with Pillow, pixel by pixel.
#   python3 imgcompare.py IMGDUMP FILE...
# PNG must match exactly (16-bit samples: libweb keeps the high byte, Pillow
# clips, so those files are compared with the high byte). JPEG: Pillow
# smooths subsampled colour where libweb repeats pixels, so a mean difference
# under 1.5 levels passes.
import sys, subprocess, struct
from PIL import Image
ok = bad = 0
for f in sys.argv[2:]:
    out = subprocess.run([sys.argv[1], f], capture_output=True).stdout
    if out[:4] == b'FAIL' or len(out) < 8:
        print('FAIL decode', f); bad += 1; continue
    w, h = struct.unpack('<ii', out[:8])
    im = Image.open(f)
    ref = im.convert('RGBA')
    if (w, h) != ref.size: print('FAIL size', f); bad += 1; continue
    got = out[8:]
    exp = ref.tobytes()
    # 16-bit images: we keep the high byte, as Pillow does when converting; allow a difference of 1
    diff = max(abs(a - b) for a, b in zip(got, exp)) if got != exp else 0
    if f.endswith('.jpg'):
        d = [abs(a - b) for i, (a, b) in enumerate(zip(got, exp)) if i % 4 != 3]
        mean = sum(d) / len(d)
        if mean > 1.5: print('FAIL pixels', f, 'mean diff %.2f' % mean); bad += 1
        else: ok += 1
        continue
    if im.mode == 'I;16':
        raw = im.tobytes()   # little-endian 16-bit samples: the high byte is the odd one
        exp = bytes(b for i in range(1, len(raw), 2) for b in (raw[i], raw[i], raw[i], 255))
        diff = 0 if got == exp else 255
    if diff: print('FAIL pixels', f, 'max diff', diff, im.mode); bad += 1
    else: ok += 1
print(f'{ok} passed, {bad} failed')
