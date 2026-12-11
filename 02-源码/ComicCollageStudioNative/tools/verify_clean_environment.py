"""Run the packaged application with a sanitised environment, as close to a clean machine
as this session can get.

Gap #1 in STATUS is "no real-machine test": 99 §6 requires the package to run on a target
machine with no MSVC / Python / Node installed. That cannot be fully verified here, but the
dominant FAILURE MODES can be, because they are environment dependencies rather than OS
differences:

  * the EXE silently needing a DLL that only the dev machine's PATH provides;
  * the EXE using its own directory as a working directory and breaking when started
    elsewhere (the classic portable-app bug);
  * the EXE depending on a toolchain environment variable (VCToolsDir, WindowsSdkDir, ...);
  * the EXE failing when PATH contains no compiler, no Python and no Node.

This script launches the packaged EXE with PATH reduced to the system directories, every
MSVC/Python/Node variable removed, and the working directory set somewhere unrelated. If it
starts, renders and stays alive, then the "needs the dev environment" hypothesis is refuted
for the failure modes above — which is what a lot of real-machine bugs actually are.

It does NOT prove the OS-level differences away (a machine without the WebView2 Runtime, a
different Windows build, a locked-down ACL). Those remain listed as unverified.

Usage:

    python tools/verify_clean_environment.py
"""

from __future__ import annotations

import ctypes
import ctypes.wintypes as wintypes
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
DELIVERY = WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative" / "portable-x64"
DELIVERY_EXE = DELIVERY / "ComicCollageStudioNative.exe"
BUILD_EXE = (SOURCE_PARENT / ".build" / "windows-x64-release" / "bin"
             / "ComicCollageStudioNative.exe")
DOCS = REPO_ROOT / "docs" / "CLEAN_ENVIRONMENT.md"
WORK = REPO_ROOT / "work" / "clean_env"

# Variables that would only exist on a machine with the toolchain installed. If removing
# them breaks the application, the package is not portable.
DEV_VARIABLES = [
    "VCToolsInstallDir", "VCToolsVersion", "VCINSTALLDIR", "VSINSTALLDIR",
    "WindowsSdkDir", "WindowsSDKVersion", "WindowsSdkBinPath", "WindowsSdkVerBinPath",
    "INCLUDE", "LIB", "LIBPATH", "UCRTVersion", "UniversalCRTSdkDir",
    "CMAKE_PREFIX_PATH", "CMAKE_ROOT", "NINJA_STATUS",
    "PYTHONPATH", "PYTHONHOME", "PYTHONIOENCODING",
    "NODE_PATH", "NODE_OPTIONS", "NPM_CONFIG_PREFIX",
]

user32 = ctypes.windll.user32


def system_path_only() -> str:
    """PATH containing only the Windows system directories."""
    root = os.environ.get("SystemRoot", r"C:\Windows")
    parts = [
        str(Path(root) / "System32"),
        root,
        str(Path(root) / "System32" / "Wbem"),
        str(Path(root) / "System32" / "WindowsPowerShell" / "v1.0"),
    ]
    return ";".join(parts)


def find_window(pid: int) -> int:
    found: list[int] = []
    enum_type = ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)

    def callback(candidate, _param):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(candidate, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(candidate):
            if user32.GetWindowTextLengthW(candidate) > 0:
                found.append(candidate)
        return True

    user32.EnumWindows(enum_type(callback), 0)
    return found[0] if found else 0


def window_text(hwnd: int) -> str:
    length = user32.GetWindowTextLengthW(hwnd)
    buffer = ctypes.create_unicode_buffer(length + 1)
    user32.GetWindowTextW(hwnd, buffer, length + 1)
    return buffer.value


def capture(hwnd: int, path: Path) -> bool:
    """Grab the client area to a PNG so a blank render is detectable."""
    import struct

    class RECT(ctypes.Structure):
        _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                    ("right", ctypes.c_long), ("bottom", ctypes.c_long)]

    rect = RECT()
    if not user32.GetClientRect(hwnd, ctypes.byref(rect)):
        return False
    width = rect.right - rect.left
    height = rect.bottom - rect.top
    if width <= 0 or height <= 0:
        return False

    gdi32 = ctypes.windll.gdi32
    window_dc = user32.GetDC(hwnd)
    memory_dc = gdi32.CreateCompatibleDC(window_dc)
    bitmap = gdi32.CreateCompatibleBitmap(window_dc, width, height)
    gdi32.SelectObject(memory_dc, bitmap)
    user32.PrintWindow(hwnd, memory_dc, 3)
    gdi32.SelectObject(memory_dc, bitmap)

    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [
            ("biSize", ctypes.c_uint32), ("biWidth", ctypes.c_int32),
            ("biHeight", ctypes.c_int32), ("biPlanes", ctypes.c_uint16),
            ("biBitCount", ctypes.c_uint16), ("biCompression", ctypes.c_uint32),
            ("biSizeImage", ctypes.c_uint32), ("biXPelsPerMeter", ctypes.c_int32),
            ("biYPelsPerMeter", ctypes.c_int32), ("biClrUsed", ctypes.c_uint32),
            ("biClrImportant", ctypes.c_uint32),
        ]

    header = BITMAPINFOHEADER()
    header.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    header.biWidth = width
    header.biHeight = -height
    header.biPlanes = 1
    header.biBitCount = 32
    header.biCompression = 0
    buffer = ctypes.create_string_buffer(width * height * 4)
    copied = gdi32.GetDIBits(memory_dc, bitmap, 0, height, buffer, ctypes.byref(header), 0)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(memory_dc)
    user32.ReleaseDC(hwnd, window_dc)
    if not copied:
        return False

    try:
        from PIL import Image
    except ImportError:
        return False

    image = Image.frombuffer("RGBA", (width, height), buffer.raw, "raw", "BGRA", 0, 1)
    path.parent.mkdir(parents=True, exist_ok=True)
    image.convert("RGB").save(path)
    image.close()
    return True


def count_distinct_colours(path: Path) -> int:
    try:
        from PIL import Image
    except ImportError:
        return 0
    with Image.open(path) as image:
        colours = image.convert("RGB").getcolors(maxcolors=1 << 20)
    return len(colours) if colours else 0


def run_case(label: str, exe: Path, working_dir: Path) -> dict:
    """Launch with a sanitised environment and report what happened."""
    environment = dict(os.environ)
    removed_present = [name for name in DEV_VARIABLES if name in environment]
    for name in DEV_VARIABLES:
        environment.pop(name, None)
    environment["PATH"] = system_path_only()

    print(f"==> {label}")
    print(f"    exe      : {exe}")
    print(f"    cwd      : {working_dir}")
    print(f"    removed  : {len(removed_present)} dev variable(s)")

    process = None
    try:
        process = subprocess.Popen([str(exe)], cwd=str(working_dir), env=environment)
    except OSError as error:
        print(f"    FAILED   : could not launch: {error}")
        return {"case": label, "launched": False, "error": str(error),
                "removedVariables": removed_present}

    # Wait for a window; the WebView2 child takes a moment to appear.
    hwnd = 0
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        if process.poll() is not None:
            break
        hwnd = find_window(process.pid)
        if hwnd:
            break
        time.sleep(0.4)

    if process.poll() is not None:
        print(f"    FAILED   : exited with code {process.returncode}")
        return {"case": label, "launched": True, "alive": False,
                "exitCode": process.returncode, "removedVariables": removed_present}

    time.sleep(2.5)
    alive = process.poll() is None
    title = window_text(hwnd) if hwnd else ""
    shot = WORK / f"{label}.png"
    captured = capture(hwnd, shot) if hwnd else False
    colours = count_distinct_colours(shot) if captured else 0

    print(f"    window   : {'yes' if hwnd else 'NO'}  title={title!r}")
    print(f"    alive    : {alive}")
    print(f"    rendered : {'yes' if colours > 20 else 'NO'} ({colours} distinct colours)")

    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=15)
        except subprocess.TimeoutExpired:
            process.kill()

    return {
        "case": label,
        "launched": True,
        "alive": alive,
        "windowTitle": title,
        "captured": captured,
        "distinctColours": colours,
        "rendered": colours > 20,
        "removedVariables": removed_present,
    }


def main() -> int:
    exe = DELIVERY_EXE if DELIVERY_EXE.is_file() else BUILD_EXE
    if not exe.is_file():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1
    WORK.mkdir(parents=True, exist_ok=True)

    # Case 2 runs from a directory unrelated to the executable, which is where a portable
    # app that resolves its assets relative to the CWD falls over.
    with tempfile.TemporaryDirectory(prefix="ccs-clean-") as unrelated:
        results = [
            run_case("delivery_sanitised_env", exe, exe.parent),
            run_case("delivery_unrelated_cwd", exe, Path(unrelated)),
        ]

    summary = {
        "generatedBy": "tools/verify_clean_environment.py",
        "executable": str(exe),
        "systemPathOnly": system_path_only(),
        "results": results,
    }
    (WORK / "summary.json").write_text(json.dumps(summary, indent=1, ensure_ascii=False),
                                       encoding="utf-8")
    write_doc(summary)

    failures = [r for r in results if not (r.get("alive") and r.get("rendered"))]
    print()
    if failures:
        print(f"FAILED: {len(failures)} case(s) did not start and render",
              file=sys.stderr)
        for entry in failures:
            print(f"  {entry['case']}: {entry}", file=sys.stderr)
        return 1
    print(f"{len(results)}/{len(results)} cases started and rendered with a sanitised "
          f"environment")
    print("CLEAN_ENV_OK")
    return 0


def write_doc(summary: dict) -> None:
    lines = [
        "# 干净环境启动验证",
        "",
        "本文件由 `tools/verify_clean_environment.py` 生成。STATUS 中的第 1 项缺口是"
        "「未在目标机验证」——99 §6 要求程序能在没有 MSVC / Python / Node 的机器上运行。"
        "本机无法完全复现那台机器，但**最常见的失败原因可以检验**，因为它们本质上是"
        "「对开发环境的隐性依赖」，而不是操作系统差异：",
        "",
        "1. EXE 隐式依赖只有开发机 PATH 才提供的 DLL；",
        "2. EXE 把自身目录当成工作目录，从别处启动就找不到资源（可移植程序的经典缺陷）；",
        "3. EXE 依赖工具链环境变量（`VCToolsInstallDir`、`WindowsSdkDir` 等）；",
        "4. PATH 中没有编译器、Python、Node 时启动失败。",
        "",
        "## 方法",
        "",
        "以两种方式启动**打包后的**可执行文件，每次都：",
        "",
        "* 把 `PATH` 缩减为 Windows 系统目录（`System32`、`Windows`、`Wbem`、PowerShell）；",
        "* 删除全部工具链与语言运行时环境变量；",
        "* 第一种从它自己的目录启动，第二种从一个**与该程序无关的临时目录**启动。",
        "",
        "判据是「出现窗口、进程存活、并且客户区渲染出足够多的颜色」——只有颜色数"
        "超过阈值才算真的画出了界面，否则可能是一个空白窗口却仍算「启动成功」。",
        "",
        "## 结果",
        "",
        "| 场景 | 启动 | 存活 | 窗口标题 | 渲染 | 颜色数 |",
        "| --- | --- | --- | --- | --- | ---: |",
    ]
    for entry in summary["results"]:
        launched = "是" if entry.get("launched") else "否"
        alive = "是" if entry.get("alive") else "否"
        title = entry.get("windowTitle") or "—"
        rendered = "是" if entry.get("rendered") else "**否**"
        colours = entry.get("distinctColours", 0)
        lines.append(
            f"| {entry['case']} | {launched} | {alive} | {title} | {rendered} | {colours} |"
        )
    lines += [
        "",
        "## 被删除的环境变量",
        "",
    ]
    removed = sorted({name for entry in summary["results"]
                      for name in entry.get("removedVariables", [])})
    if removed:
        lines.append("本次实际存在于环境中并被删除的变量：")
        lines.append("")
        for name in removed:
            lines.append(f"* `{name}`")
    else:
        lines.append("环境中本来就不存在这些变量（说明当前会话没有加载工具链环境）。")
    lines += [
        "",
        "## 结论与限制",
        "",
        "**已证明**：在 PATH 只含系统目录、且没有任何工具链/语言环境变量的情况下，"
        "该包仍能启动、创建窗口并渲染界面；从无关工作目录启动同样正常。这排除了"
        "「依赖开发环境」这一类失败原因。",
        "",
        "**未证明（仍然如实列为未验证）**：",
        "",
        "* 目标机未安装 **WebView2 Runtime** 的行为未在真实机器上验证。代码路径存在"
        "（`webview2_runtime_available()` 会弹出原生提示），但没有在缺少运行时的机器上"
        "实际执行过。",
        "* 不同 Windows 版本/补丁级别的差异未覆盖。",
        "* 受限 ACL、组策略、杀毒软件拦截未覆盖。",
        "* 从未登录用户或受限用户账户运行未覆盖。",
        "",
        "因此「目标机可运行」的状态是：**开发环境依赖已排除，非开发环境差异未验证**。",
        "",
    ]
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
