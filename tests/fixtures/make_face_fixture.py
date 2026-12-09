"""face.jpg: a drawn (not photographed) face on the right side of a 500x300 image, which OpenCV's
frontal-face Haar cascade detects. Used by the g_face tests (needs Pillow + numpy).

    cd tests/fixtures && python3 make_face_fixture.py
"""
import numpy as np
from PIL import Image, ImageDraw, ImageFilter


def face(size):
    im = Image.new("L", (size, int(size * 1.25)), 200)
    d = ImageDraw.Draw(im)
    W, H = im.size
    d.ellipse([W * 0.1, H * 0.05, W * 0.9, H * 0.95], fill=170)  # head
    for ex in (0.32, 0.68):
        d.rectangle([W * (ex - 0.15), H * 0.30, W * (ex + 0.15), H * 0.34], fill=60)  # brows
        d.ellipse([W * (ex - 0.11), H * 0.38, W * (ex + 0.11), H * 0.46], fill=40)  # eyes
    d.rectangle([W * 0.46, H * 0.45, W * 0.54, H * 0.62], fill=185)  # nose
    d.ellipse([W * 0.40, H * 0.60, W * 0.60, H * 0.66], fill=110)  # nostrils
    d.ellipse([W * 0.33, H * 0.72, W * 0.67, H * 0.80], fill=70)  # mouth
    return im.filter(ImageFilter.GaussianBlur(size / 60))


f = np.array(face(200))
canvas = np.full((300, 500), 210, np.uint8)
canvas[25 : 25 + f.shape[0], 280 : 280 + f.shape[1]] = f
g = Image.fromarray(canvas)
Image.merge("RGB", [g.point(lambda v: min(255, int(v * 1.08))), g, g.point(lambda v: int(v * 0.85))]).save("face.jpg", quality=90)
