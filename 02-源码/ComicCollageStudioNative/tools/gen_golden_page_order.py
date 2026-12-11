#!/usr/bin/env python3
"""Extract golden page-order samples from the legacy collage engine.

This drives the *real* ``collage_engine.CollageEngine.build_page_entries`` from
the legacy source tree (imported from a read-only reference copy under
``tests/reference``) and dumps the result as JSON.  The C++ implementation is
then asserted against that JSON, so page order is verified against the original
program rather than against my reading of it.

The legacy module imports Pillow and utils, but ``build_page_entries`` itself
never touches the image stack, so no images are needed.  ``utils`` computes
``PAPER_SIZES`` and ``CONFIG_PATH`` at import time; we import it from the copied
reference directory so it cannot write back into the original folder.

Usage (from the repository root):

    python tools/gen_golden_page_order.py
"""

from __future__ import annotations

import json
import os
import sys
import types
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
REFERENCE_DIR = REPO_ROOT / "tests" / "reference"
OUTPUT = REPO_ROOT / "tests" / "fixtures" / "golden" / "page_order.json"

# The orientations, binding modes and print orders the UI can produce.
ORIENTATIONS = ["landscape", "portrait"]
BASE_MODES = ["自然顺序", "骑马钉", "单页装订（竖版）"]
PRINT_ORDERS = ["正常顺序", "双页打印", "单页打印"]


def load_legacy_modules():
    """Import the legacy collage_engine from the read-only reference copy."""
    sys.path.insert(0, str(REFERENCE_DIR))
    import utils  # noqa: F401  (imported for its side effects: PAPER_SIZES)

    # collage_engine imports Pillow at module scope; that is fine here because we
    # only call build_page_entries, but importing PIL keeps parity in what the
    # legacy program resolves at import time.
    import collage_engine

    return collage_engine, utils


def make_names(count: int) -> list[str]:
    """Build synthetic names that look like the pages of one book.

    Names use a zero-padded numeric run so natural order matches numeric order,
    which keeps the expected sequence readable in the JSON.
    """
    return [f"page{index:03d}.png" for index in range(1, count + 1)]


def entries_to_json(entries) -> list[dict]:
    out = []
    for entry in entries:
        out.append(
            {
                "items": [None if item is None else os.path.basename(item) for item in entry.items],
                "pageNums": [None if n is None else n for n in entry.page_nums],
            }
        )
    return out


def main() -> int:
    collage_engine, _utils = load_legacy_modules()
    CollageEngine = collage_engine.CollageEngine
    CollageSettings = collage_engine.CollageSettings

    cases: list[dict] = []

    page_counts = [0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17]
    sheet_counts = [2, 3, 4, 5]
    fill_options = [True, False]

    total = 0
    skipped = 0

    for orientation in ORIENTATIONS:
        for base_mode in BASE_MODES:
            for print_order in PRINT_ORDERS:
                sheets_list = sheet_counts if base_mode == "骑马钉" else [4]
                for sheets in sheets_list:
                    for fill_blank in fill_options:
                        for count in page_counts:
                            settings = CollageSettings(
                                paper="A4",
                                orientation=orientation,
                                mode="japanese",
                                base_mode=base_mode,
                                print_order=print_order,
                                sheets_per_group=sheets,
                                fill_blank=fill_blank,
                            )
                            engine = CollageEngine(settings)
                            names = make_names(count)
                            paths = [str(Path("/virtual") / name) for name in names]
                            case = {
                                "id": (
                                    f"{orientation}|{base_mode}|{print_order}"
                                    f"|sheets={sheets}|fill={int(fill_blank)}|pages={count}"
                                ),
                                "orientation": orientation,
                                "baseMode": base_mode,
                                "printOrder": print_order,
                                "sheetsPerGroup": sheets,
                                "fillBlank": fill_blank,
                                "inputNames": names,
                            }
                            try:
                                entries = engine.build_page_entries(paths)
                            except Exception as exc:  # the legacy program raises here
                                case["error"] = f"{type(exc).__name__}: {exc}"
                                skipped += 1
                            else:
                                case["entries"] = entries_to_json(entries)
                                total += 1
                            cases.append(case)

    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "generatedBy": "tools/gen_golden_page_order.py",
        "python": sys.version.split()[0],
        "source": "collage_engine.CollageEngine.build_page_entries",
        "note": (
            "Item names are basenames; null means a blank page.  pageNums are the "
            "1-based input indexes the legacy program assigns before reordering."
        ),
        "cases": cases,
    }
    OUTPUT.write_text(json.dumps(payload, ensure_ascii=False, indent=1), encoding="utf-8")

    print(f"wrote {OUTPUT}")
    print(f"  cases with entries : {total}")
    print(f"  cases raising      : {skipped}")
    print(f"  total cases        : {len(cases)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
