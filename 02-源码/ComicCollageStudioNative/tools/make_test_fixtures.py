#!/usr/bin/env python3
"""Generate the small distributable test fixtures that 05 §1 requires.

The spec asks for "少量可分发输入" saved in tests/fixtures, with source identity and
hashes recorded, because the large samples are generated in work/ but a few must ship so
the format matrix is reproducible without Python or Pillow on the verifying machine.

Each fixture is deliberately tiny (a few hundred bytes to a few KB) and carries the marker
pattern the C++ test checks: three vertical blocks of pure red, green and blue. A channel
swap anywhere in a decoder turns the wrong block the wrong colour, which no tolerance can
hide. That is why the marker is used rather than a photo.

Usage (only needed when the fixtures must be regenerated):

    python tools/make_test_fixtures.py

Then commit tests/fixtures/formats/ and tests/fixtures/FIXTURES.json.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
OUT = REPO_ROOT / "tests" / "fixtures" / "formats"
MANIFEST = REPO_ROOT / "tests" / "fixtures" / "FIXTURES.json"

# Small on purpose: these ship in the source archive.
WIDTH = 96
HEIGHT = 64


def make_marker():
    """Three equal vertical blocks: red, green, blue, fully opaque."""
    from PIL import Image

    image = Image.new("RGB", (WIDTH, HEIGHT), (0, 0, 0))
    pixels = image.load()
    third = WIDTH // 3
    for y in range(HEIGHT):
        for x in range(WIDTH):
            if x < third:
                pixels[x, y] = (255, 0, 0)
            elif x < third * 2:
                pixels[x, y] = (0, 255, 0)
            else:
                pixels[x, y] = (0, 0, 255)
    return image


def main() -> int:
    from PIL import Image

    OUT.mkdir(parents=True, exist_ok=True)
    base = make_marker()
    records = []

    def save(name: str, fmt: str, **kwargs) -> None:
        path = OUT / name
        base.save(path, format=fmt, **kwargs)
        records.append({
            "file": f"formats/{name}",
            "format": fmt,
            "width": WIDTH,
            "height": HEIGHT,
            "bytes": path.stat().st_size,
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "marker": "three vertical blocks: red | green | blue",
        })
        print(f"  {name:16s} {fmt:5s} {path.stat().st_size:6d} bytes")

    # Lossless: must decode EXACTLY.
    save("marker.png", "PNG", optimize=True)
    save("marker.bmp", "BMP")
    save("marker.tiff", "TIFF", compression="raw")
    # Lossy: colour may drift, but a channel swap is still unmistakable.
    save("marker.jpg", "JPEG", quality=100, subsampling=0)
    save("marker_q75.jpg", "JPEG", quality=75)
    save("marker.webp", "WEBP", lossless=True, quality=100)

    # Animated GIF: the legacy program used the FIRST frame, so frame 1 is the marker and
    # frame 2 is solid black.  A decoder that picks the wrong frame shows pure black.
    frames = [base, Image.new("RGB", (WIDTH, HEIGHT), (0, 0, 0))]
    gif_path = OUT / "animated.gif"
    frames[0].save(gif_path, format="GIF", save_all=True, append_images=frames[1:],
                   duration=100, loop=0)
    records.append({
        "file": "formats/animated.gif",
        "format": "GIF",
        "width": WIDTH,
        "height": HEIGHT,
        "frames": 2,
        "bytes": gif_path.stat().st_size,
        "sha256": hashlib.sha256(gif_path.read_bytes()).hexdigest(),
        "marker": "frame 1 = marker, frame 2 = black; legacy semantics take frame 1",
    })
    print(f"  {'animated.gif':16s} GIF   {gif_path.stat().st_size:6d} bytes (2 frames)")

    # A PNG with a real alpha channel: the transparent corner is a distinct value, so a
    # decoder that drops alpha shows it as opaque.
    rgba = base.convert("RGBA")
    rgba_pixels = rgba.load()
    for y in range(HEIGHT // 4):
        for x in range(WIDTH // 4):
            rgba_pixels[x, y] = (0, 0, 0, 0)
    alpha_path = OUT / "marker_alpha.png"
    rgba.save(alpha_path, format="PNG", optimize=True)
    records.append({
        "file": "formats/marker_alpha.png",
        "format": "PNG",
        "width": WIDTH,
        "height": HEIGHT,
        "bytes": alpha_path.stat().st_size,
        "sha256": hashlib.sha256(alpha_path.read_bytes()).hexdigest(),
        "marker": "marker plus a fully transparent top-left quadrant",
    })
    print(f"  {'marker_alpha.png':16s} PNG   {alpha_path.stat().st_size:6d} bytes (alpha)")

    # An odd width, which the splitter must halve as 47/48 rather than 48/48.
    odd = Image.new("RGB", (95, 64), (255, 0, 0))
    odd_path = OUT / "odd_width.png"
    odd.save(odd_path, format="PNG", optimize=True)
    records.append({
        "file": "formats/odd_width.png",
        "format": "PNG",
        "width": 95,
        "height": 64,
        "bytes": odd_path.stat().st_size,
        "sha256": hashlib.sha256(odd_path.read_bytes()).hexdigest(),
        "marker": "95x64 solid red; mid = 95 // 2 = 47, right half is one pixel wider",
    })
    print(f"  {'odd_width.png':16s} PNG   {odd_path.stat().st_size:6d} bytes (95px odd)")

    # Corrupt inputs: each must produce an explicit error, never a blank success.
    corrupt = {
        "corrupt_truncated.png": bytes([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0]),
        "corrupt_zero.jpg": b"",
        "corrupt_header.tiff": bytes([0x49, 0x49, 0x2A, 0x00]),
        "corrupt_garbage.bmp": b"not-bmp-at-all",
        "corrupt_riff.webp": b"RIFF\x00\x00\x00\x00WEBP",
    }
    for name, payload in corrupt.items():
        path = OUT / name
        path.write_bytes(payload)
        records.append({
            "file": f"formats/{name}",
            "format": "corrupt",
            "bytes": path.stat().st_size,
            "sha256": hashlib.sha256(payload).hexdigest(),
            "expected": "explicit error, never a blank image",
        })
        print(f"  {name:22s} corrupt {len(payload):5d} bytes")

    manifest = {
        "generatedBy": "tools/make_test_fixtures.py",
        "purpose": (
            "Distributable inputs for the 05 §2 image-format matrix. Every image carries the "
            "same red|green|blue marker so a decoder channel swap is unmistakable."
        ),
        "fixtures": records,
    }
    MANIFEST.write_text(json.dumps(manifest, indent=1, ensure_ascii=False), encoding="utf-8")
    print(f"\nwrote {MANIFEST} ({len(records)} fixtures)")
    print("FIXTURES_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
