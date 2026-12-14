"""Animated test images (needs Pillow).

    cd tests/fixtures && python3 make_anim_fixtures.py

  anim.gif    48x32, 4 frames (red, green, blue, white), delays 100/200/300/400 ms, loops forever
  anim.webp   same frames as animated WebP (lossless), same delays
  pages.pdf   2 pages (300x200 red, 200x300 blue) - made by make_pdf.py
"""
from PIL import Image

colors = [(220, 20, 30), (20, 200, 40), (30, 40, 220), (250, 250, 250)]
frames = [Image.new("RGB", (48, 32), c) for c in colors]
delays = [100, 200, 300, 400]
frames[0].save("anim.gif", save_all=True, append_images=frames[1:], duration=delays, loop=0, optimize=False)
frames[0].save("anim.webp", save_all=True, append_images=frames[1:], duration=delays, loop=0, lossless=True)
