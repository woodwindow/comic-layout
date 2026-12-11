"""Build an isolated fixture tree for the acceptance run.

Everything here is synthetic but REAL: actual PNG files at actual sizes, written into a
fresh directory under `work/acceptance`, so a run that says "901 px became 450/451" is
checking real pixels rather than a mock.

Layout:

    acceptance/
      sort-src/          6 portrait pages, natural-order names, one odd width for splitting
      select-src/        4 portrait + 2 landscape, plus a deliberate _00 collision case
      split-src/         one 901x600 landscape (odd width) + one portrait to copy through
      collage-src/       8 pages, enough for a saddle-stitch group
      toolbox-pdf/       output dir for the image -> PDF run
      toolbox-img/       output dir for the PDF -> image run
      final-root/        two "temp" candidate dirs + one non-candidate
      final-target/      empty destination
      final-quarantine/  empty isolation destination
      batch-root/
        书A/原文件/      3 pages
        书B/原文件/      2 pages
        (loose image in the root, which must NOT become a book)
      cover-images/      left/right/spine images
      out-*/             empty output dirs

Usage:  python tools/make_acceptance_fixtures.py
"""

from __future__ import annotations

import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / "work" / "acceptance"


def write_png(path: Path, width: int, height: int, rgb: tuple[int, int, int]) -> None:
    """Write a real PNG with a vertical gradient, so a broken decoder is visible."""
    rows = bytearray()
    r, g, b = rgb
    for y in range(height):
        rows.append(0)  # filter: none
        shade = 40 + (y * 180 // max(1, height))
        for x in range(width):
            # A light vertical rule every 40 px makes page geometry visible in a thumbnail.
            line = (x % 40) == 0
            rows += bytes((
                min(255, r + shade + (20 if line else 0)),
                min(255, g + shade + (20 if line else 0)),
                min(255, b + shade + (20 if line else 0)),
                255,
            ))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(rows), 6))
    png += chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def main() -> int:
    if BASE.exists():
        import shutil
        shutil.rmtree(BASE)
    BASE.mkdir(parents=True)

    # ---- 排序命名: six portrait pages named out of natural order on disk.
    sort_src = BASE / "sort-src"
    for name, w, h in [("page10.png", 400, 600), ("page2.png", 400, 600),
                       ("page1.png", 400, 600), ("page20.png", 400, 600),
                       ("page3.png", 400, 600), ("page11.png", 400, 600)]:
        write_png(sort_src / name, w, h, (150, 140, 120))

    # ---- 图片选取: 4 portrait + 2 landscape.
    select_src = BASE / "select-src"
    for i in range(1, 5):
        write_png(select_src / f"v{i}.png", 360, 540, (140, 150, 160))
    write_png(select_src / "wide1.png", 700, 400, (160, 140, 130))
    write_png(select_src / "wide2.png", 640, 380, (130, 160, 140))

    # ---- 自动分割: the 901 px case the acceptance criteria name.
    split_src = BASE / "split-src"
    write_png(split_src / "wide_odd.png", 901, 600, (150, 150, 130))
    write_png(split_src / "tall.png", 500, 800, (130, 150, 150))

    # ---- 漫画拼贴: eight pages for a full saddle-stitch group.
    collage_src = BASE / "collage-src"
    for i in range(1, 9):
        write_png(collage_src / f"{i:03d}.png", 600, 900, (145, 135, 125 + i * 3))

    # ---- 最终整理: two candidates plus a non-candidate.
    root = BASE / "final-root"
    for name in ("章节temp1", "章节temp2"):
        write_png(root / name / "a.png", 60, 90, (120, 120, 120))
    write_png(root / "非候选" / "keep.png", 60, 90, (100, 100, 100))

    # ---- 批量处理: two books with 原文件, plus a loose root image.
    batch = BASE / "batch-root"
    for book, count in (("书A", 3), ("书B", 2)):
        for i in range(1, count + 1):
            write_png(batch / book / "原文件" / f"{i:03d}.png", 500, 700, (140, 130, 120))
    write_png(batch / "loose.png", 300, 400, (110, 110, 110))

    # ---- 封面: three region images at very different aspect ratios.
    cover = BASE / "cover-images"
    write_png(cover / "left.png", 800, 1120, (150, 145, 130))
    write_png(cover / "right.png", 800, 1120, (130, 145, 150))
    write_png(cover / "spine.png", 120, 1120, (120, 130, 140))

    # ---- empty output directories.
    for name in ("out-sort", "out-select", "out-split", "out-collage", "out-toolbox-pdf",
                 "out-toolbox-img", "out-cover", "final-target", "final-quarantine"):
        (BASE / name).mkdir(parents=True, exist_ok=True)

    total = sum(1 for _ in BASE.rglob("*") if _.is_file())
    print(f"fixtures written under {BASE} ({total} files)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
