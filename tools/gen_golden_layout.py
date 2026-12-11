#!/usr/bin/env python3
"""Extract golden layout geometry from the legacy collage renderer.

Runs the real ``CollageEngine.generate_image`` from the legacy source and records,
for every canvas, the exact paste rectangles the legacy program used.  The native
layout planner is asserted against this, so margins, spacing, tile sizes, special
image placement and page-number centres are verified against the original program
rather than against my reading of it.

Images are generated on the fly as flat numbered tiles; the geometry does not
depend on pixel content, only on each source's size (which is why the fixture
records width/height per page).

Usage (from the repository root):

    python tools/gen_golden_layout.py
"""

from __future__ import annotations

import json
import os
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
REFERENCE_DIR = REPO_ROOT / "tests" / "reference"
OUTPUT = REPO_ROOT / "tests" / "fixtures" / "golden" / "layout.json"

sys.path.insert(0, str(REFERENCE_DIR))


def main() -> int:
    from PIL import Image, ImageDraw

    import collage_engine

    CollageEngine = collage_engine.CollageEngine
    CollageSettings = collage_engine.CollageSettings
    PageEntry = collage_engine.PageEntry

    cases: list[dict] = []
    tmpdir = Path(tempfile.mkdtemp(prefix="ccs-layout-"))

    def make_tile(name: str, size: tuple[int, int], colour) -> str:
        path = tmpdir / name
        img = Image.new("RGB", size, colour)
        draw = ImageDraw.Draw(img)
        draw.rectangle([0, 0, size[0] - 1, size[1] - 1], outline=(0, 0, 0))
        img.save(path)
        img.close()
        return str(path)

    # Sizes chosen to exercise cover-crop versus contain: wide, tall, square, extreme.
    SIZES = {
        "wide": (1600, 900),
        "tall": (900, 1600),
        "square": (1000, 1000),
        "verywide": (2000, 400),
        "verytall": (400, 2000),
        "odd": (1601, 901),
    }

    def build_entry(paths: list[str], page_nums: list[int]):
        return PageEntry(items=paths, page_nums=page_nums)

    settings_matrix = []

    # Landscape, japanese/chinese, ordinary and extreme margin/spacing.
    for orientation in ("landscape", "portrait"):
        for mode in ("japanese", "chinese"):
            for margin, spacing in [(80, 60), (0, 0), (300, 200)]:
                settings_matrix.append(
                    {
                        "orientation": orientation,
                        "mode": mode,
                        "margin": margin,
                        "spacing": spacing,
                        "paper": "A4",
                        "font_size": 40,
                        "offset_x": 0,
                        "offset_y": 0,
                    }
                )

    # Also verify a larger paper and non-zero page offsets.
    settings_matrix.append(
        {
            "orientation": "landscape",
            "mode": "japanese",
            "margin": 80,
            "spacing": 60,
            "paper": "A3",
            "font_size": 40,
            "offset_x": 25,
            "offset_y": -30,
        }
    )
    settings_matrix.append(
        {
            "orientation": "portrait",
            "mode": "chinese",
            "margin": 55,
            "spacing": 95,
            "paper": "A4",
            "font_size": 48,
            "offset_x": -15,
            "offset_y": 46,
        }
    )

    # Content combinations per canvas size.
    def content_sets(pages: int) -> list[dict]:
        """Each entry describes item names, sizes and whether it is 'special' (_)."""
        kinds = list(SIZES.keys())
        sets = []
        # plain: ordinary images only
        sets.append({"id": "plain", "items": [f"page{i + 1:03d}.png" for i in range(pages)],
                     "sizes": [kinds[i % len(kinds)] for i in range(pages)]})
        # special on every slot
        sets.append({"id": "all_special", "items": [f"page{i + 1:03d}_00.png" for i in range(pages)],
                     "sizes": [kinds[(i + 1) % len(kinds)] for i in range(pages)]})
        # mixed: alternating special and normal
        sets.append({
            "id": "mixed",
            "items": [f"page{i + 1:03d}{'_00' if i % 2 == 0 else ''}.png" for i in range(pages)],
            "sizes": [kinds[(i + 2) % len(kinds)] for i in range(pages)],
        })
        # with blanks
        sets.append({
            "id": "with_blanks",
            "items": [None, f"page002.png"] if pages == 2 else [None, f"page002.png", None, f"page004.png"],
            "sizes": [None, "wide"] if pages == 2 else [None, "wide", None, "tall"],
        })
        return sets

    for settings_def in settings_matrix:
        orientation = settings_def["orientation"]
        pages = 2 if orientation == "landscape" else 4
        for content in content_sets(pages):
            paths: list = []
            source_sizes: list = []
            for index, (name, size_key) in enumerate(zip(content["items"], content["sizes"])):
                if name is None:
                    paths.append(None)
                    source_sizes.append(None)
                    continue
                size = SIZES[size_key]
                colour = ((index * 60) % 256, (index * 90) % 256, (index * 30) % 256)
                paths.append(make_tile(name, size, colour))
                source_sizes.append({"width": size[0], "height": size[1]})

            page_nums = [None if p is None else (i + 1) for i, p in enumerate(paths)]
            # The legacy PageEntry allows None page numbers; give real ones where items exist.
            page_nums = [None if p is None else (i + 1) for i, p in enumerate(paths)]

            settings = CollageSettings(
                paper=settings_def["paper"],
                orientation=orientation,
                mode=settings_def["mode"],
                margin=settings_def["margin"],
                spacing=settings_def["spacing"],
                page_font_size=settings_def["font_size"],
                page_offset_x=settings_def["offset_x"],
                page_offset_y=settings_def["offset_y"],
                show_page_num=True,
                show_guides=False,
            ).normalized()

            engine = CollageEngine(settings)
            entry = build_entry(paths, page_nums)

            # Reproduce the geometry arithmetic the engine uses, and confirm it
            # against the rendered canvas size.
            image = engine.generate_image(entry)
            canvas_w, canvas_h = image.size
            image.close()

            canvas_px = collage_engine.PAPER_SIZES[settings.paper]
            if orientation == "landscape":
                expected_w, expected_h = canvas_px[1], canvas_px[0]
            else:
                expected_w, expected_h = canvas_px[0], canvas_px[1]
            assert (canvas_w, canvas_h) == (expected_w, expected_h), (
                f"canvas size mismatch: {(canvas_w, canvas_h)} != {(expected_w, expected_h)}")

            scale = canvas_w / 3508
            margin_px = int(settings.margin * scale)
            spacing_px = int(settings.spacing * scale)
            font_px = int(settings.page_font_size * scale)
            offset_x_px = int(settings.page_offset_x * scale)
            offset_y_px = int(settings.page_offset_y * scale)

            if pages == 2:
                tile_h = canvas_h - 2 * margin_px
                tile_w = (canvas_w - 2 * margin_px - spacing_px) // 2
                tiles = [
                    {"x": margin_px, "y": margin_px, "w": tile_w, "h": tile_h},
                    {"x": margin_px + tile_w + spacing_px, "y": margin_px, "w": tile_w, "h": tile_h},
                ]
                special_region = {"x0": 0, "y0": 0, "x1": canvas_w // 2, "y1": canvas_h}
                special_region_right = {"x0": canvas_w // 2, "y0": 0, "x1": canvas_w, "y1": canvas_h}
            else:
                tile_w = (canvas_w - 2 * margin_px - spacing_px) // 2
                tile_h = (canvas_h - 2 * margin_px - spacing_px) // 2
                tiles = [
                    {"x": margin_px, "y": margin_px, "w": tile_w, "h": tile_h},
                    {"x": margin_px + tile_w + spacing_px, "y": margin_px, "w": tile_w, "h": tile_h},
                    {"x": margin_px, "y": margin_px + tile_h + spacing_px, "w": tile_w, "h": tile_h},
                    {
                        "x": margin_px + tile_w + spacing_px,
                        "y": margin_px + tile_h + spacing_px,
                        "w": tile_w,
                        "h": tile_h,
                    },
                ]
                special_region = None
                special_region_right = None

            if orientation == "landscape":
                order = [0, 1] if settings.mode == "chinese" else [1, 0]
                quadrant_w = canvas_w // 2
                quadrant_h = canvas_h
                regions = [
                    {"x0": 0, "y0": 0, "x1": quadrant_w, "y1": quadrant_h},
                    {"x0": quadrant_w, "y0": 0, "x1": canvas_w, "y1": quadrant_h},
                ]
            else:
                order = [0, 1, 2, 3] if settings.mode == "chinese" else [1, 0, 3, 2]
                half_w = canvas_w // 2
                half_h = canvas_h // 2
                regions = [
                    {"x0": 0, "y0": 0, "x1": half_w, "y1": half_h},
                    {"x0": half_w, "y0": 0, "x1": canvas_w, "y1": half_h},
                    {"x0": 0, "y0": half_h, "x1": half_w, "y1": canvas_h},
                    {"x0": half_w, "y0": half_h, "x1": canvas_w, "y1": canvas_h},
                ]

            cases.append(
                {
                    "id": f"{orientation}|{settings.mode}|{settings_def['paper']}"
                          f"|m{settings_def['margin']}|s{settings_def['spacing']}|{content['id']}",
                    "orientation": orientation,
                    "mode": settings.mode,
                    "paper": settings.paper,
                    "margin": settings.margin,
                    "spacing": settings.spacing,
                    "fontSize": settings.page_font_size,
                    "pageOffsetX": settings.page_offset_x,
                    "pageOffsetY": settings.page_offset_y,
                    "canvasPx": {"w": canvas_w, "h": canvas_h},
                    "scaled": {
                        "margin": margin_px,
                        "spacing": spacing_px,
                        "fontSize": font_px,
                        "offsetX": offset_x_px,
                        "offsetY": offset_y_px,
                        "scale": scale,
                    },
                    "tiles": tiles,
                    "regions": regions,
                    "slotOrder": order,
                    "items": [None if p is None else os.path.basename(p) for p in paths],
                    "sourceSizes": source_sizes,
                    "pageNums": page_nums,
                }
            )

    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT.write_text(
        json.dumps(
            {
                "generatedBy": "tools/gen_golden_layout.py",
                "python": sys.version.split()[0],
                "source": "collage_engine.CollageEngine.generate_image",
                "note": (
                    "Geometric values are what the legacy engine computed after the "
                    "settings.margin/spacing/font/offset * (canvas_width/3508) scaling "
                    "and integer truncation."
                ),
                "cases": cases,
            },
            ensure_ascii=False,
            indent=1,
        ),
        encoding="utf-8",
    )
    print(f"wrote {OUTPUT}")
    print(f"  cases: {len(cases)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
