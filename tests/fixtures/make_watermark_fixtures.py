"""Watermark test images (needs Pillow).

    cd tests/fixtures && python3 make_watermark_fixtures.py

  logo.png     80x40 RGBA: an opaque red rounded box (inner 60x20) on a fully transparent background
  scene.jpg    400x300 photo-like gradient (blue sky over green grass) - a base to watermark
"""
from PIL import Image, ImageDraw

logo = Image.new("RGBA", (80, 40), (0, 0, 0, 0))
d = ImageDraw.Draw(logo)
d.rounded_rectangle((10, 10, 69, 29), radius=4, fill=(220, 20, 30, 255))
logo.save("logo.png", optimize=False)

scene = Image.new("RGB", (400, 300))
px = scene.load()
for y in range(300):
    for x in range(400):
        if y < 180:
            px[x, y] = (90 + x // 8, 150 + y // 6, 235)
        else:
            px[x, y] = (40 + x // 10, 140 + (y - 180) // 3, 50)
scene.save("scene.jpg", quality=92)
