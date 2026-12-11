"""Generate the application icon.

04 §3 requires an icon. The EXE had none, so it showed the generic Windows executable
icon in the taskbar and Explorer — a small thing that makes a shipped product look
unfinished.

The mark matches the in-app sidebar badge: a rounded square in the app's accent green with
"CC", which is what the UI already shows. Generating it here means the .ico is reproducible
from source rather than being an opaque committed binary.

Sizes are the standard Windows set: 16, 24, 32, 48, 64, 128 and 256 px. Small sizes are
drawn with a simplified mark because "CC" at 16 px becomes illegible mush.

Usage:

    python tools/make_icon.py

Writes native/host/resources/app.ico.
"""

from __future__ import annotations

import struct
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
OUT = REPO_ROOT / "native" / "host" / "resources" / "app.ico"

# The accent green from app.css, so the icon matches the running UI.
ACCENT = (34, 160, 90)
ACCENT_DARK = (24, 122, 68)
INK = (255, 255, 255)

SIZES = [16, 24, 32, 48, 64, 128, 256]


def draw(size: int):
    """Draw one icon at `size` px. Returns an RGBA Image."""
    from PIL import Image, ImageDraw, ImageFont

    # Supersample then downscale: GDI-style text at 16 px is unreadable otherwise.
    scale = 4 if size <= 64 else 1
    canvas_size = size * scale
    image = Image.new("RGBA", (canvas_size, canvas_size), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)

    # Rounded square background. The radius scales with the icon so the shape reads the
    # same at every size.
    radius = max(2, int(canvas_size * 0.22))
    margin = max(1, int(canvas_size * 0.04))
    draw.rounded_rectangle(
        [margin, margin, canvas_size - margin - 1, canvas_size - margin - 1],
        radius=radius,
        fill=ACCENT,
        outline=ACCENT_DARK,
        width=max(1, canvas_size // 48),
    )

    # "CC" — omitted below 24 px where it would be a smudge; a plain block reads better.
    if size >= 24:
        text = "CC"
        # Try the system UI font, fall back to the default bitmap font.
        font = None
        for candidate in ("segoeuib.ttf", "arialbd.ttf", "seguisb.ttf"):
            try:
                font = ImageFont.truetype(candidate, int(canvas_size * 0.46))
                break
            except OSError:
                continue
        if font is None:
            font = ImageFont.load_default()

        bounding = draw.textbbox((0, 0), text, font=font)
        text_width = bounding[2] - bounding[0]
        text_height = bounding[3] - bounding[1]
        draw.text(
            ((canvas_size - text_width) / 2 - bounding[0],
             (canvas_size - text_height) / 2 - bounding[1]),
            text,
            font=font,
            fill=INK,
        )
    else:
        # At 16 px: two stacked bars suggesting pages, which stays legible.
        bar_w = int(canvas_size * 0.16)
        gap = int(canvas_size * 0.10)
        total = bar_w * 2 + gap
        left = (canvas_size - total) // 2
        top = int(canvas_size * 0.30)
        bottom = canvas_size - top
        draw.rectangle([left, top, left + bar_w, bottom], fill=INK)
        draw.rectangle([left + bar_w + gap, top, left + total, bottom], fill=INK)

    if scale > 1:
        image = image.resize((size, size), Image.Resampling.LANCZOS)
    return image


def write_ico(images: list) -> bytes:
    """Assemble a multi-image .ico.

    Layout: ICONDIR (6 bytes) then one ICONDIRENTRY (16 bytes) per image, then the image
    payloads. For sizes above 48 px the payload is a PNG, which is what Windows expects
    for 256 and accepts for the rest; below that a BMP keeps compatibility with older
    shell code paths.
    """
    from PIL import Image

    payloads: list[tuple[int, int, bytes]] = []
    for image in images:
        size = image.width
        if size >= 128:
            import io as _io

            buffer = _io.BytesIO()
            image.save(buffer, format="PNG")
            payloads.append((size, size, buffer.getvalue()))
        else:
            # 32-bit BGRA DIB with a bottom-up rows order and a doubled height for the mask.
            pixels = image.convert("RGBA")
            width, height = pixels.size
            header = struct.pack(
                "<IiiHHIIiiII",
                40, width, height * 2, 1, 32, 0, width * height * 4, 0, 0, 0, 0,
            )
            rows = bytearray()
            for y in range(height - 1, -1, -1):
                for x in range(width):
                    r, g, b, a = pixels.getpixel((x, y))
                    rows += bytes((b, g, r, a))
            # AND mask: 1 bit per pixel, rounded up to 4-byte rows. All zero = use alpha.
            mask_row = ((width + 31) // 32) * 4
            mask = bytes(mask_row * height)
            payloads.append((width, height, header + bytes(rows) + mask))

    count = len(payloads)
    directory = struct.pack("<HHH", 0, 1, count)
    offset = 6 + 16 * count
    entries = bytearray()
    blobs = bytearray()
    for width, height, data in payloads:
        entries += struct.pack(
            "<BBBBHHII",
            0 if width >= 256 else width,
            0 if height >= 256 else height,
            0,        # palette colours
            0,        # reserved
            1,        # colour planes
            32,       # bits per pixel
            len(data),
            offset,
        )
        blobs += data
        offset += len(data)
    return directory + bytes(entries) + bytes(blobs)


def main() -> int:
    OUT.parent.mkdir(parents=True, exist_ok=True)
    images = [draw(size) for size in SIZES]
    data = write_ico(images)
    OUT.write_bytes(data)
    for image in images:
        image.close()
    print(f"wrote {OUT} ({len(data):,} bytes, {len(SIZES)} sizes)")
    print("ICON_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
