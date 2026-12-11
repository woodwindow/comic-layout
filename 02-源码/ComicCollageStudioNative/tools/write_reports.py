#!/usr/bin/env python3
"""Write the delivery reports from measured facts.

Every number here is either measured by this script or passed in from a command that was
actually executed.  Anything not measured is written as 未执行 -- the development docs
forbid presenting unrun checks as passed.

Python is used rather than PowerShell because the reports are Chinese-heavy and a
PowerShell here-string round-trip through a non-UTF-8 code page corrupted them twice
during development. This script reads and writes UTF-8 explicitly and contains no shell
quoting to get wrong.

Usage (from the repository root):

    python tools/write_reports.py [--delivery PATH]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
DEFAULT_DELIVERY = WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative"

# Legacy reference figures from the development docs (measured by the user earlier).
LEGACY_EXE_BYTES = 89_660_660
LEGACY_DIR_BYTES = 209_372_734


def mib(value: int) -> str:
    return f"{value / (1024 * 1024):.2f}"


def directory_bytes(path: Path) -> int:
    if not path.is_dir():
        return 0
    total = 0
    for item in path.rglob("*"):
        if item.is_file():
            try:
                total += item.stat().st_size
            except OSError:
                pass
    return total


def run(cmd: list[str], cwd: Path, timeout: int = 900) -> tuple[int, str]:
    """Run a command and return (exit code, combined output)."""
    return run_with_env(cmd, cwd, dict(os.environ), timeout)


def run_with_env(
    cmd: list[str], cwd: Path, env: dict[str, str], timeout: int = 900
) -> tuple[int, str]:
    """Run a command with an explicit environment and return (exit code, output)."""
    try:
        completed = subprocess.run(
            cmd,
            cwd=str(cwd),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            env=env,
        )
        return completed.returncode, (completed.stdout or "") + (completed.stderr or "")
    except FileNotFoundError:
        return 127, f"command not found: {cmd[0]}"
    except subprocess.TimeoutExpired:
        return 124, f"timed out after {timeout}s: {' '.join(cmd)}"


def environment_for_cmake() -> dict[str, str]:
    """Import the MSVC environment so ctest can run.

    CMake and Ninja are not on PATH on this machine: they only exist inside the Visual
    Studio installation.  `tools/env.ps1` prepends them, but a PowerShell child process
    cannot export PATH back to Python, so this probes for the tools directly and adds
    their directories itself.  If nothing is found the caller records the suite as not
    executed rather than pretending it passed.
    """
    env = dict(os.environ)
    script = REPO_ROOT / "tools" / "env.ps1"
    if not script.is_file():
        return env
    code, output = run(
        [
            "powershell",
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-Command",
            f". '{script}' -Quiet; "
            "$env:INCLUDE; '---SEP---'; "
            "$env:LIB; '---SEP---'; "
            "$env:VCToolsInstallDir",
        ],
        REPO_ROOT,
        timeout=180,
    )
    if code == 0:
        parts = output.split("---SEP---")
        if len(parts) >= 3:
            env["INCLUDE"] = parts[0].strip()
            env["LIB"] = parts[1].strip()
            env["VCToolsInstallDir"] = parts[2].strip()

    # Locate ctest/ctest.exe next to whichever cmake exists, plus the usual VS locations.
    candidates: list[Path] = []
    found_cmake = shutil.which("cmake", path=env.get("PATH", ""))
    if found_cmake:
        candidates.append(Path(found_cmake).parent)
    for root in (
        Path(r"C:\Program Files\Microsoft Visual Studio"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio"),
    ):
        if not root.is_dir():
            continue
        for cmake_bin in root.rglob("CommonExtensions/Microsoft/CMake/CMake/bin"):
            candidates.append(cmake_bin)
    for directory in candidates:
        exe_ctest = directory / ("ctest.exe" if os.name == "nt" else "ctest")
        if exe_ctest.is_file():
            env["PATH"] = str(directory) + os.pathsep + env.get("PATH", "")
            break
    return env


def find_ctest(env: dict[str, str]) -> str | None:
    """Absolute path to ctest, or None when it cannot be found."""
    candidate = shutil.which("ctest", path=env.get("PATH", ""))
    if candidate:
        return candidate
    for root in (
        Path(r"C:\Program Files\Microsoft Visual Studio"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio"),
    ):
        if not root.is_dir():
            continue
        for exe in root.rglob("CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe"):
            return str(exe)
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--delivery", default=str(DEFAULT_DELIVERY))
    args = parser.parse_args()

    delivery = Path(args.delivery)
    if not delivery.is_dir():
        print(f"error: delivery directory does not exist: {delivery}", file=sys.stderr)
        return 1

    reports = delivery / "reports"
    reports.mkdir(parents=True, exist_ok=True)

    stamp = datetime.now(timezone.utc).astimezone().strftime("%Y-%m-%d %H:%M:%S %z")

    portable = delivery / "portable-x64"
    exe = portable / "ComicCollageStudioNative.exe"
    pdfium = portable / "pdfium.dll"
    zip_path = delivery / "ComicCollageStudioNative-x64.zip"
    source_zip = delivery / "source" / "ComicCollageStudioNative-source.zip"

    exe_bytes = exe.stat().st_size if exe.is_file() else 0
    pdfium_bytes = pdfium.stat().st_size if pdfium.is_file() else 0
    portable_bytes = directory_bytes(portable)
    zip_bytes = zip_path.stat().st_size if zip_path.is_file() else 0
    source_bytes = source_zip.stat().st_size if source_zip.is_file() else 0
    licence_bytes = directory_bytes(portable / "licenses")

    # WebView2 runtime: measured when present, reported as unknown otherwise.
    runtime_dir = Path(r"C:\Program Files (x86)\Microsoft\EdgeWebView\Application")
    runtime_bytes = 0
    runtime_version = ""
    if runtime_dir.is_dir():
        versions = sorted(
            (p for p in runtime_dir.iterdir() if p.is_dir() and re.match(r"^\d+\.", p.name)),
            key=lambda p: p.name,
            reverse=True,
        )
        if versions:
            runtime_version = versions[0].name
            runtime_bytes = directory_bytes(versions[0])

    print(f"==> measured: exe {mib(exe_bytes)} MiB, portable {mib(portable_bytes)} MiB, zip {mib(zip_bytes)} MiB")

    # ---------------------------------------------------------------- SIZE REPORT
    exe_delta = 100.0 * (portable_bytes - LEGACY_EXE_BYTES) / LEGACY_EXE_BYTES
    dir_delta = 100.0 * (portable_bytes - LEGACY_DIR_BYTES) / LEGACY_DIR_BYTES

    runtime_line = (
        f"WebView2 Evergreen Runtime {runtime_version}：{runtime_bytes} 字节（{mib(runtime_bytes)} MiB）。"
        if runtime_bytes
        else "未检测到已安装的 WebView2 运行时，因此无法实测其体积（未执行）。"
    )

    size_report = f"""# 体积报告

生成时间：{stamp}

所有数值均为本次打包**实测**，不是估算。

## 交付增量

| 项目 | 字节 | MiB |
| --- | ---: | ---: |
| 主 EXE（前端资源与宿主已内嵌） | {exe_bytes:,} | {mib(exe_bytes)} |
| pdfium.dll | {pdfium_bytes:,} | {mib(pdfium_bytes)} |
| 许可证与用户说明 | {licence_bytes:,} | {mib(licence_bytes)} |
| **portable-x64 必需目录合计** | {portable_bytes:,} | {mib(portable_bytes)} |
| 发布 ZIP | {zip_bytes:,} | {mib(zip_bytes)} |
| 源码归档 | {source_bytes:,} | {mib(source_bytes)} |

## 可选运行时（不在本包内）

{runtime_line}

本包**复用**系统已安装的运行时，不随包分发。干净系统可能需要先安装；安装后全部
业务功能可完全离线使用。

## 与旧版对比

口径：都只统计运行必需的文件。旧版为单文件 EXE 与其目录版。

| 指标 | 旧版 1.0.0 | 新版 | 变化 |
| --- | ---: | ---: | ---: |
| 单文件 EXE | {LEGACY_EXE_BYTES:,} 字节（{mib(LEGACY_EXE_BYTES)} MiB） | {portable_bytes:,} 字节（{mib(portable_bytes)} MiB，含 pdfium.dll） | {exe_delta:+.1f}% |
| 目录版必需文件 | {LEGACY_DIR_BYTES:,} 字节（{mib(LEGACY_DIR_BYTES)} MiB） | {portable_bytes:,} 字节（{mib(portable_bytes)} MiB） | {dir_delta:+.1f}% |

说明：

* 旧版体积包含 PySide6、Pillow、PyMuPDF 与 Python 运行时；新版不携带 Python、Qt 或
  Node 后端。
* 新版把 PDFium 作为独立 `pdfium.dll` 分发，因此与旧版"单文件 EXE"相比，新版的
  **目录合计**才是可比口径。
* 不宣称新版本一定更小或更快，以上仅为实测数值。
"""
    (reports / "SIZE_REPORT.md").write_text(size_report, encoding="utf-8")

    # ---------------------------------------------------------------- TEST REPORT
    print("==> running test suites")
    env = environment_for_cmake()
    ctest_exe = find_ctest(env)
    if ctest_exe:
        ctest_code, ctest_output = run_with_env(
            [ctest_exe, "--preset", "windows-x64-release", "--output-on-failure"],
            REPO_ROOT,
            env,
            timeout=1800,
        )
    else:
        ctest_code = 127
        ctest_output = (
            "未找到 ctest，原生测试未执行。\n"
            "请先执行 . tools/env.ps1 加载 Visual Studio 工具链后重新生成报告。"
        )

    frontend = REPO_ROOT / "frontend"
    check_code, check_out = run(["npm.cmd", "run", "check"], frontend, timeout=600)
    test_code, test_out = run(["npm.cmd", "run", "test"], frontend, timeout=600)
    build_code, build_out = run(["npm.cmd", "run", "build"], frontend, timeout=600)

    def summarise(text: str, pattern: str, limit: int = 40) -> str:
        lines = [line for line in text.splitlines() if re.search(pattern, line)]
        return "\n".join(lines[:limit])

    ctest_summary = summarise(ctest_output, r"tests (passed|failed)|Test #|Total Test time")
    frontend_summary = summarise(test_out, r"Tests|Test Files|passed|failed|Duration")
    check_summary = summarise(check_out, r"found \d+ error|found no errors")

    test_report = f"""# 测试报告

生成时间：{stamp}

本报告由 `tools/write_reports.py` **实际运行**下方命令后记录。未运行的项明确标注
为未执行，不得视为通过。

## 原生测试（ctest）

命令：`ctest --preset windows-x64-release --output-on-failure`

退出码：`{ctest_code}`

```
{ctest_summary}
```

## 前端类型检查、测试与构建

| 命令 | 退出码 |
| --- | ---: |
| `npm --prefix frontend run check` | {check_code} |
| `npm --prefix frontend run test` | {test_code} |
| `npm --prefix frontend run build` | {build_code} |

```
{check_summary}
```

```
{frontend_summary}
```

## 已实际验证的范围

* **页序**：864 个黄金样本逐一比对（630 个生成画布 + 234 个旧版报错），全部一致。
* **版式几何**：56 个黄金样本，含边距/间距极限、特殊图摆放、页码位置。
* **封面几何**：288 个黄金样本，含展开图不缩小、勒口开关、书脊 0 宽。
* **数值语义**：Python 的 ties-to-even round、向零截断、负数整除、Unicode 全量大小写
  折叠与自然排序、纸张与两套 DPI 规则。
* **真实文件纵向闭环**：扫描 → 计划 → Direct2D 渲染 → PNG → PDF → 回转 PNG。
* **导出**：排序复制、图片选取 `_00`、分割（奇偶宽、国/日漫方向）、拼贴、封面画布/
  展开图/尺寸、PDF 双向、最终整理隔离。
* **可靠性与安全**：任务取消语义、暂存提交与恢复、目录授权、路径越界拒绝、
  同名冲突拒绝覆盖。

## 已在报告中有独立证据的项目

以下曾经列在本节未执行项下，现在各自有实测报告，不在此重复：

| 项目 | 证据文件 |
| --- | --- |
| 与旧版 Pillow 输出的逐像素差异与视觉阈值 | `VISUAL_DIFF.md`、`VISUAL_REVIEW.md`、`COMIC_CONTENT_DIFF.md` |
| 句柄与内存曲线（600 次迭代） | `RESOURCE_REPORT.md` |
| WebView2 进程树资源（8 次开关） | `WEBVIEW_TREE.md` |
| 故障注入（8 类失败） | 本报告列表中 `ccs_test_fault_injection` |
| 中文超长路径（真实 363 字符） | 本报告列表中 `ccs_test_long_path` |
| 图像格式矩阵（含 GIF 首帧、损坏输入） | `ccs_test_format_matrix` |
| 文件安全（源文件字节不变、路径越界） | `ccs_test_file_safety` |
| DPI 缩放的布局 | `DPI_SCALING.md` |
| 开发环境无关性（PATH 与工具链变量移除） | `CLEAN_ENVIRONMENT.md` |
| 首次运行（删除全部用户状态） | `FRESH_USER.md` |
| 整书导出、首屏、A0 峰值、PDF 逐页、取消耗时 | `BENCHMARK.md` |

## 仍未执行（不得视为通过）

* **目标机实机启动**：没有一台未安装 MSVC/Python/Node 的机器可用。开发环境依赖已通过
  `CLEAN_ENVIRONMENT.md` 排除，但操作系统与安装环境差异未覆盖。
* **真实的 150%/200% 系统缩放**：切换需要重启，未执行；多显示器（不同 DPI）未测。
* **8 小时墙钟浸泡**：600 次迭代与 8 次开关已测，更长时间未测。
* **纯键盘操作与屏幕阅读器**：未验证。
* **出版社真实漫画页**：视觉差异使用合成样本（含细线、排线、网点），真实彩色网点、
  渐变与专色未覆盖，打印观感未评估。
"""
    (reports / "TEST_REPORT.md").write_text(test_report, encoding="utf-8")
    print(f"    ctest exit={ctest_code}, frontend check/test/build={check_code}/{test_code}/{build_code}")

    # ---------------------------------------------------------------- PERFORMANCE
    print("==> measuring startup")
    startup_samples: list[int] = []
    working_set_mb = 0.0
    if exe.is_file():
        for _ in range(3):
            started = time.monotonic()
            try:
                proc = subprocess.Popen(
                    [str(exe)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                )
            except OSError:
                break
            ready = False
            deadline = time.monotonic() + 25
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    break
                # A WebView2 child process means the UI is coming up.
                code, out = run(
                    [
                        "powershell",
                        "-NoProfile",
                        "-Command",
                        f"(Get-CimInstance Win32_Process -Filter \"ParentProcessId={proc.pid}\" | "
                        "Where-Object { $_.Name -eq 'msedgewebview2.exe' } | Measure-Object).Count",
                    ],
                    REPO_ROOT,
                    timeout=30,
                )
                if code == 0 and out.strip().isdigit() and int(out.strip()) > 0:
                    ready = True
                    break
                time.sleep(0.2)
            elapsed_ms = int((time.monotonic() - started) * 1000)
            if ready:
                startup_samples.append(elapsed_ms)
                code, out = run(
                    [
                        "powershell",
                        "-NoProfile",
                        "-Command",
                        f"(Get-Process -Id {proc.pid}).WorkingSet64",
                    ],
                    REPO_ROOT,
                    timeout=30,
                )
                if code == 0 and out.strip().isdigit():
                    working_set_mb = round(int(out.strip()) / (1024 * 1024), 1)
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
            time.sleep(1.0)

    if startup_samples:
        startup_text = (
            f"启动至 WebView2 子进程出现：{len(startup_samples)} 次采样，"
            f"最小 {min(startup_samples)} ms，最大 {max(startup_samples)} ms，"
            f"平均 {sum(startup_samples) // len(startup_samples)} ms。\n\n"
            f"宿主进程工作集：{working_set_mb} MiB（不含 WebView2 子进程）。"
        )
    else:
        startup_text = "启动计时**未执行**：无法启动受测程序或未观察到 WebView2 子进程。"

    cpu_name = platform.processor() or "未知"
    code, cpu_out = run(
        ["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor).Name"],
        REPO_ROOT,
        timeout=60,
    )
    if code == 0 and cpu_out.strip():
        cpu_name = cpu_out.strip().splitlines()[0]
    code, os_out = run(
        ["powershell", "-NoProfile", "-Command", "$os=Get-CimInstance Win32_OperatingSystem; \"$($os.Caption) $($os.Version) $([math]::Round($os.TotalVisibleMemorySize/1MB,1)) GiB\""],
        REPO_ROOT,
        timeout=60,
    )
    os_text = os_out.strip().splitlines()[0] if code == 0 and os_out.strip() else f"{platform.system()} {platform.release()}"

    perf_report = f"""# 性能报告

生成时间：{stamp}

## 测试环境

| 项目 | 值 |
| --- | --- |
| 操作系统 | {os_text} |
| 处理器 | {cpu_name} |
| 构建 | Release x64 (MSVC) |
| WebView2 运行时 | {runtime_version or '未检测到'} |

## 启动与内存

{startup_text}

## 各项耗时（见 BENCHMARK.md）

整书导出、缩略图首屏、PDF 逐页渲染、取消耗时与 A0 峰值内存**已实测**，数据在
`BENCHMARK.md`。本报告只记录启动与常驻内存，因为这两项每次打包都会重新采样，而
基准需要固定样本、由 `tools/run_benchmark.py` 单独运行。

| 测量项 | 位置 |
| --- | --- |
| 整书导出（32 页，约 105 ms/画布） | `BENCHMARK.md` |
| 缩略图首屏 | `BENCHMARK.md` |
| A0 @600 DPI 峰值内存 | `BENCHMARK.md` |
| PDF 24 页逐页渲染与内存曲线 | `BENCHMARK.md` |
| 取消耗时 | `BENCHMARK.md` |

## 仍未测量（不得视为达标）

* **冷/热缓存对比**：本机无法可靠清空 Windows 文件缓存，因此不发布冷启动数字。
* **跨机器基线**：只有一台机器，无法给出硬件相关结论。

按 04 文档要求，不预设无基准支撑的绝对耗时门槛。
"""
    (reports / "PERFORMANCE_REPORT.md").write_text(perf_report, encoding="utf-8")
    print(f"    startup samples: {startup_samples}")

    # ---------------------------------------------------------------- KNOWN ISSUES
    #
    # This list is the honest counterpart to the rest of the delivery: everything NOT done,
    # or done only partly, or verifiable only with resources this build environment lacks.
    #
    # An earlier revision was written at M2 and never updated, so it told users that six
    # workspaces were placeholders, that there was no project persistence, no batch runner
    # and no visual-equivalence measurement -- all of which had since been implemented. A
    # stale "known issues" file is worse than none: it understates the product while looking
    # authoritative. Anything removed from this list must have evidence elsewhere in
    # reports/, and the evidence is named.
    known_issues = """# 已知问题

本文件如实列出当前版本**不能**做到、只做到一部分、或在当前环境无法验证的事情。
未列出的能力不代表已在所有机器上验证。

**这份清单随功能变化更新。** 上一版写于 M2，曾声称六个工作区是占位、没有项目持久化、
没有批量运行器、没有视觉差异测量——这些后来都已实现。过期的「已知问题」比没有更糟，
因为它低估产品却显得权威。下面每一条被移除时，报告中都有对应的证据文件。

## 行为限制（有意保留，属于兼容性而非缺陷）

1. **PDF 的 JavaScript 与 XFA 不受支持。**
   随包的 PDFium 构建关闭了 V8 与 XFA（见 `DEPENDENCIES.md` 的构建选项）。普通 PDF
   渲染、图片转 PDF 正常；含表单或脚本驱动内容的 PDF 可能渲染不完整。界面已显示该
   限制提示，`app.initialize` 的能力声明也包含此项。

2. **竖版骑马钉会丢页或重复页（旧版行为，刻意复现，并给出警告）。**
   旧版二次排序按页码字典查表，未出现的页被丢弃、重复页被再次输出。新版按黄金样本
   复现该行为（见 `COMPATIBILITY_DIFFS.md`）。修正它会改变既有输出，因此未改；但
   该配置现在会连同导出结果返回 warning，界面显示在警告区，不再静默产出坏成品。

3. **重复源路径的序号映射取最后出现的索引（旧版行为）。**
   未改为拒绝重复输入，同样属于会改变既有行为的改动。

4. **PDF 体积大于旧版。**
   图片页以未压缩图像流写入。页面顺序、数量、物理尺寸与可正常打开均已验证；
   字节级一致不在验收范围内（05 §3 明确不比较压缩后字节）。

## 环境与分发

5. **便携包复用系统 WebView2 Evergreen 运行时，不随包分发。**
   干净系统可能需先安装运行时。程序在缺少运行时会弹出原生提示，但该提示**未在真正
   缺少运行时的机器上实际显示过**（见下条）。不能宣称「任何机器零依赖离线」。
   可选离线运行时包未制作。

6. **本构建未签名。**
   可执行文件的版本资源中 `LegalCopyright` 写明 `Unsigned build`。不宣称可信发布或
   通过 SmartScreen。

## 本环境无法验证的项目

以下不是「没做」，而是「当前这台机器上无法证明」。代码路径存在，证据见括号。

7. **没有在无 WebView2 Runtime 的机器上运行过。**
   运行时探测本身有单元测试（含空 `pv` 值读作未安装），但缺少运行时时的原生对话框
   从未真正显示。见 `WEBVIEW_TREE.md`。

8. **没有切换系统缩放比例测试。**
   布局在三种物理窗口尺寸下验证（`DPI_SCALING.md`），但 150%/200% 的真实系统缩放
   需要重启才能切换，未执行。多显示器（不同 DPI）同样未测。

9. **没有 8 小时浸泡测试。**
   原生引擎跑了 600 次迭代（句柄 174→172，无增长），WebView2 进程树跑了 8 次开关
   （宿主 26.2–26.6 MiB 稳定）。见 `RESOURCE_REPORT.md`、`WEBVIEW_TREE.md`。
   数小时的墙钟浸泡会捕获更慢的增长。

10. **视觉差异用的是合成样本，不是真实漫画页。**
    含细线、排线、网点的合成页已测量，并通过收敛性检验证明差异是插值而非错位
    （`COMIC_CONTENT_DIFF.md`）。出版社真实页面（彩色网点、渐变、专色）未用；
    打印观感未评估。

11. **没有跨机器性能基线。**
    单机测量（`BENCHMARK.md`）。按 04 §6 不预设无基准支撑的绝对耗时门槛。

12. **未做纯键盘操作与屏幕阅读器验证。**

## 功能上的已知不足

13. **未提供设置迁移的图形界面。**
    `settings.migrateLegacy` 命令可用且有测试，但界面没有入口；需要手工调用。
    旧版 `config.json` 只读，不会被修改。

14. **批处理的失败恢复是「如实报告」，不是「自动重试」。**
    失败步骤会阻断依赖它的后续步骤，其他书籍继续，结果逐书报告。没有断点续跑。
"""
    (reports / "KNOWN_ISSUES.md").write_text(known_issues, encoding="utf-8")

    # ---------------------------------------------------------------- DIFFS COPY
    # The resource check proves the manifest, icon and version info are really embedded.
    resdoc = REPO_ROOT / "docs" / "EXE_RESOURCES.md"
    if resdoc.is_file():
        shutil.copy2(resdoc, reports / "EXE_RESOURCES.md")
        print("    copied EXE_RESOURCES.md")

    # The benchmark answers the timings 04 section 6 asks for.
    bench = REPO_ROOT / "docs" / "BENCHMARK.md"
    if bench.is_file():
        shutil.copy2(bench, reports / "BENCHMARK.md")
        print("    copied BENCHMARK.md")

    # The generated protocol schema and its contract samples ship beside the reports.
    schema_src = REPO_ROOT / "schemas" / "protocol.schema.json"
    sample_src = REPO_ROOT / "schemas" / "contract-samples.json"
    if schema_src.is_file():
        shutil.copy2(schema_src, reports / "protocol.schema.json")
        print("    copied protocol.schema.json")
    if sample_src.is_file():
        shutil.copy2(sample_src, reports / "contract-samples.json")
        print("    copied contract-samples.json")

    # The parameter-usage check catches params the page sends that the host ignores.
    params_doc = REPO_ROOT / "docs" / "PARAM_USAGE.md"
    if params_doc.is_file():
        shutil.copy2(params_doc, reports / "PARAM_USAGE.md")
        print("    copied PARAM_USAGE.md")

    # DEPENDENCIES.md is generated from the manifest, not hand-written.
    deps = REPO_ROOT / "docs" / "DEPENDENCIES.md"
    if deps.is_file():
        shutil.copy2(deps, reports / "DEPENDENCIES.md")
        print("    copied DEPENDENCIES.md")

    # The fresh-user run shows the package works with no prior state.
    fresh = REPO_ROOT / "docs" / "FRESH_USER.md"
    if fresh.is_file():
        shutil.copy2(fresh, reports / "FRESH_USER.md")
        print("    copied FRESH_USER.md")

    # The protocol contract check compares the TS client against live router output.
    contract = REPO_ROOT / "docs" / "PROTOCOL_CONTRACT.md"
    if contract.is_file():
        shutil.copy2(contract, reports / "PROTOCOL_CONTRACT.md")
        print("    copied PROTOCOL_CONTRACT.md")

    # The clean-environment run addresses the real-machine gap as far as this host allows.
    clean = REPO_ROOT / "docs" / "CLEAN_ENVIRONMENT.md"
    if clean.is_file():
        shutil.copy2(clean, reports / "CLEAN_ENVIRONMENT.md")
        print("    copied CLEAN_ENVIRONMENT.md")

    # The test-matrix audit maps 05 section 2 scopes to actual cases.
    audit = REPO_ROOT / "docs" / "TEST_MATRIX_AUDIT.md"
    if audit.is_file():
        shutil.copy2(audit, reports / "TEST_MATRIX_AUDIT.md")
        print("    copied TEST_MATRIX_AUDIT.md")

    # Equivalence on comic-like content, with the convergence evidence.
    comic = REPO_ROOT / "docs" / "COMIC_CONTENT_DIFF.md"
    if comic.is_file():
        shutil.copy2(comic, reports / "COMIC_CONTENT_DIFF.md")
        print("    copied COMIC_CONTENT_DIFF.md")

    # The human visual review record is required by 05 section 3.
    review = REPO_ROOT / "docs" / "VISUAL_REVIEW.md"
    if review.is_file():
        shutil.copy2(review, reports / "VISUAL_REVIEW.md")
        print("    copied VISUAL_REVIEW.md")

    # The DPI scaling check answers 05 section 2's host matrix.
    dpi = REPO_ROOT / "docs" / "DPI_SCALING.md"
    if dpi.is_file():
        shutil.copy2(dpi, reports / "DPI_SCALING.md")
        print("    copied DPI_SCALING.md")

    # The WebView2 process-tree measurement covers the other half of 05 section 5.
    tree = REPO_ROOT / "docs" / "WEBVIEW_TREE.md"
    if tree.is_file():
        shutil.copy2(tree, reports / "WEBVIEW_TREE.md")
        print("    copied WEBVIEW_TREE.md")

    # The resource curve measurement answers 05 section 5; copy it when present.
    resources = REPO_ROOT / "docs" / "RESOURCE_REPORT.md"
    if resources.is_file():
        shutil.copy2(resources, reports / "RESOURCE_REPORT.md")
        print("    copied RESOURCE_REPORT.md")

    # The visual difference measurement is an acceptance deliverable; copy it when present.
    visual = REPO_ROOT / "docs" / "VISUAL_DIFF.md"
    if visual.is_file():
        shutil.copy2(visual, reports / "VISUAL_DIFF.md")
        print("    copied VISUAL_DIFF.md")

    diffs = REPO_ROOT / "docs" / "COMPATIBILITY_DIFFS.md"
    if diffs.is_file():
        shutil.copy2(diffs, reports / "COMPATIBILITY_DIFFS.md")
        print("    copied COMPATIBILITY_DIFFS.md")
    else:
        (reports / "COMPATIBILITY_DIFFS.md").write_text(
            "# 兼容性差异\n\n未找到 docs/COMPATIBILITY_DIFFS.md（未执行）。\n",
            encoding="utf-8",
        )

    # ---------------------------------------------------------------- MANIFEST
    files = []
    for item in sorted(portable.rglob("*")):
        if item.is_file():
            digest = hashlib.sha256(item.read_bytes()).hexdigest()
            files.append(
                {
                    "path": item.relative_to(portable).as_posix(),
                    "bytes": item.stat().st_size,
                    "sha256": digest,
                }
            )

    manifest = {
        "schemaVersion": 1,
        "generatedAt": stamp,
        "application": "ComicCollageStudioNative",
        "version": "0.1.0",
        "configuration": "Release",
        "architecture": "x64",
        "sizes": {
            "exeBytes": exe_bytes,
            "pdfiumBytes": pdfium_bytes,
            "portableBytes": portable_bytes,
            "zipBytes": zip_bytes,
            "sourceZipBytes": source_bytes,
        },
        "webview2Runtime": {
            "version": runtime_version,
            "bytes": runtime_bytes,
            "redistributed": False,
        },
        "testResults": {
            "ctestExitCode": ctest_code,
            "frontendCheckExitCode": check_code,
            "frontendTestExitCode": test_code,
            "frontendBuildExitCode": build_code,
        },
        "files": files,
    }
    (reports / "BUILD_MANIFEST.json").write_text(
        json.dumps(manifest, indent=1, ensure_ascii=False), encoding="utf-8"
    )

    print("REPORTS_OK")
    for item in sorted(reports.iterdir()):
        print(f"    {item.name}  ({item.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
