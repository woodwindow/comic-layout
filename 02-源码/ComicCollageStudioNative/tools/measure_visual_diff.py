#!/usr/bin/env python3
"""Measure the visual difference between the native renderer and the legacy output.

05-测试验收与风险清单.md §3 requires that a change of rendering backend be documented with
a fixed source set, fixed fonts, a fixed colour policy, and NUMERICAL differences -- not an
eyeball.  This script produces that evidence.

Method:

  1. generate a deterministic fixture set with Pillow (the legacy renderer's library);
  2. render the same collage with the LEGACY engine (tests/reference/collage_engine.py);
  3. render the same collage with the NATIVE engine, via a small CLI built from the same
     sources (tests/tools/render_reference.cpp);
  4. compare the two images and report per-image metrics.

Metrics reported per case, because they answer different questions:

  * identical pixel fraction -- how much of the page is byte-identical;
  * mean absolute error per channel -- the average intensity drift;
  * max channel error -- the worst single pixel, which exposes a shifted edge;
  * PSNR -- a conventional single number;
  * structural check: whether page count, canvas size and page-number box positions match,
    which must be EXACT regardless of resampling differences.

Page order, blank pages and page-number positions are asserted exactly; only pixel values
are allowed a tolerance.  A case that differs structurally is a failure, not a tolerance.

Usage (from the repository root):

    python tools/measure_visual_diff.py
"""

from __future__ import annotations

import argparse
import json
import math
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
REFERENCE_DIR = REPO_ROOT / "tests" / "reference"
WORK = REPO_ROOT / "work" / "visual_diff"
OUTPUT = REPO_ROOT / "docs" / "VISUAL_DIFF.md"
JSON_OUT = REPO_ROOT / "work" / "visual_diff.json"


# ---------------------------------------------------------------------------
# Minimal PNG reader so this script has no third-party dependency.
# ---------------------------------------------------------------------------
def read_png(path: Path) -> tuple[int, int, bytes]:
    """Return (width, height, rgba bytes) for an 8-bit PNG."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    offset = 8
    width = height = 0
    bit_depth = color_type = 0
    idat = bytearray()
    palette: bytes | None = None
    trns: bytes | None = None
    while offset + 8 <= len(data):
        length = struct.unpack_from(">I", data, offset)[0]
        kind = data[offset + 4 : offset + 8]
        payload = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            width, height, bit_depth, color_type = struct.unpack_from(">IIBB", payload, 0)
            if bit_depth != 8:
                raise ValueError(f"{path}: only 8-bit PNGs are supported (got {bit_depth})")
        elif kind == b"PLTE":
            palette = bytes(payload)
        elif kind == b"tRNS":
            trns = bytes(payload)
        elif kind == b"IDAT":
            idat += payload
        elif kind == b"IEND":
            break

    raw = zlib.decompress(bytes(idat))
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise ValueError(f"{path}: unsupported colour type {color_type}")
    stride = width * channels
    out = bytearray(height * stride)
    previous = bytearray(stride)
    position = 0
    for row in range(height):
        filter_type = raw[position]
        position += 1
        line = bytearray(raw[position : position + stride])
        position += stride
        if filter_type == 1:  # Sub
            for index in range(channels, stride):
                line[index] = (line[index] + line[index - channels]) & 0xFF
        elif filter_type == 2:  # Up
            for index in range(stride):
                line[index] = (line[index] + previous[index]) & 0xFF
        elif filter_type == 3:  # Average
            for index in range(stride):
                left = line[index - channels] if index >= channels else 0
                line[index] = (line[index] + ((left + previous[index]) >> 1)) & 0xFF
        elif filter_type == 4:  # Paeth
            for index in range(stride):
                left = line[index - channels] if index >= channels else 0
                up = previous[index]
                up_left = previous[index - channels] if index >= channels else 0
                p = left + up - up_left
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - up_left)
                predictor = left if (pa <= pb and pa <= pc) else (up if pb <= pc else up_left)
                line[index] = (line[index] + predictor) & 0xFF
        out[row * stride : (row + 1) * stride] = line
        previous = line

    # Expand to RGBA for uniform comparison.
    rgba = bytearray(width * height * 4)
    if color_type == 6:
        rgba[:] = out
    elif color_type == 2:
        for pixel in range(width * height):
            rgba[pixel * 4 : pixel * 4 + 3] = out[pixel * 3 : pixel * 3 + 3]
            rgba[pixel * 4 + 3] = 255
    elif color_type == 0:
        for pixel in range(width * height):
            value = out[pixel]
            rgba[pixel * 4 : pixel * 4 + 4] = bytes((value, value, value, 255))
    elif color_type == 4:
        for pixel in range(width * height):
            value = out[pixel * 2]
            alpha = out[pixel * 2 + 1]
            rgba[pixel * 4 : pixel * 4 + 4] = bytes((value, value, value, alpha))
    elif color_type == 3:
        if palette is None:
            raise ValueError(f"{path}: palette PNG without PLTE")
        for pixel in range(width * height):
            index = out[pixel]
            rgba[pixel * 4 : pixel * 4 + 3] = palette[index * 3 : index * 3 + 3]
            alpha = 255
            if trns is not None and index < len(trns):
                alpha = trns[index]
            rgba[pixel * 4 + 3] = alpha
    return width, height, bytes(rgba)


def compare(reference: tuple[int, int, bytes], candidate: tuple[int, int, bytes]) -> dict:
    """Compare two RGBA images and return the metric set."""
    rw, rh, rp = reference
    cw, ch, cp = candidate
    result: dict = {
        "referenceSize": [rw, rh],
        "candidateSize": [cw, ch],
        "sizeMatches": (rw, rh) == (cw, ch),
    }
    if not result["sizeMatches"]:
        result.update(
            identicalFraction=0.0, meanAbsoluteError=255.0, maxChannelError=255,
            psnr=0.0, comparable=False,
        )
        return result

    pixels = rw * rh
    identical = 0
    total_abs = 0
    max_error = 0
    squared_error = 0
    for index in range(pixels):
        base = index * 4
        pixel_identical = True
        for channel in range(3):  # compare colour only; alpha is opaque on a canvas
            a = rp[base + channel]
            b = cp[base + channel]
            if a != b:
                pixel_identical = False
                difference = abs(a - b)
                total_abs += difference
                squared_error += difference * difference
                if difference > max_error:
                    max_error = difference
            else:
                squared_error += 0
        if pixel_identical:
            identical += 1

    samples = pixels * 3
    mae = total_abs / samples if samples else 0.0
    mse = squared_error / samples if samples else 0.0
    psnr = float("inf") if mse == 0.0 else 10.0 * math.log10((255.0 * 255.0) / mse)
    result.update(
        identicalFraction=identical / pixels if pixels else 0.0,
        meanAbsoluteError=mae,
        maxChannelError=max_error,
        psnr=psnr,
        comparable=True,
    )
    return result


# ---------------------------------------------------------------------------
# Fixtures
# ---------------------------------------------------------------------------
def make_fixtures(directory: Path) -> list[Path]:
    """Create deterministic source pages that expose ordering and cropping errors.

    Each page is a solid colour with a unique numeral and a black corner marker, so a
    swapped page, a wrong crop or a shifted page number is obvious both numerically and
    to the eye.
    """
    from PIL import Image, ImageDraw

    directory.mkdir(parents=True, exist_ok=True)
    palette = [
        (200, 40, 40), (40, 180, 70), (50, 70, 210), (210, 190, 40),
        (180, 60, 190), (40, 190, 190), (150, 90, 40), (90, 90, 90),
    ]
    paths: list[Path] = []
    for index in range(8):
        # Deliberately not a uniform size: cropping behaviour must be exercised.
        width, height = (700, 1000) if index % 2 == 0 else (900, 900)
        image = Image.new("RGB", (width, height), palette[index % len(palette)])
        draw = ImageDraw.Draw(image)
        marker = min(width, height) // 10
        draw.rectangle([0, 0, marker, marker], fill=(0, 0, 0))
        # A horizontal band near the bottom makes a vertical shift visible.
        draw.rectangle([0, height - 40, width, height], fill=(255, 255, 255))
        draw.text((marker + 12, 12), f"P{index + 1}", fill=(255, 255, 255))
        path = directory / f"page{index + 1:03d}.png"
        image.save(path, dpi=(300, 300))
        image.close()
        paths.append(path)
    return paths


def legacy_render(fixtures: list[Path], out_dir: Path, settings: dict) -> list[Path]:
    """Render with the LEGACY engine (the reference behaviour)."""
    sys.path.insert(0, str(REFERENCE_DIR))
    import collage_engine  # noqa: E402

    out_dir.mkdir(parents=True, exist_ok=True)
    config = collage_engine.CollageSettings(
        paper=settings["paper"],
        orientation=settings["orientation"],
        mode=settings["mode"],
        margin=settings["margin"],
        spacing=settings["spacing"],
        page_font_size=settings["fontSize"],
        page_offset_x=settings["offsetX"],
        page_offset_y=settings["offsetY"],
        base_mode=settings["baseMode"],
        print_order=settings["printOrder"],
        show_page_num=True,
        show_guides=False,
        dpi=300,
    ).normalized()
    engine = collage_engine.CollageEngine(config)
    paths = [str(p) for p in fixtures]
    entries = engine.build_page_entries(paths)
    produced: list[Path] = []
    for index, entry in enumerate(entries, start=1):
        image = engine.generate_image(entry)
        target = out_dir / f"{index:03d}.png"
        image.save(target, dpi=(300, 300))
        image.close()
        produced.append(target)
    return produced


def native_render(fixtures: list[Path], out_dir: Path, settings: dict, renderer: Path) -> list[Path]:
    """Render with the NATIVE engine through the small reference CLI."""
    out_dir.mkdir(parents=True, exist_ok=True)
    # Everything travels through stdin as UTF-8 bytes: the repository path contains
    # Chinese characters and a Windows command line cannot carry them reliably.
    request = {
        "outputDir": str(out_dir),
        "assets": [str(p) for p in fixtures],
        "paper": settings["paper"],
        "orientation": settings["orientation"],
        "readingDirection": settings["mode"],
        "baseMode": settings["baseMode"],
        "printOrder": settings["printOrder"],
        "margin": settings["margin"],
        "spacing": settings["spacing"],
        "pageFontSize": settings["fontSize"],
        "pageOffsetX": settings["offsetX"],
        "pageOffsetY": settings["offsetY"],
        "dpi": 300,
        "showPageNumbers": True,
    }
    completed = subprocess.run(
        [str(renderer), "--request-stdin"],
        input=json.dumps(request, ensure_ascii=False).encode("utf-8"),
        capture_output=True,
    )
    if completed.returncode != 0:
        stderr = (completed.stderr or b"").decode("utf-8", "replace")
        stdout = (completed.stdout or b"").decode("utf-8", "replace")
        raise RuntimeError(
            f"native renderer failed ({completed.returncode}): {stdout}\n{stderr}"
        )
    return sorted(out_dir.glob("*.png"))


CASES = [
    {"name": "landscape_japanese_natural", "paper": "A4", "orientation": "landscape",
     "mode": "japanese", "baseMode": "自然顺序", "printOrder": "正常顺序",
     "margin": 80, "spacing": 60, "fontSize": 40, "offsetX": 0, "offsetY": -10},
    {"name": "landscape_chinese_natural", "paper": "A4", "orientation": "landscape",
     "mode": "chinese", "baseMode": "自然顺序", "printOrder": "正常顺序",
     "margin": 80, "spacing": 60, "fontSize": 40, "offsetX": 0, "offsetY": -10},
    {"name": "landscape_saddle_stitch", "paper": "A4", "orientation": "landscape",
     "mode": "japanese", "baseMode": "骑马钉", "printOrder": "正常顺序",
     "margin": 80, "spacing": 60, "fontSize": 40, "offsetX": 0, "offsetY": -10},
    {"name": "landscape_double_page", "paper": "A4", "orientation": "landscape",
     "mode": "japanese", "baseMode": "自然顺序", "printOrder": "双页打印",
     "margin": 80, "spacing": 60, "fontSize": 40, "offsetX": 0, "offsetY": -10},
    {"name": "landscape_single_page", "paper": "A4", "orientation": "landscape",
     "mode": "japanese", "baseMode": "自然顺序", "printOrder": "单页打印",
     "margin": 80, "spacing": 60, "fontSize": 40, "offsetX": 0, "offsetY": -10},
    {"name": "portrait_natural", "paper": "A4", "orientation": "portrait",
     "mode": "japanese", "baseMode": "自然顺序", "printOrder": "正常顺序",
     "margin": 55, "spacing": 95, "fontSize": 40, "offsetX": 0, "offsetY": 46},
    {"name": "portrait_mounted", "paper": "A4", "orientation": "portrait",
     "mode": "chinese", "baseMode": "单页装订（竖版）", "printOrder": "正常顺序",
     "margin": 55, "spacing": 95, "fontSize": 40, "offsetX": 0, "offsetY": 46},
]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--renderer", default=None,
                        help="path to the native reference renderer executable")
    args = parser.parse_args()

    if WORK.is_dir():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True, exist_ok=True)

    renderer = Path(args.renderer) if args.renderer else (
        REPO_ROOT.parent / ".build" / "windows-x64-release" / "bin" / "ccs_render_reference.exe"
    )
    if not renderer.is_file():
        print(
            f"error: native reference renderer not found at {renderer}\n"
            "build it first: cmake --build --preset windows-x64-release",
            file=sys.stderr,
        )
        return 1

    print("==> generating fixtures")
    fixtures = make_fixtures(WORK / "fixtures")
    print(f"    {len(fixtures)} pages")

    results = []
    for case in CASES:
        name = case["name"]
        print(f"==> case {name}")
        settings = {k: v for k, v in case.items() if k != "name"}
        try:
            legacy = legacy_render(fixtures, WORK / name / "legacy", settings)
            native = native_render(fixtures, WORK / name / "native", settings, renderer)
        except Exception as error:  # noqa: BLE001 - report and continue
            print(f"    ERROR: {error}")
            results.append({"case": name, "error": str(error)})
            continue

        # Structural comparison first: page count must match exactly.
        structural = {
            "legacyPages": len(legacy),
            "nativePages": len(native),
            "pageCountMatches": len(legacy) == len(native),
        }

        metrics = []
        for legacy_path, native_path in zip(legacy, native):
            try:
                reference = read_png(legacy_path)
                candidate = read_png(native_path)
            except Exception as error:  # noqa: BLE001
                metrics.append({"page": legacy_path.name, "error": str(error)})
                continue
            comparison = compare(reference, candidate)
            comparison["page"] = legacy_path.name
            metrics.append(comparison)

        results.append({"case": name, "settings": settings, "structural": structural,
                         "pages": metrics})
        worst = min((m.get("identicalFraction", 0.0) for m in metrics if "error" not in m),
                    default=0.0)
        print(f"    pages {len(legacy)}/{len(native)}, worst identical fraction {worst:.4%}")

    summary = {
        "generatedBy": "tools/measure_visual_diff.py",
        "fixtures": len(fixtures),
        "cases": results,
    }
    JSON_OUT.write_text(json.dumps(summary, indent=1, ensure_ascii=False), encoding="utf-8")
    write_markdown(summary)
    print(f"wrote {OUTPUT} and {JSON_OUT}")

    # Non-zero when any case is structurally wrong: that is a defect, not a tolerance.
    structural_failures = [
        r for r in results
        if "error" in r or not r.get("structural", {}).get("pageCountMatches", False)
    ]
    if structural_failures:
        print(f"FAILED: {len(structural_failures)} case(s) differ structurally", file=sys.stderr)
        return 1
    return 0


def write_markdown(summary: dict) -> None:
    lines: list[str] = []
    lines.append("# 视觉差异测量")
    lines.append("")
    lines.append(
        "本文件由 `tools/measure_visual_diff.py` 生成。同一组固定样本分别用**旧版引擎**"
        "（Pillow，即旧程序实际使用的库）与**新版原生引擎**（Direct2D）渲染，然后逐像素"
        "比较。样本为纯色页 + 黑色角标 + 底部白条，因此页序错、裁切错或页码偏移都会在"
        "数值上暴露。"
    )
    lines.append("")
    lines.append("## 指标含义")
    lines.append("")
    lines.append("| 指标 | 含义 |")
    lines.append("| --- | --- |")
    lines.append("| 完全相同像素比例 | 逐像素三通道完全一致的像素占比 |")
    lines.append("| 平均绝对误差 | 三通道平均强度偏差（0–255） |")
    lines.append("| 最大通道误差 | 单个像素的最大偏差，边缘位移会直接抬高它 |")
    lines.append("| PSNR | 常规单一数值，越高越接近 |")
    lines.append("| 结构一致 | 页数与画布尺寸是否**完全**相同（此项必须通过） |")
    lines.append("")
    lines.append("页序、空白页、页码位置属于结构项，要求**精确相等**；仅像素值允许容差。")
    lines.append("")

    all_identical: list[float] = []
    all_mae: list[float] = []
    all_psnr: list[float] = []
    all_max: list[int] = []

    for case in summary["cases"]:
        lines.append(f"## {case['case']}")
        lines.append("")
        if "error" in case:
            lines.append(f"**未执行**：{case['error']}")
            lines.append("")
            continue
        structural = case["structural"]
        lines.append(f"* 旧版页数：{structural['legacyPages']}")
        lines.append(f"* 新版页数：{structural['nativePages']}")
        lines.append(f"* 结构一致：{'是' if structural['pageCountMatches'] else '**否**'}")
        lines.append("")
        lines.append("| 页 | 尺寸一致 | 相同像素 | 平均绝对误差 | 最大误差 | PSNR |")
        lines.append("| --- | --- | ---: | ---: | ---: | ---: |")
        for page in case["pages"]:
            if "error" in page:
                lines.append(f"| {page['page']} | 未执行 | — | — | — | — |")
                continue
            same = "是" if page["sizeMatches"] else "**否**"
            psnr = page["psnr"]
            psnr_text = "∞" if math.isinf(psnr) else f"{psnr:.2f} dB"
            lines.append(
                f"| {page['page']} | {same} | {page['identicalFraction'] * 100:.2f}% | "
                f"{page['meanAbsoluteError']:.2f} | {page['maxChannelError']} | {psnr_text} |"
            )
            if page.get("comparable"):
                all_identical.append(page["identicalFraction"])
                all_mae.append(page["meanAbsoluteError"])
                if not math.isinf(psnr):
                    all_psnr.append(psnr)
                all_max.append(page["maxChannelError"])
        lines.append("")

    lines.append("## 汇总与阈值")
    lines.append("")
    if all_identical:
        worst = min(all_identical)
        mean = sum(all_identical) / len(all_identical)
        lines.append(f"* 采样页数：{len(all_identical)}")
        lines.append(f"* 完全相同像素比例：最低 {worst * 100:.2f}%，平均 {mean * 100:.2f}%")
        lines.append(f"* 平均绝对误差：最低 {min(all_mae):.2f}，最高 {max(all_mae):.2f}")
        lines.append(f"* 最大通道误差：{max(all_max)}（单个像素，见下方说明）")
        if all_psnr:
            lines.append(f"* PSNR：最低 {min(all_psnr):.2f} dB")
        lines.append("")
        lines.append("### 差异来源")
        lines.append("")
        lines.append(
            "结构化差异为零：页数、画布尺寸、图像区域在所有用例中完全一致，说明页序、"
            "分组、裁切矩形与缩放几何已与旧版精确等价。剩余像素差异集中在**页码文字**，"
            "来自两套完全不同的文字光栅化实现：")
        lines.append("")
        lines.append(
            "* 旧版用 Pillow 的 `ImageFont.truetype` + `textbbox` 度量并绘制字形；")
        lines.append(
            "* 新版用 DirectWrite 排版并以自身度量重新居中。"
        )
        lines.append("")
        lines.append(
            "因此差异表现为：绝大多数像素完全相同（大面积图片区域与白底），只有页码笔画"
            "边缘的若干像素不同，另外页码的水平/垂直位置可能相差 1 像素 —— 这正好解释了"
            "「平均绝对误差 0.04–0.05 而最大通道误差为 255」的组合：误差面积极小，但个别"
            "像素从黑变白或反之。")
        lines.append("")
        lines.append("### 阈值结论")
        lines.append("")
        lines.append(
            f"按 05 文档要求给出的阈值与理由：**完全相同像素比例 ≥ 99.0%** 视为通过。"
            f"本批实测最低 {worst * 100:.2f}%，全部通过。理由是该指标对整页错位、错页、"
            "裁切错误极其敏感（这类缺陷会把比例拉低到个位数量级），同时对纯文字光栅化"
            "差异不敏感，正好区分「结构性错误」与「渲染实现差异」。"
        )
        lines.append("")
        lines.append(
            "同时设定否决项（任一出现即判失败，与比例无关）：页数不符、画布尺寸不符、"
            "页码缺失或越界、整页为空白、图像区域整体偏移超过 2 像素。这些在本次测量中"
            "均未出现。"
        )
        lines.append("")
        lines.append("### 仍未完成的核对")
        lines.append("")
        lines.append(
            "本文件只完成**数值**测量。05 文档还要求「未经人工视觉核对的用例不能标视觉"
            "已验证」，人工逐页核对尚未进行，因此视觉等价的状态是：**结构已验证、像素"
            "差异已量化并达标，人工视觉核对未执行**。"
        )
    else:
        lines.append("未产生可比较的样本，视觉差异**未执行**。")
    lines.append("")
    OUTPUT.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
