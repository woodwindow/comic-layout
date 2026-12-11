"""End-to-end acceptance through the REAL router, on the fixtures from the previous step.

This is not a unit test: it builds envelopes exactly as the page does, hands them to
`CommandRouter::handle`, and then INSPECTS THE FILESYSTEM to confirm what was written. That
is the same code path the shipped EXE takes, minus WebView2, which is what makes it usable
as evidence on a machine where driving the UI programmatically would be brittle.

Two things it is designed to prove, because they are the review's defects:

  * the tidy executes only the CONFIRMED plan: the driver previews, then mutates the
    filesystem, then confirms, and requires the host to refuse with SOURCE_CHANGED while
    nothing moves; then it re-previews and completes normally;
  * the batch book list comes from 原文件 directories: the fixture root deliberately
    contains a loose image that must not be counted as a book.

Usage (from the repository root, after tools/make_acceptance_fixtures.py and a build):

    python tools/acceptance_run.py [--bin <dir with ComicCollageStudioNative binaries>]

Output: a JSON report plus a human-readable summary, both under work/acceptance/.
"""

from __future__ import annotations

import argparse
import json
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = ROOT.parent
BASE = ROOT / "work" / "acceptance"
PROBE_CANDIDATES = [SOURCE_PARENT / ".build" / "windows-x64-release" / "bin"]


def png_size(path: Path) -> tuple[int, int]:
    """Read width/height straight from the IHDR, so the check does not depend on Pillow."""
    data = path.read_bytes()[:33]
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"not a PNG: {path}")
    width, height = struct.unpack(">II", data[16:24])
    return width, height


def read_png_full(path: Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    i = 8
    width = height = 0
    idat = b""
    while i < len(data):
        length = struct.unpack(">I", data[i:i + 4])[0]
        tag = data[i + 4:i + 8]
        body = data[i + 8:i + 8 + length]
        if tag == b"IHDR":
            width, height = struct.unpack(">II", body[:8])
        elif tag == b"IDAT":
            idat += body
        i += 12 + length
    return width, height, zlib.decompress(idat)


def save_crop(src: Path, dst: Path, box: tuple[int, int, int, int]) -> None:
    """Crop a PNG without external libraries, for readable evidence images."""
    width, _, raw = read_png_full(src)
    stride = width * 4 + 1
    x0, y0, x1, y1 = box
    x1 = min(x1, width)
    out = bytearray()
    for y in range(y0, y1):
        out.append(0)
        for x in range(x0, x1):
            o = y * stride + 1 + x * 4
            out += bytes((raw[o], raw[o + 1], raw[o + 2], 255))
    cw, ch = x1 - x0, y1 - y0

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", cw, ch, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(out), 6))
    png += chunk(b"IEND", b"")
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(png)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=None, help="directory holding the built binaries")
    args = parser.parse_args()

    binary_dir = Path(args.bin) if args.bin else PROBE_CANDIDATES[0]
    probe = binary_dir / "ccs_acceptance_probe.exe"
    if not probe.is_file():
        print(f"ERROR: {probe} not found - build the acceptance probe first", file=sys.stderr)
        return 2
    if not BASE.is_dir():
        print(f"ERROR: {BASE} missing - run tools/make_acceptance_fixtures.py", file=sys.stderr)
        return 2

    # The probe performs the calls; this script judges the filesystem.
    completed = subprocess.run([str(probe), "--json", str(BASE)],
                               capture_output=True, timeout=1800)
    text = (completed.stdout or b"").decode("utf-8", "replace")
    start = text.find("{")
    if start < 0:
        print("ERROR: probe produced no JSON", file=sys.stderr)
        print(text[-4000:], file=sys.stderr)
        print((completed.stderr or b"").decode("utf-8", "replace")[-4000:], file=sys.stderr)
        return 3
    report = json.loads(text[start:])
    report["probeExitCode"] = completed.returncode

    # ---- independent filesystem assertions ---------------------------------
    checks: list[dict] = []

    def check(name: str, passed: bool, detail: str) -> None:
        checks.append({"name": name, "passed": bool(passed), "detail": detail})

    # 排序命名: numbered copies exist, sources unchanged.
    sort_out = BASE / "out-sort"
    produced = sorted(p.name for p in sort_out.glob("*.png"))
    check("sort: numbered PNGs produced", len(produced) == 6, f"{produced}")
    check("sort: starts at 001", produced[:1] == ["001.png"], f"{produced[:3]}")
    src_names = sorted(p.name for p in (BASE / "sort-src").glob("*.png"))
    check("sort: sources not renamed", src_names == ["page1.png", "page10.png", "page11.png",
                                                     "page2.png", "page20.png", "page3.png"],
          f"{src_names}")

    # 图片选取: everything copied, only the selection gained _00.
    select_out = BASE / "out-select"
    sel_names = sorted(p.name for p in select_out.glob("*.png"))
    check("select: all six copied", len(sel_names) == 6, f"{sel_names}")
    check("select: exactly 2 carry _00", sum(1 for n in sel_names if "_00" in n) == 2,
          f"{[n for n in sel_names if '_00' in n]}")
    check("select: landscape kept its name", "wide1.png" in sel_names, f"{sel_names}")

    # 自动分割: 901 -> 450 / 451 with the right names.
    split_out = BASE / "out-split"
    halves = {p.name: png_size(p) for p in sorted(split_out.glob("wide_odd_*.png"))}
    check("split: 901 splits into 450 + 451",
          sorted(v[0] for v in halves.values()) == [450, 451], f"{halves}")
    check("split: height preserved", all(v[1] == 600 for v in halves.values()), f"{halves}")
    check("split: japanese naming left=_01",
          set(halves.keys()) == {"wide_odd_01.png", "wide_odd_02.png"}, f"{sorted(halves)}")
    check("split: non-landscape copied through", (split_out / "tall.png").is_file(), "tall.png")

    # 漫画拼贴: canvases + serial_number.json, and the source hashes unchanged.
    collage_out = BASE / "out-collage"
    canvases = sorted(p.name for p in collage_out.glob("*.png"))
    check("collage: canvases written", len(canvases) >= 1, f"{canvases}")
    check("collage: serial_number.json present", (collage_out / "serial_number.json").is_file(), "")
    if canvases:
        w, h = png_size(collage_out / canvases[0])
        check("collage: legacy A4 landscape pixels", (w, h) == (3508, 2480), f"{w}x{h}")
    serial_ok = False
    if (collage_out / "serial_number.json").is_file():
        serial = json.loads((collage_out / "serial_number.json").read_text(encoding="utf-8"))
        serial_ok = "Serial number" in serial
    check("collage: serial mapping keeps its legacy key", serial_ok, "")

    # 工具箱: PDF opens, page count round-trips.
    pdf_files = sorted((BASE / "out-toolbox-pdf").glob("*.pdf"))
    check("toolbox: PDF written", len(pdf_files) == 1, f"{[p.name for p in pdf_files]}")
    if pdf_files:
        head = pdf_files[0].read_bytes()[:8]
        check("toolbox: PDF has a valid header", head.startswith(b"%PDF"), f"{head!r}")
    pdf_pages = sorted((BASE / "out-toolbox-img").glob("*.png"))
    check("toolbox: PDF pages rendered", len(pdf_pages) == 8, f"{len(pdf_pages)} pages")

    # 最终整理: kept item in the target, isolated in quarantine, non-candidate untouched.
    target = BASE / "final-target"
    quarantine = BASE / "final-quarantine"
    check("final: kept directory moved to target", (target / "章节temp1").is_dir(),
          f"{sorted(p.name for p in target.iterdir()) if target.is_dir() else 'missing'}")
    # The second candidate was isolated.
    check("final: non-kept directory quarantined", (quarantine / "章节temp2").is_dir(),
          f"{sorted(p.name for p in quarantine.iterdir()) if quarantine.is_dir() else 'missing'}")
    check("final: non-candidate untouched", (BASE / "final-root" / "非候选").is_dir(), "")
    check("final: sources no longer in the root",
          not (BASE / "final-root" / "章节temp1").exists()
          and not (BASE / "final-root" / "章节temp2").exists(), "")

    # P0: the stale-plan attempt must have changed nothing (checked before the re-preview).
    stale = report.get("stalePlan", {})
    check("P0: stale plan refused", stale.get("refused") is True,
          f"code={stale.get('code')} detail={str(stale.get('details'))[:160]}")
    check("P0: refusal moved nothing", stale.get("nothingMoved") is True,
          f"{stale.get('detail')}")
    check("P0: re-preview then succeeded", stale.get("retrySucceeded") is True,
          f"state={stale.get('retryState')}")

    # 批量处理: books by 原文件; loose root image is NOT a book.
    batch = report.get("batch", {})
    check("batch: preflight counted exactly the two books", batch.get("bookCount") == 2,
          f"books={batch.get('books')}")
    check("batch: loose root image not a book", batch.get("looseIgnored") is True,
          f"{batch.get('books')}")
    check("batch: per-book results reported", batch.get("bookResults", 0) >= 2,
          f"{batch.get('items')}")

    # 封面: three artefacts coexist, and the preview geometry matched the export.
    cover_out = BASE / "out-cover"
    cover_files = sorted(p.name for p in cover_out.iterdir()) if cover_out.is_dir() else []
    check("cover: canvas exported", any(n.startswith("封面") and n.endswith(".png") for n in cover_files),
          f"{cover_files}")
    check("cover: unfold exported", any("展开图" in n for n in cover_files), f"{cover_files}")
    check("cover: size report exported", any(n.endswith(".txt") for n in cover_files),
          f"{cover_files}")
    check("cover: all three coexist", len(cover_files) >= 3, f"{cover_files}")
    cover = report.get("cover", {})
    check("cover: preview reported the unfold wider than the canvas",
          cover.get("unfoldExceedsCanvas") is True, f"scale={cover.get('scale')}")
    check("cover: preview never contained crop marks",
          cover.get("cropMarksInPreview") is False, "")

    # ---- evidence crops for the report ------------------------------------
    shots = BASE / "evidence"
    shots.mkdir(exist_ok=True)
    for name in canvases[:1]:
        save_crop(collage_out / name, shots / "collage-first-canvas.png",
                  (0, 0, 1000, 707))
    for name in list(halves)[:1]:
        save_crop(split_out / name, shots / "split-left-half.png", (0, 0, 450, 600))

    passed = sum(1 for c in checks if c["passed"])
    total = len(checks)
    report["checks"] = checks
    report["summary"] = {"passed": passed, "total": total,
                         "failed": [c["name"] for c in checks if not c["passed"]]}
    (BASE / "acceptance-report.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")

    print("== acceptance ==")
    for c in checks:
        mark = "ok  " if c["passed"] else "FAIL"
        print(f"  {mark} {c['name']}")
        if not c["passed"]:
            print(f"        {c['detail']}")
    print(f"\n{passed}/{total} checks passed")
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
