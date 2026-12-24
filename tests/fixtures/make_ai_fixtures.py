#!/usr/bin/env python3
"""Pictures for the AI tests (Stage 10d).

cat.jpg     "Chelsea the cat", CC0 by Stefan van der Walt (scikit-image sample data)
coffee.jpg  "Coffee cup", CC0 by Rachel Michetti (scikit-image sample data)
sign.png    printed text, made here (OCR)
spot.jpg    a plain wall with one dark spot (object removal), made here

  pip install scikit-image opencv-python-headless && python3 make_ai_fixtures.py
"""
import cv2
import numpy as np
import skimage.data

cv2.imwrite('cat.jpg', cv2.cvtColor(skimage.data.chelsea(), cv2.COLOR_RGB2BGR), [cv2.IMWRITE_JPEG_QUALITY, 85])
cv2.imwrite('coffee.jpg', cv2.cvtColor(skimage.data.coffee(), cv2.COLOR_RGB2BGR), [cv2.IMWRITE_JPEG_QUALITY, 85])

sign = np.full((300, 800, 3), (235, 240, 245), np.uint8)
cv2.putText(sign, 'Grand Opening Sale', (40, 110), cv2.FONT_HERSHEY_DUPLEX, 1.8, (30, 30, 120), 3, cv2.LINE_AA)
cv2.putText(sign, 'Everything 50 percent off', (40, 200), cv2.FONT_HERSHEY_SIMPLEX, 1.2, (20, 20, 20), 2, cv2.LINE_AA)
cv2.imwrite('sign.png', sign)

rng = np.random.default_rng(7)
wall = (rng.normal(0, 6, (240, 320, 1)) + np.array([150, 170, 190])).clip(0, 255).astype(np.uint8)
cv2.circle(wall, (160, 120), 22, (20, 20, 20), -1, cv2.LINE_AA)
cv2.imwrite('spot.jpg', wall, [cv2.IMWRITE_JPEG_QUALITY, 90])
