#!/usr/bin/env python3
"""Extract golden cover geometry from the legacy cover engine.

Runs the real ``cover_engine.render_cover`` from the read-only reference copy and
records canvas/unfold/region sizes for 288 combinations of canvas paper, book
paper, book orientation, flap, spine width, puzzle mode and double export.  No
images are supplied, so the recorded geometry depends only on the settings -- which
is exactly what the native planner computes.

Usage (from the repository root):

    python tools/gen_golden_cover.py
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tests" / "reference"))

CANVAS_PAPERS = ["A4", "A3"]
BOOK_PAPERS = ["A4", "A3", "B5"]
ORIENTATIONS = ["landscape", "portrait"]
FLAPS = [True, False]
SPINES = [0.0, 10.0, 25.5]
PUZZLE = [False, True]
DOUBLE = [False, True]
DPI = 300


def main() -> int:
    import cover_engine

    cases = []
    for canvas_paper in CANVAS_PAPERS:
        for book_paper in BOOK_PAPERS:
            for orient in ORIENTATIONS:
                for flap in FLAPS:
                    for spine in SPINES:
                        for puzzle in PUZZLE:
                            for double in DOUBLE:
                                settings = {
                                    "canvas_paper": canvas_paper,
                                    "book_paper": book_paper,
                                    "book_orientation": orient,
                                    "show_flap": flap,
                                    "spine_width": spine,
                                    "dpi": DPI,
                                    "puzzle_mode": puzzle,
                                    # double export only takes effect in puzzle mode
                                    "double_export": double,
                                    "crop_marks": False,
                                    "guides": False,
                                    "spine_color": "#cccccc",
                                }
                                result = cover_engine.render_cover(settings, {}, None)
                                sizes = result["sizes"]
                                cases.append(
                                    {
                                        "id": (
                                            f"{canvas_paper}|{book_paper}|{orient}"
                                            f"|flap{int(flap)}|spine{spine}"
                                            f"|puzzle{int(puzzle)}|dbl{int(double)}"
                                        ),
                                        "canvasPaper": canvas_paper,
                                        "bookPaper": book_paper,
                                        "orient": orient,
                                        "showFlap": flap,
                                        "spine": spine,
                                        "puzzle": puzzle,
                                        "doubleExport": double,
                                        "sizes": {
                                            key: (round(value, 6) if isinstance(value, float) else value)
                                            for key, value in sizes.items()
                                        },
                                        "coverSize": [result["cover"].width, result["cover"].height],
                                        "pageSizes": [
                                            [page.width, page.height] for page in result["pages"]
                                        ],
                                        "canvasSize": [
                                            result["canvas"].width,
                                            result["canvas"].height,
                                        ],
                                    }
                                )
                                for key in ("canvas", "cover"):
                                    try:
                                        result[key].close()
                                    except Exception:
                                        pass
                                for page in result["pages"]:
                                    try:
                                        page.close()
                                    except Exception:
                                        pass
                                try:
                                    result["cover"].close()
                                except Exception:
                                    pass
                                try:
                                    result["preview_image"].close()
                                except Exception:
                                    pass

    output = ROOT / "tests" / "fixtures" / "golden" / "cover.json"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(
        json.dumps(
            {
                "generatedBy": "tools/gen_golden_cover.py",
                "source": "cover_engine.render_cover",
                "cases": cases,
            },
            ensure_ascii=False,
            indent=1,
        ),
        encoding="utf-8",
    )
    print(f"wrote {output}")
    print(f"  cases: {len(cases)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
