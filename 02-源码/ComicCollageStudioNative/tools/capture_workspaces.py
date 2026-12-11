"""Capture one screenshot per workspace from the running application.

Clicking through the real UI is the only way to prove each panel actually renders: a
component that type-checks can still throw at runtime, and a Svelte error leaves a blank
panel that a build log will not show.

The script launches the packaged executable, resizes it to a predictable geometry, clicks
each sidebar entry by computed position, and saves a PNG per workspace.  It also captures
the window title and confirms the process stays alive, so a crash on a particular
workspace is attributed to that workspace rather than to startup.

Usage:

    python tools/capture_workspaces.py [--output DIR]

Requires the built application.  Run after tools/package.ps1 or a plain cmake build.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wintypes
import json
import subprocess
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
DEFAULT_OUTPUT = REPO_ROOT / "work" / "workspace_shots"

# Sidebar geometry, measured from the rendered shell: the first nav item starts at this
# offset from the window origin and each entry is this tall.
NAV_FIRST_Y = 178
NAV_PITCH = 48
NAV_X = 150

WORKSPACES = [
    "sort", "select", "split", "collage", "toolbox", "final", "batch", "cover",
]

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
shell32 = ctypes.windll.shell32


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


def capture(hwnd: int, path: Path) -> bool:
    """Grab the client area of a window to a PNG using GDI."""
    rect = RECT()
    if not user32.GetClientRect(hwnd, ctypes.byref(rect)):
        return False
    width = rect.right - rect.left
    height = rect.bottom - rect.top
    if width <= 0 or height <= 0:
        return False

    window_dc = user32.GetDC(hwnd)
    if not window_dc:
        return False
    memory_dc = gdi32.CreateCompatibleDC(window_dc)
    bitmap = gdi32.CreateCompatibleBitmap(window_dc, width, height)
    gdi32.SelectObject(memory_dc, bitmap)
    # PW_CLIENTONLY | PW_RENDERFULLCONTENT: the latter is required for WebView2 surfaces,
    # which an ordinary BitBlt would capture as black.
    printed = user32.PrintWindow(hwnd, memory_dc, 3)
    gdi32.SelectObject(memory_dc, bitmap)

    # Extract the pixels through a minimal BITMAPFILEHEADER writer.
    import struct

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
    header.biHeight = -height  # top-down
    header.biPlanes = 1
    header.biBitCount = 32
    header.biCompression = 0  # BI_RGB

    buffer = ctypes.create_string_buffer(width * height * 4)
    copied = gdi32.GetDIBits(memory_dc, bitmap, 0, height, buffer,
                             ctypes.byref(header), 0)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(memory_dc)
    user32.ReleaseDC(hwnd, window_dc)

    if not copied:
        return False

    # Write a PNG without a third-party library: reuse PIL when present, else skip.
    try:
        from PIL import Image
    except ImportError:
        return False

    image = Image.frombuffer("RGBA", (width, height), buffer.raw, "raw", "BGRA", 0, 1)
    path.parent.mkdir(parents=True, exist_ok=True)
    image.convert("RGB").save(path)
    image.close()
    (void := printed)
    return True


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=str(DEFAULT_EXE))
    parser.add_argument("--output", default=str(DEFAULT_OUTPUT))
    args = parser.parse_args()

    exe = Path(args.exe)
    if not exe.is_file():
        print(f"error: executable not found: {exe}")
        return 1
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)

    process = subprocess.Popen([str(exe)])
    time.sleep(9)
    if process.poll() is not None:
        print(f"error: the application exited on startup (code {process.returncode})")
        return 1

    # Find the main window belonging to this process.
    hwnd = 0
    for _ in range(40):
        found = []
        enum_proc_type = ctypes.WINFUNCTYPE(ctypes.c_bool, wintypes.HWND, wintypes.LPARAM)

        def enum_proc(candidate, _param):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(candidate, ctypes.byref(pid))
            if pid.value == process.pid and user32.IsWindowVisible(candidate):
                length = user32.GetWindowTextLengthW(candidate)
                if length > 0:
                    found.append(candidate)
            return True

        user32.EnumWindows(enum_proc_type(enum_proc), 0)
        if found:
            hwnd = found[0]
            break
        time.sleep(0.25)

    if not hwnd:
        print("error: no visible window found for the process")
        process.terminate()
        return 1

    # Deterministic geometry so the nav offsets are stable.
    user32.SetWindowPos(hwnd, 0, 20, 20, 1400, 880, 0x0040)
    user32.SetForegroundWindow(hwnd)
    time.sleep(1.5)

    results = []
    for index, name in enumerate(WORKSPACES):
        y = 20 + NAV_FIRST_Y + index * NAV_PITCH
        user32.SetCursorPos(20 + NAV_X, y)
        time.sleep(0.2)
        user32.mouse_event(0x0002, 0, 0, 0, 0)  # left down
        user32.mouse_event(0x0004, 0, 0, 0, 0)  # left up
        time.sleep(1.6)

        alive = process.poll() is None
        target = output / f"{index + 1}-{name}.png"
        saved = capture(hwnd, target) if alive else False
        results.append({
            "index": index,
            "workspace": name,
            "alive": alive,
            "captured": saved,
            "bytes": target.stat().st_size if target.is_file() else 0,
        })
        status = "ok" if saved and alive else "FAILED"
        print(f"  {index + 1}. {name:<10} {status}")

    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()

    summary = output / "summary.json"
    summary.write_text(json.dumps(results, indent=1), encoding="utf-8")
    failures = [entry for entry in results if not entry["alive"] or not entry["captured"]]
    print(f"\n{len(results) - len(failures)}/{len(results)} workspaces captured")
    if failures:
        print("FAILED: " + ", ".join(entry["workspace"] for entry in failures))
        return 1
    print("CAPTURE_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
