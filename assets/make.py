#!/usr/bin/env python3
"""Makes the other files from icon.svg. Needs rsvg-convert (librsvg) and ImageMagick."""
import pathlib
import struct
import subprocess

folder = pathlib.Path(__file__).parent


def draw(size):  # as a PNG file
    return subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), folder / "icon.svg"],
                          check=True, capture_output=True).stdout


def magick(picture, *options):
    return subprocess.run(["magick", "png:-", *options], input=picture, check=True,
                          capture_output=True).stdout


# For Windows. Only the large one can be a PNG, which is much smaller; the others are bitmaps,
# taken out of an icon file that has nothing else.
pictures = [(size, magick(draw(size), "ico:-")[22:]) for size in (16, 20, 24, 32, 40, 48, 64)]
pictures.append((256, draw(256)))
head, body = struct.pack("<HHH", 0, 1, len(pictures)), b""
start = len(head) + 16 * len(pictures)
for size, data in pictures:
    head += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), start + len(body))
    body += data
(folder / "icon.ico").write_bytes(head + body)

# For the Dock of macOS, where there is some room around an icon.
(folder / "icon-mac.png").write_bytes(
    magick(draw(412), "-background", "none", "-gravity", "center", "-extent", "512x512", "-strip", "png:-"))
