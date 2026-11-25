#!/usr/bin/env python3
"""Convert machine frame files (<n>.hex) to PNG.

A frame file is 16000 framebuffer words then 192 palette words, each word
8 lowercase hex digits, most significant first. Word at address A holds the
bytes A..A+3 little-endian, so byte A is the *last* two hex digits.

    frame2png.py [--scale N] out_dir frame.hex [frame.hex ...]
"""
import os
import sys

from PIL import Image

FB_WORDS, PAL_WORDS = 16000, 192


def words_to_bytes(text):
    out = bytearray()
    for i in range(0, len(text), 8):
        w = int(text[i:i + 8], 16)
        out += w.to_bytes(4, "little")
    return bytes(out)


def decode(path):
    text = open(path, "rb").read().decode("ascii")
    if len(text) != 8 * (FB_WORDS + PAL_WORDS):
        raise SystemExit(f"{path}: {len(text)} chars, expected {8 * (FB_WORDS + PAL_WORDS)}")
    data = words_to_bytes(text)
    return data[:64000], data[64000:64768]


def to_image(pixels, pal):
    img = Image.frombytes("P", (320, 200), pixels)
    img.putpalette(pal)
    return img.convert("RGB")


def main(argv):
    scale = 1
    if argv[:1] == ["--scale"]:
        scale, argv = int(argv[1]), argv[2:]
    out, files = argv[0], argv[1:]
    os.makedirs(out, exist_ok=True)
    for f in files:
        img = to_image(*decode(f))
        if scale != 1:
            img = img.resize((320 * scale, 200 * scale), Image.NEAREST)
        img.save(os.path.join(out, os.path.basename(f)[:-4] + ".png"))


if __name__ == "__main__":
    main(sys.argv[1:])
