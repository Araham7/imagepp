"""Images full of private metadata for the strip tests (needs Pillow).

    cd tests/fixtures && python3 make_private_fixtures.py

  gps.jpg   EXIF with GPS + camera + orientation 6, XMP, IPTC-ish APP13, a comment, an ICC profile
  gps.png   eXIf (GPS + orientation 6) + tEXt / iTXt / tIME chunks, an iCCP profile
  gps.webp  VP8X with EXIF (GPS + orientation 6) and XMP chunks, an ICCP profile
"""
import io
import struct
import zlib

from PIL import Image, ImageCms

SECRET = b"SECRET-GPS-28.6139N-77.2090E"
ex = Image.Exif()
ex[0x0112] = 6                        # orientation: rotate 90 cw
ex[0x010F] = "PrivacyCam"             # make
ex[0x0110] = "Model-X " + SECRET.decode()
gps = {1: "N", 2: (28.0, 36.0, 50.0), 3: "E", 4: (77.0, 12.0, 32.0)}
ex[0x8825] = gps
exif = ex.tobytes()                   # starts with b"Exif\0\0"
icc = ImageCms.ImageCmsProfile(ImageCms.createProfile("sRGB")).tobytes()
xmp = (b'<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF><rdf:Description>' + SECRET +
       b"</rdf:Description></rdf:RDF></x:xmpmeta>")

im = Image.new("RGB", (60, 40), (30, 160, 90))

# ---- JPEG: Pillow writes JFIF + EXIF + ICC; add XMP, APP13 and COM by hand after SOI
buf = io.BytesIO()
im.save(buf, "JPEG", quality=90, exif=exif, icc_profile=icc, comment=b"comment " + SECRET)
jpg = buf.getvalue()
def seg(marker, payload):
    return b"\xff" + bytes([marker]) + struct.pack(">H", len(payload) + 2) + payload
extra = seg(0xE1, b"http://ns.adobe.com/xap/1.0/\x00" + xmp) + seg(0xED, b"Photoshop 3.0\x00" + SECRET)
jpg = jpg[:2] + extra + jpg[2:]
open("gps.jpg", "wb").write(jpg)

# ---- PNG
def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
buf = io.BytesIO()
im.save(buf, "PNG", icc_profile=icc)
png = buf.getvalue()
pos = png.index(b"IDAT") - 4
png = (png[:pos] + chunk(b"eXIf", exif[6:]) + chunk(b"tEXt", b"Comment\x00" + SECRET) +
       chunk(b"iTXt", b"XML:com.adobe.xmp\x00\x00\x00\x00\x00" + xmp) + chunk(b"tIME", b"\x07\xea\x0c\x09\x0c\x00\x00") + png[pos:])
open("gps.png", "wb").write(png)

# ---- WebP: Pillow writes VP8X + ICCP + VP8 + EXIF + XMP
buf = io.BytesIO()
im.save(buf, "WEBP", quality=80, exif=exif, icc_profile=icc, xmp=xmp)
open("gps.webp", "wb").write(buf.getvalue())
