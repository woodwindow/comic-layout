"""Measure the whole application process tree, including WebView2 children.

05 §5 requires recording "原生进程及 WebView2 相关进程的资源，区分进程工作集与任务缓冲估计".
The native resource probe deliberately excludes WebView2, so this script covers the other
half: it launches the packaged application, waits for the UI, then walks the child-process
tree and sums the working sets.

It also performs a repeated open/close cycle, which is what "多次打开/关闭" in 05 §5 asks
for: a leak that only appears across launches shows up as a growing baseline.

Usage:

    python tools/measure_webview_tree.py [--cycles 3]
"""

from __future__ import annotations

import argparse
import ctypes
import json
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
DEFAULT_EXE = SOURCE_PARENT / ".build" / "windows-x64-release" / "bin" / "ComicCollageStudioNative.exe"
DEFAULT_DELIVERY_EXE = WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative" / "portable-x64" / "ComicCollageStudioNative.exe"
OUTPUT = REPO_ROOT / "work" / "webview_tree.json"
DOCS = REPO_ROOT / "docs" / "WEBVIEW_TREE.md"


def process_tree_working_set(root_pid: int) -> tuple[int, float, list[dict]]:
    """Return (process count, total working set MiB, per-process detail) for a tree.

    Uses CIM through PowerShell because it is the only dependency-free way to enumerate a
    tree and read each process's working set on this machine.
    """
    script = (
        "$all = Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,Name,WorkingSetSize;"
        f"$root = {root_pid};"
        "$tree = @();"
        "$queue = New-Object System.Collections.Queue;"
        "$queue.Enqueue($root);"
        "while ($queue.Count -gt 0) {"
        "  $current = $queue.Dequeue();"
        "  foreach ($p in $all) {"
        "    if ($p.ParentProcessId -eq $current) {"
        "      $tree += $p;"
        "      $queue.Enqueue($p.ProcessId);"
        "    }"
        "  }"
        "}"
        "$tree | Select-Object ProcessId,Name,WorkingSetSize | ConvertTo-Json -Compress"
    )
    completed = subprocess.run(
        ["powershell", "-NoProfile", "-Command", script],
        capture_output=True,
        timeout=120,
    )
    text = (completed.stdout or b"").decode("utf-8", "replace").strip()
    if completed.returncode != 0 or text == "":
        return 0, 0.0, []
    try:
        parsed = json.loads(text)
    except json.JSONDecodeError:
        return 0, 0.0, []
    entries = parsed if isinstance(parsed, list) else [parsed]
    detail = []
    total = 0
    for entry in entries:
        try:
            size = int(entry.get("WorkingSetSize") or 0)
        except (TypeError, ValueError):
            size = 0
        total += size
        detail.append({
            "name": entry.get("Name", "?"),
            "pid": entry.get("ProcessId"),
            "workingSetMb": round(size / (1024 * 1024), 2),
        })
    return len(entries), round(total / (1024 * 1024), 2), detail


def host_working_set(pid: int) -> float:
    script = f"(Get-Process -Id {pid} -ErrorAction SilentlyContinue).WorkingSet64"
    completed = subprocess.run(
        ["powershell", "-NoProfile", "-Command", script],
        capture_output=True,
        timeout=60,
    )
    text = (completed.stdout or b"").decode("utf-8", "replace").strip()
    if not text.isdigit():
        return 0.0
    return round(int(text) / (1024 * 1024), 2)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=None)
    parser.add_argument("--cycles", type=int, default=3)
    args = parser.parse_args()

    exe = Path(args.exe) if args.exe else (
        DEFAULT_DELIVERY_EXE if DEFAULT_DELIVERY_EXE.is_file() else DEFAULT_EXE
    )
    if not exe.is_file():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1

    print(f"==> measuring {exe}")
    cycles = []
    for cycle in range(1, args.cycles + 1):
        process = subprocess.Popen([str(exe)])
        # Wait for the WebView2 child to appear, which means the shell is loading.
        count = total = 0
        detail: list[dict] = []
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            if process.poll() is not None:
                break
            count, total, detail = process_tree_working_set(process.pid)
            if any("msedgewebview2" in entry["name"].lower() for entry in detail):
                break
            time.sleep(0.5)

        if process.poll() is not None:
            print(f"  cycle {cycle}: FAILED - process exited ({process.returncode})")
            cycles.append({"cycle": cycle, "ok": False})
            continue

        # Let the UI settle, then sample twice to see steady state.
        time.sleep(2.0)
        host_mb = host_working_set(process.pid)
        count, total, detail = process_tree_working_set(process.pid)
        webview = [entry for entry in detail if "msedgewebview2" in entry["name"].lower()]
        webview_mb = round(sum(entry["workingSetMb"] for entry in webview), 2)

        print(f"  cycle {cycle}: host {host_mb} MiB, WebView2 {webview_mb} MiB "
              f"({len(webview)} procs), tree total {total} MiB ({count} procs)")

        cycles.append({
            "cycle": cycle,
            "ok": True,
            "hostMb": host_mb,
            "webviewMb": webview_mb,
            "webviewProcesses": len(webview),
            "treeTotalMb": total,
            "treeProcesses": count,
            "detail": detail,
        })

        process.terminate()
        try:
            process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            process.kill()
        # Give Windows time to reap the WebView2 children so the next cycle starts clean.
        time.sleep(3.0)

    ok_cycles = [entry for entry in cycles if entry.get("ok")]
    if not ok_cycles:
        print("error: no cycle produced a running application", file=sys.stderr)
        return 1

    host_values = [entry["hostMb"] for entry in ok_cycles]
    tree_values = [entry["treeTotalMb"] for entry in ok_cycles]
    drift = tree_values[-1] - tree_values[0] if len(tree_values) > 1 else 0.0

    summary = {
        "generatedBy": "tools/measure_webview_tree.py",
        "executable": str(exe),
        "cycles": cycles,
        "analysis": {
            "successfulCycles": len(ok_cycles),
            "hostFirstMb": host_values[0],
            "hostLastMb": host_values[-1],
            "treeFirstMb": tree_values[0],
            "treeLastMb": tree_values[-1],
            "treeDriftMb": round(drift, 2),
        },
    }
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT.write_text(json.dumps(summary, indent=1, ensure_ascii=False), encoding="utf-8")
    write_markdown(summary)
    print(f"wrote {DOCS}")
    print("WEBVIEW_TREE_OK")
    return 0


def write_markdown(summary: dict) -> None:
    analysis = summary["analysis"]
    lines = [
        "# 进程树资源测量",
        "",
        "本文件由 `tools/measure_webview_tree.py` 生成。它启动**打包后的程序**，等 "
        "WebView2 子进程出现后遍历整棵进程树，分别统计宿主进程与 WebView2 渲染进程的"
        "工作集，并重复多次以观察基线是否随重启增长。",
        "",
        "这是 05 文档 §5「区分进程工作集与任务缓冲估计」要求的一半：原生引擎侧的资源"
        "由 `RESOURCE_REPORT.md` 覆盖，本文件覆盖 WebView2 侧。",
        "",
        "## 测量结果",
        "",
        "| 轮次 | 宿主 (MiB) | WebView2 (MiB) | WebView2 进程数 | 进程树合计 (MiB) | 进程树进程数 |",
        "| ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for cycle in summary["cycles"]:
        if not cycle.get("ok"):
            lines.append(f"| {cycle['cycle']} | 启动失败 | — | — | — | — |")
            continue
        lines.append(
            f"| {cycle['cycle']} | {cycle['hostMb']:.2f} | {cycle['webviewMb']:.2f} | "
            f"{cycle['webviewProcesses']} | {cycle['treeTotalMb']:.2f} | "
            f"{cycle['treeProcesses']} |"
        )
    lines += [
        "",
        "## 结论",
        "",
        f"* 成功轮次：{analysis['successfulCycles']}",
        f"* 宿主工作集：首轮 {analysis['hostFirstMb']:.2f} MiB，末轮 "
        f"{analysis['hostLastMb']:.2f} MiB",
        f"* 进程树合计：首轮 {analysis['treeFirstMb']:.2f} MiB，末轮 "
        f"{analysis['treeLastMb']:.2f} MiB",
        f"* 重启漂移：{analysis['treeDriftMb']:+.2f} MiB",
        "",
        "说明：",
        "",
        "* WebView2 会为渲染、GPU、工具等角色启动多个子进程，因此进程树合计显著大于"
        "宿主进程本身。这属于 Chromium 多进程架构的正常开销，不是泄漏。",
        "* 重启漂移为正并不能直接判定泄漏：WebView2 的磁盘缓存与 UserDataFolder 在首次"
        "启动后会增长。要区分两者需要更长的浸泡测试。",
        "* 本测量**不含** CPU 时间与私有多提交内存，只记录工作集。",
        "",
        "## 未测量",
        "",
        "* 8 小时以上的长时间浸泡。",
        "* WebView2 子进程在长时间连续调参下的增长曲线。",
        "* 冷启动与热启动（UserDataFolder 已存在）的差异对比。",
        "",
    ]
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
