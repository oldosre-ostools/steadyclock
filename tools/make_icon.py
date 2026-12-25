"""Regenerates src/app.ico (needs Pillow). The icon is checked in, so the
normal build does not run this."""
import os
from PIL import Image, ImageDraw

N = 1024
im = Image.new("RGBA", (N, N), (0, 0, 0, 0))
d = ImageDraw.Draw(im)
blue, face = (24, 90, 157, 255), (255, 255, 255, 255)
d.ellipse((70, 70, 380, 380), fill=blue)
d.ellipse((644, 70, 954, 380), fill=blue)
d.line((250, 850, 170, 960), fill=blue, width=90)
d.line((774, 850, 854, 960), fill=blue, width=90)
d.ellipse((90, 120, 934, 964), fill=(0, 0, 0, 0))
d.ellipse((110, 140, 914, 944), fill=blue)
d.ellipse((205, 235, 819, 849), fill=face)
d.line((512, 542, 512, 330), fill=blue, width=70)
d.line((512, 542, 660, 630), fill=(214, 69, 48, 255), width=70)
d.ellipse((462, 492, 562, 592), fill=blue)
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "app.ico")
im.resize((256, 256), Image.LANCZOS).save(out, sizes=[(s, s) for s in (16, 20, 24, 32, 48, 64, 256)])
