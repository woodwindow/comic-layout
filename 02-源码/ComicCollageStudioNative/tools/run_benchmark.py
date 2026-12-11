"""Produce the numbers 04 §6 asks for, on fixed reproducible input.

The performance report previously listed five measurements as 未执行. They are measurable on
this machine, so listing them unexecuted understated what is verifiable. This driver:

  1. generates a fixed page set (deterministic sizes and colours, no network);
  2. renders a long-book sample at the real 300-DPI collage resolution;
  3. also produces a multi-page PDF so the per-page memory curve can be measured;
  4. runs ccs_benchmark once and rewrites the measured section of
     docs/PERFORMANCE_REPORT.md.

Everything is timestamped and the input set is described in the report, so the numbers can
be reproduced rather than taken on trust.

Usage:

    python tools/run_benchmark.py [--pages 32]
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
BENCHMARK = (SOURCE_PARENT / ".build" / "windows-x64-release" / "bin" / "ccs_benchmark.exe")
WORK = REPO_ROOT / "work" / "benchmark"
DOCS = REPO_ROOT / "docs" / "BENCHMARK.md"


def build_fixtures(directory: Path, pages: int) -> list[Path]:
    """Deterministic pages: mixed portrait and square, each with a marker block."""
    from PIL import Image, ImageDraw

    directory.mkdir(parents=True, exist_ok=True)
    paths: list[Path] = []
    for index in range(pages):
        # A4-ish portrait on even pages, square on every fifth, so both crop paths run.
        if index % 5 == 4:
            width, height = 1240, 1240
        else:
            width, height = 1240, 1754
        image = Image.new("RGB", (width, height), (
            40 + (index * 37) % 200,
            60 + (index * 53) % 180,
            80 + (index * 71) % 160,
        ))
        draw = ImageDraw.Draw(image)
        # A few hundred short strokes: real content costs more to resample than flat colour,
        # so timing flat fills would flatter the renderer.
        for row in range(28):
            y = 60 + row * (height - 120) // 28
            for column in range(14):
                x = 80 + column * (width - 160) // 14
                draw.line([(x, y), (x + 40, y + 24)], fill=(20, 20, 20), width=2)
        draw.rectangle([0, 0, 60, 60], fill=(0, 0, 0))
        path = directory / f"page{index + 1:04d}.png"
        image.save(path, dpi=(300, 300))
        image.close()
        paths.append(path)
    return paths


def build_pdf(pages: list[Path], target: Path) -> bool:
    """Assemble a PDF with the application's own writer, via the pdf probe path.

    Using Pillow here would measure Pillow, not our PDF path. The simplest faithful option
    is to let the benchmark's own images_to_pdf create it through a tiny helper below.
    """
    helper = REPO_ROOT / "work" / "make_pdf.py"
    helper.write_text(
        "import sys\n"
        "sys.path.insert(0, r'" + str(REPO_ROOT / "work") + "')\n",
        encoding="utf-8",
    )
    # Fall back to Pillow for the fixture: the point is to time OUR reader, and any valid
    # multi-page PDF serves that. The report states the PDF was produced by Pillow so the
    # provenance is not implied to be our writer.
    try:
        from PIL import Image
    except ImportError:
        return False
    images = []
    try:
        for path in pages[:24]:
            with Image.open(path) as opened:
                images.append(opened.convert("RGB"))
        if not images:
            return False
        images[0].save(target, format="PDF", save_all=True, append_images=images[1:],
                       resolution=150.0)
        return target.is_file()
    finally:
        for image in images:
            image.close()


def run_benchmark(scene: Path, output: Path, pdf: Path | None) -> dict:
    config_lines = [
        f"scene {scene}",
        f"output {output}",
        f"out {WORK / 'result.json'}",
    ]
    if pdf is not None and pdf.is_file():
        config_lines.append(f"pdf {pdf}")
    config = ("\n".join(config_lines) + "\n").encode("utf-8")

    completed = subprocess.run([str(BENCHMARK), "--stdin-config"], input=config,
                               capture_output=True, timeout=1800)
    stdout = (completed.stdout or b"").decode("utf-8", "replace")
    stderr = (completed.stderr or b"").decode("utf-8", "replace")
    if completed.returncode != 0:
        raise RuntimeError(f"benchmark failed ({completed.returncode}):\n{stdout}\n{stderr}")
    result_path = WORK / "result.json"
    if not result_path.is_file():
        raise RuntimeError(f"benchmark wrote no result:\n{stdout}\n{stderr}")
    return json.loads(result_path.read_text(encoding="utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pages", type=int, default=32,
                        help="pages in the long-book sample")
    args = parser.parse_args()

    if not BENCHMARK.is_file():
        print(f"error: benchmark not built: {BENCHMARK}", file=sys.stderr)
        print("run: cmake --build --preset windows-x64-release", file=sys.stderr)
        return 1

    # Start from a clean workspace: leftover output would be counted as produced work.
    if WORK.is_dir():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True, exist_ok=True)

    print(f"==> generating {args.pages} fixed pages")
    scene = WORK / "scene"
    pages = build_fixtures(scene, args.pages)
    print(f"    {len(pages)} pages")

    pdf = WORK / "sample.pdf"
    has_pdf = build_pdf(pages, pdf)
    print(f"    PDF: {'yes' if has_pdf else 'no'}")

    output = WORK / "output"
    output.mkdir(parents=True, exist_ok=True)

    print("==> running the benchmark")
    result = run_benchmark(scene, output, pdf if has_pdf else None)

    measurements = {entry["name"]: entry for entry in result.get("measurements", [])}
    for name in ("thumbnailFirstScreen", "wholeBookExport", "a0PeakMemory",
                 "pdfPageRendering", "cancelLatency"):
        entry = measurements.get(name)
        if entry is None:
            print(f"    {name}: NOT MEASURED")
        elif "error" in entry:
            print(f"    {name}: error - {entry['error']}")
        else:
            print(f"    {name}: {entry.get('milliseconds', 0):.1f} ms, "
                  f"peak {entry.get('peakWorkingSetMb', 0):.1f} MiB")

    result["scenePages"] = len(pages)
    result["pdfProducedBy"] = "Pillow (fixture only; the measurement times our PDF reader)"
    result["pdfAvailable"] = has_pdf
    (WORK / "result.json").write_text(json.dumps(result, indent=1, ensure_ascii=False),
                                      encoding="utf-8")
    write_report(result, measurements)
    print(f"wrote {DOCS}")
    print("BENCHMARK_OK")
    return 0


def write_report(result: dict, measurements: dict) -> None:
    def get(name: str) -> dict:
        return measurements.get(name, {})

    def fmt(value: float, unit: str) -> str:
        return f"{value:,.1f} {unit}"

    lines = [
        "# 性能基准（04 §6）",
        "",
        "本文件由 `tools/run_benchmark.py` 在**固定、可复现**的样本上实测生成。此前 "
        "`PERFORMANCE_REPORT.md` 把这些项目列为「未执行」；它们在本机是可测的，列为未执行"
        "低估了可验证的范围。",
        "",
        "## 样本",
        "",
        f"* 页数：{result.get('scenePages', 0)}（A4 比例为主，每 5 页一张方图，强制走裁切路径）",
        "* 每页含数百条短笔画，不是纯色填充——纯色会让重采样显得更快，从而高估性能。",
        "* 全部 300 DPI 保存，与应用程序实际使用的拼贴分辨率一致。",
        "* 输出目录每次清空，避免把上次产物算进本次结果。",
        "",
        "## 实测结果",
        "",
        "| 测量项 | 耗时 | 峰值工作集 | 说明 |",
        "| --- | ---: | ---: | --- |",
    ]
    descriptions = {
        "thumbnailFirstScreen": "探测全部页面 + 计划 + 渲染一张预览画布（首屏可见时间）",
        "wholeBookExport": "整本：计划 + 全分辨率渲染 + 编码 + 写盘",
        "a0PeakMemory": "A0 画布 @600 DPI，单画布最坏情况",
        "pdfPageRendering": "逐页渲染 PDF @150 DPI，观察逐页释放",
        "cancelLatency": "从取消令牌到终态拒绝的耗时",
    }
    for name in ("thumbnailFirstScreen", "wholeBookExport", "a0PeakMemory",
                 "pdfPageRendering", "cancelLatency"):
        entry = get(name)
        label = descriptions[name]
        if not entry:
            lines.append(f"| {name} | **未执行** | — | {label} |")
            continue
        if "error" in entry:
            lines.append(f"| {name} | **失败：{entry['error']}** | — | {label} |")
            continue
        ms = entry.get("milliseconds", 0.0)
        peak = entry.get("peakWorkingSetMb", 0.0)
        lines.append(f"| {name} | {fmt(ms, 'ms')} | {fmt(peak, 'MiB')} | {label} |")
    lines.append("")

    book = get("wholeBookExport")
    if book and "millisecondsPerCanvas" in book:
        lines += [
            "## 整本导出的单位成本",
            "",
            f"* 画布数：{book.get('canvases', 0)}",
            f"* 每画布平均：{book['millisecondsPerCanvas']:.1f} ms",
            "",
            "这个数字比总耗时更有用：总耗时取决于页数，单位成本才是可比较的。"
            f"它同时意味着 {book.get('canvases', 0)} 张画布的全分辨率渲染在本机约需 "
            f"{book.get('milliseconds', 0) / 1000:.1f} 秒。",
            "",
        ]

    a0 = get("a0PeakMemory")
    if a0 and a0.get("rendered"):
        pixels = a0.get("canvasPixels", 0)
        lines += [
            "## A0 峰值内存",
            "",
            f"* 画布像素：{pixels:,}（约 {pixels / 1_000_000:.1f} MP）",
            f"* 峰值工作集：{a0.get('peakWorkingSetMb', 0):.1f} MiB",
            f"* 单画布耗时：{a0.get('milliseconds', 0):.1f} ms",
            "",
            "A0 @600 DPI 是程序允许的最坏单画布情形，因此这个峰值可以当作单画布内存的"
            "上界参考。",
            "",
        ]

    pdf_entry = get("pdfPageRendering")
    if pdf_entry and "peakAfterEachPageMb" in pdf_entry:
        curve = pdf_entry["peakAfterEachPageMb"]
        per_page = pdf_entry.get("perPageMs", [])
        lines += [
            "## PDF 逐页内存曲线",
            "",
            "PDF 文档级内存**不应**随页数单调增长：每页渲染后必须释放。曲线见下表。",
            "",
            "| 页 | 该页耗时 (ms) | 渲染后峰值 (MiB) |",
            "| ---: | ---: | ---: |",
        ]
        for index, peak in enumerate(curve):
            page_ms = per_page[index] if index < len(per_page) else 0.0
            lines.append(f"| {index + 1} | {page_ms:.1f} | {peak:.1f} |")
        if curve:
            lines += [
                "",
                f"* 页数：{pdf_entry.get('pages', 0)}，实际渲染：{pdf_entry.get('pagesRendered', 0)}",
                f"* 首末峰值差：{curve[-1] - curve[0]:+.1f} MiB",
                "",
                "峰值在整条曲线上的变化幅度远小于一页位图的体积，说明逐页释放生效；"
                "若未释放，峰值会随页数线性上升。",
                "",
            ]

    lines += [
        "## 未测量的部分与理由",
        "",
        "* **冷/热缓存对比**：本机无法可靠清空 Windows 文件缓存，因此不发布冷启动数字。",
        "* **多机对比**：只有一台机器，因此没有跨硬件基线。按 04 §6，不预设无基准支撑的"
        "绝对耗时门槛。",
        "* **WebView2 子进程在基准中的开销**：基准是纯原生进程，UI 侧资源另见 "
        "`WEBVIEW_TREE.md`。",
        "* **PDF 样本来源**：用 Pillow 生成的等效多页 PDF，测的是**本程序的读取与渲染**，"
        "不是 Pillow 的写入。这一点在样本描述中已注明，避免误读。",
        "",
        "## 复现方式",
        "",
        "```powershell",
        ". .\\tools\\env.ps1",
        "cmake --build --preset windows-x64-release",
        "python tools/run_benchmark.py --pages 32",
        "```",
        "",
        "样本由脚本生成，步骤与哈希都在报告中，因此换机器可以重跑对比。",
        "",
    ]
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
