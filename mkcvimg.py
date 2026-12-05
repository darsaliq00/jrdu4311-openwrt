"""Wrap a raw kernel as a Comtrend/Realtek "cr6c" bank image.
Header (big-endian): magic, start 0x80A00000, burn 0x00900000, body length.
Body = kernel padded to even length + 16-bit word so all BE words sum to 0.
Usage: mkcvimg.py <in> <out>"""
import struct, sys

raw = open(sys.argv[1], "rb").read()
if len(raw) & 1: raw += b"\0"
s = sum(struct.unpack(">%dH" % (len(raw) // 2), raw)) & 0xFFFF
body = raw + struct.pack(">H", (-s) & 0xFFFF)
hdr = b"cr6c" + struct.pack(">III", 0x80A00000, 0x00900000, len(body))
img = hdr + body
assert len(img) <= 0x600000, len(img)
open(sys.argv[2], "wb").write(img)
print(len(img), "bytes")
