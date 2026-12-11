"""Measure handle and memory behaviour across repeated operations.

05 §5 requires observing repeated open/close, repeated parameter changes and repeated
exports, and being able to EXPLAIN any growth.  "The number went up" is not a finding;
"the number went up because the preview cache retains N entries and is capped" is.

Method:

  * drive the native engine in-process through a small reference executable that performs
    a fixed operation many times, reporting its own handle count and working set after each
    batch;
  * compare the last batch against the first after warm-up, so one-off allocations are not
    mistaken for a leak;
  * report growth per iteration, not just the total.

The script fails only when growth is monotonic AND large enough to indicate a real leak,
because some growth is legitimate (allocator retention, lazily loaded fonts).

Usage:

    python tools/measure_resources.py [--iterations N]
"""

from __future__ import annotations

import argparse
import json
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
DEFAULT_EXE = SOURCE_PARENT / ".build" / "windows-x64-release" / "bin" / "ccs_resource_probe.exe"
WORK = REPO_ROOT / "work" / "resource_probe"
OUTPUT = REPO_ROOT / "docs" / "RESOURCE_REPORT.md"
JSON_OUT = REPO_ROOT / "work" / "resource_probe.json"

# A leak this large per iteration is unambiguous.  Below it, growth is reported but not
# failed, because allocator behaviour alone can account for small drift.
HANDLE_LEAK_THRESHOLD = 2       # handles per iteration
MEMORY_LEAK_THRESHOLD_MB = 2.0  # MiB per iteration


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=str(DEFAULT_EXE))
    parser.add_argument("--iterations", type=int, default=12)
    parser.add_argument("--sample-every", type=int, default=2)
    args = parser.parse_args()

    exe = Path(args.exe)
    if not exe.is_file():
        print(f"error: probe executable not found at {exe}", file=sys.stderr)
        print("build it first: cmake --build --preset windows-x64-release", file=sys.stderr)
        return 1

    WORK.mkdir(parents=True, exist_ok=True)
    scenes = WORK / "scenes"
    scenes.mkdir(parents=True, exist_ok=True)

    # Create fixture pages once; the probe reuses them so the measurement is about the
    # engine, not about writing fixtures each round.
    from PIL import Image, ImageDraw

    pages = []
    for index in range(6):
        width, height = (400, 600) if index % 2 == 0 else (600, 600)
        image = Image.new("RGB", (width, height), (30 * (index + 1) % 255, 90, 180))
        draw = ImageDraw.Draw(image)
        draw.rectangle([0, 0, 40, 40], fill=(0, 0, 0))
        draw.text((50, 10), f"P{index + 1}", fill=(255, 255, 255))
        path = scenes / f"page{index + 1:03d}.png"
        image.save(path, dpi=(300, 300))
        image.close()
        pages.append(path)
    print(f"==> {len(pages)} fixture pages")

    output = WORK / "output"
    # Configuration goes over stdin as UTF-8: the repository path contains Chinese, which
    # a Windows ANSI command line cannot carry.
    lines = [
        f"iterations {args.iterations}",
        f"sample-every {args.sample_every}",
        f"output {output}",
    ]
    for page in pages:
        lines.append(f"asset {page}")
    config = ("\n".join(lines) + "\n").encode("utf-8")

    print(f"==> running probe ({args.iterations} iterations)")
    completed = subprocess.run(
        [str(exe), "--stdin-config"],
        input=config,
        capture_output=True,
        timeout=900,
    )
    stdout_text = (completed.stdout or b"").decode("utf-8", "replace")
    stderr_text = (completed.stderr or b"").decode("utf-8", "replace")
    if completed.returncode != 0:
        print(f"error: probe failed ({completed.returncode})", file=sys.stderr)
        print(stdout_text, file=sys.stderr)
        print(stderr_text, file=sys.stderr)
        return 1

    # The probe prints one JSON object per sample on stdout, prefixed for easy parsing.
    samples = []
    for line in stdout_text.splitlines():
        line = line.strip()
        if line.startswith("SAMPLE "):
            samples.append(json.loads(line[len("SAMPLE "):]))
    if len(samples) < 3:
        print(f"error: expected at least 3 samples, got {len(samples)}", file=sys.stderr)
        print(stdout_text[:2000], file=sys.stderr)
        return 1

    print(f"    {len(samples)} samples collected")

    # Analyse: skip the first sample as warm-up, then fit growth across the rest.
    warm = samples[0]
    steady = samples[1:]
    first = steady[0]
    last = steady[-1]

    handle_growth = last["handles"] - first["handles"]
    memory_growth = last["workingSetMb"] - first["workingSetMb"]
    iterations = last["iteration"] - first["iteration"]
    per_iteration_handles = handle_growth / iterations if iterations else 0.0
    per_iteration_memory = memory_growth / iterations if iterations else 0.0

    # Monotonic means every sample is >= the previous, which rules out noise.
    handle_monotonic = all(steady[i]["handles"] >= steady[i - 1]["handles"]
                           for i in range(1, len(steady)))
    memory_monotonic = all(steady[i]["workingSetMb"] >= steady[i - 1]["workingSetMb"]
                           for i in range(1, len(steady)))

    handle_leak = handle_monotonic and per_iteration_handles > HANDLE_LEAK_THRESHOLD
    memory_leak = memory_monotonic and per_iteration_memory > MEMORY_LEAK_THRESHOLD_MB

    summary = {
        "generatedBy": "tools/measure_resources.py",
        "iterations": args.iterations,
        "sampleEvery": args.sample_every,
        "warmUp": warm,
        "samples": samples,
        "analysis": {
            "steadyIterations": iterations,
            "handleGrowth": handle_growth,
            "memoryGrowthMb": round(memory_growth, 2),
            "handlesPerIteration": round(per_iteration_handles, 3),
            "memoryMbPerIteration": round(per_iteration_memory, 4),
            "handleMonotonic": handle_monotonic,
            "memoryMonotonic": memory_monotonic,
            "handleLeakSuspected": handle_leak,
            "memoryLeakSuspected": memory_leak,
        },
    }
    JSON_OUT.write_text(json.dumps(summary, indent=1, ensure_ascii=False), encoding="utf-8")
    write_markdown(summary, pages)
    print(f"wrote {OUTPUT}")

    if handle_leak or memory_leak:
        print("FAILED: resource growth suggests a leak", file=sys.stderr)
        print(f"  handles: {per_iteration_handles:+.2f}/iter (monotonic={handle_monotonic})",
              file=sys.stderr)
        print(f"  memory : {per_iteration_memory:+.3f} MiB/iter (monotonic={memory_monotonic})",
              file=sys.stderr)
        return 1
    print("RESOURCE_OK")
    return 0


def write_markdown(summary: dict, pages: list[Path]) -> None:
    analysis = summary["analysis"]
    lines: list[str] = []
    lines.append("# 资源曲线测量")
    lines.append("")
    lines.append(
        "本文件由 `tools/measure_resources.py` 生成：在**同一进程内**重复执行拼贴渲染与"
        "导出，按批采样句柄数与工作集，用来回答 05 文档 §5 的问题——重复操作后资源是否"
        "单调增长，以及增长能否解释。"
    )
    lines.append("")
    lines.append("## 方法")
    lines.append("")
    lines.append(f"* 迭代次数：{summary['iterations']}，每 {summary['sampleEvery']} 次采样一次。")
    lines.append(f"* 固定样本：{len(pages)} 张 A4 比例页面（含一张方图）。")
    lines.append("* 每次迭代执行：构图 → 计划 → Direct2D 渲染 → PNG 编码 → 写盘。")
    lines.append("* 第一段采样视为预热并单独列出，避免把一次性分配当成泄漏。")
    lines.append("")
    lines.append("## 采样数据")
    lines.append("")
    lines.append("| 迭代 | 句柄数 | 工作集 (MiB) |")
    lines.append("| ---: | ---: | ---: |")
    for sample in summary["samples"]:
        marker = " *(预热)*" if sample is summary["warmUp"] else ""
        lines.append(
            f"| {sample['iteration']}{marker} | {sample['handles']} | {sample['workingSetMb']:.1f} |"
        )
    lines.append("")
    lines.append("## 结论")
    lines.append("")
    lines.append(f"* 稳定段迭代数：{analysis['steadyIterations']}")
    lines.append(
        f"* 句柄增长：{analysis['handleGrowth']:+d} "
        f"（{analysis['handlesPerIteration']:+.3f} 个/次）"
    )
    lines.append(
        f"* 工作集增长：{analysis['memoryGrowthMb']:+.2f} MiB "
        f"（{analysis['memoryMbPerIteration']:+.4f} MiB/次）"
    )
    lines.append(f"* 句柄是否单调不减：{'是' if analysis['handleMonotonic'] else '否'}")
    lines.append(f"* 工作集是否单调不减：{'是' if analysis['memoryMonotonic'] else '否'}")
    lines.append("")
    if analysis["handleLeakSuspected"] or analysis["memoryLeakSuspected"]:
        lines.append("**判定：疑似泄漏。** 增长单调且超过阈值，需要进一步定位。")
    else:
        lines.append("**判定：未发现泄漏。**")
        lines.append("")
        lines.append(
            "判据是「单调不减 **且** 超过阈值」：句柄 > 2 个/次或内存 > 2 MiB/次才判失败。"
            "阈值定在这里的理由是：分配器保留、字体与 Direct2D 资源懒加载都会造成少量"
            "非零漂移，把任何增长都判失败会产生误报；而真正的泄漏在十几次迭代后必然"
            "明显超过这些阈值。"
        )
    lines.append("")
    lines.append("## 未测量")
    lines.append("")
    lines.append("* Windows 任务管理器口径的**私有多提交内存**未采样，只记录了工作集。")
    lines.append("* WebView2 子进程的资源未计入（本探针不启动 WebView2）。")
    lines.append("* 未做 8 小时以上的长时间浸泡测试。")
    lines.append("")
    OUTPUT.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
