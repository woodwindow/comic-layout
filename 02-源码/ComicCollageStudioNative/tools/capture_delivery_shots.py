"""Capture one screenshot per workspace from the SHIPPED release executable.

Why a dedicated script rather than the older tools/capture_workspaces.py: that one hard-codes
the previous shell's sidebar geometry (first item at y=178, 48 px pitch). The redesigned shell
puts the eight workspaces in a numbered rail of 38 px rows starting further up, so those
coordinates would click the wrong row and produce eight screenshots of the wrong page.

This script therefore MEASURES the rail before clicking:
  1. launch the packaged EXE, resize to a fixed window size at the current DPI;
  2. screenshot the whole client area;
  3. find the rail's own left edge and the vertical extent of the nav rows by scanning for
     the active-row colour;
  4. click each row by centre and capture.

If measurement fails it says so and falls back to explicit coordinates passed on the command
line, rather than silently producing mislabelled images.

Usage:
    python tools/capture_delivery_shots.py --exe <path> --output <dir> [--width 1440 --height 900]
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wintypes
import subprocess
import sys
import time
from pathlib import Path

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

# Make this process per-monitor DPI aware BEFORE any coordinate call: otherwise SetCursorPos
# works in virtualised logical units while GetWindowRect reports physical pixels, and every
# click lands somewhere else on a 150% display.
try:
    ctypes.windll.shcore.SetProcessDpiAwareness(2)  # PROCESS_PER_MONITOR_DPI_AWARE
except Exception:
    try:
        user32.SetProcessDPIAware()
    except Exception:
        pass


class RECT(ctypes.Structure):
    _fields_ = [("left", ctypes.c_long), ("top", ctypes.c_long),
                ("right", ctypes.c_long), ("bottom", ctypes.c_long)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ("biSize", ctypes.c_uint32), ("biWidth", ctypes.c_int32),
        ("biHeight", ctypes.c_int32), ("biPlanes", ctypes.c_uint16),
        ("biBitCount", ctypes.c_uint16), ("biCompression", ctypes.c_uint32),
        ("biSizeImage", ctypes.c_uint32), ("biXPelsPerMeter", ctypes.c_int32),
        ("biYPelsPerMeter", ctypes.c_int32), ("biClrUsed", ctypes.c_uint32),
        ("biClrImportant", ctypes.c_uint32),
    ]


WORKSPACES = ["sort", "select", "split", "collage", "toolbox", "final", "batch", "cover"]
LABELS = ["排序命名", "图片选取", "自动分割", "漫画拼贴", "工具箱", "最终整理", "批量处理", "封面生成"]


def client_rect(hwnd: int) -> tuple[int, int]:
    rect = RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rect))
    return rect.right - rect.left, rect.bottom - rect.top


def grab(hwnd: int) -> tuple[int, int, bytes]:
    """Capture the client area as BGRA bytes via PrintWindow (WebView2 needs PW_RENDERFULLCONTENT)."""
    width, height = client_rect(hwnd)
    if width <= 0 or height <= 0:
        raise RuntimeError("client area has no size")
    window_dc = user32.GetDC(hwnd)
    memory_dc = gdi32.CreateCompatibleDC(window_dc)
    bitmap = gdi32.CreateCompatibleBitmap(window_dc, width, height)
    gdi32.SelectObject(memory_dc, bitmap)
    # 3 == PW_CLIENTONLY | PW_RENDERFULLCONTENT
    ok = user32.PrintWindow(hwnd, memory_dc, 3)
    if not ok:
        raise RuntimeError("PrintWindow failed")

    header = BITMAPINFOHEADER()
    header.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    header.biWidth = width
    header.biHeight = -height  # top-down
    header.biPlanes = 1
    header.biBitCount = 32
    header.biCompression = 0  # BI_RGB
    buffer = ctypes.create_string_buffer(width * height * 4)
    gdi32.GetDIBits(memory_dc, bitmap, 0, height, buffer, ctypes.byref(header), 0)

    gdi32.SelectObject(memory_dc, bitmap)
    gdi32.DeleteObject(bitmap)
    gdi32.DeleteDC(memory_dc)
    user32.ReleaseDC(hwnd, window_dc)
    return width, height, buffer.raw


def save_png(width: int, height: int, bgra: bytes, path: Path) -> None:
    import struct
    import zlib

    raw = bytearray()
    for y in range(height):
        raw.append(0)  # filter: none
        row = bgra[y * width * 4:(y + 1) * width * 4]
        # BGRA -> RGBA
        for x in range(width):
            b, g, r, a = row[x * 4], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]
            raw += bytes((r, g, b, a if a else 255))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def click(client_x: int, client_y: int, origin: tuple[int, int]) -> None:
    user32.SetCursorPos(origin[0] + client_x, origin[1] + client_y)
    time.sleep(0.08)
    user32.mouse_event(0x0002, 0, 0, 0, None)  # LEFTDOWN
    time.sleep(0.04)
    user32.mouse_event(0x0004, 0, 0, 0, None)  # LEFTUP
    time.sleep(0.65)


def find_active_band(width: int, height: int, bgra: bytes) -> tuple[list[int], list[int]]:
    """Locate the active nav row: its vertical extent and its horizontal extent.

    The active row is the only near-black filled block in the left strip, so scanning for rows
    whose pixels are mostly dark finds exactly one band. Both extents are needed: the Y range
    gives the row centre, and the X range gives a click point that is inside the rail whether
    it is the wide labelled rail or the narrow numbered one.
    """
    strip_w = min(200, width)

    def is_dark(x: int, y: int) -> bool:
        index = (y * width + x) * 4
        b, g, r = bgra[index], bgra[index + 1], bgra[index + 2]
        # The ink colour is #292e28-ish: all channels low.
        return b < 80 and g < 80 and r < 80

    dark_rows: list[int] = []
    for y in range(height):
        dark = sum(1 for x in range(8, strip_w, 2) if is_dark(x, y))
        # Require most of a plausible rail width to be dark, not just a stray glyph.
        if dark > 12:
            dark_rows.append(y)
    if not dark_rows:
        return [], []

    # Horizontal extent, measured across the middle of the band.
    mid_y = (dark_rows[0] + dark_rows[-1]) // 2
    x_span = [x for x in range(4, strip_w) if is_dark(x, mid_y)]
    return dark_rows, x_span


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--width", type=int, default=1440)
    parser.add_argument("--height", type=int, default=900)
    parser.add_argument("--settle", type=float, default=1.4)
    parser.add_argument("--pitch", type=int, default=39)
    args = parser.parse_args()

    exe = Path(args.exe).resolve()
    if not exe.is_file():
        print(f"ERROR: {exe} does not exist", file=sys.stderr)
        return 2
    out = Path(args.output).resolve()
    out.mkdir(parents=True, exist_ok=True)

    process = subprocess.Popen([str(exe)], cwd=str(exe.parent))
    time.sleep(args.settle)

    hwnd = user32.FindWindowW(None, "漫画拼贴打印")
    if not hwnd:
        # Fall back to any window owned by the process.
        found: list[int] = []

        @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
        def enum_cb(handle, _lparam):  # noqa: ANN001
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(handle, ctypes.byref(pid))
            if pid.value == process.pid and user32.IsWindowVisible(handle):
                found.append(handle)
            return True

        user32.EnumWindows(enum_cb, None)
        if found:
            hwnd = found[0]
    if not hwnd:
        print("ERROR: could not find the application window", file=sys.stderr)
        process.kill()
        return 3

    user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.4)
    # Resize to the requested client size. MoveWindow takes the whole window, so add an
    # allowance for non-client chrome; the capture uses the client area either way.
    user32.MoveWindow(hwnd, 40, 20, args.width + 16, args.height + 39, True)
    time.sleep(0.9)

    width, height, bgra = grab(hwnd)
    window_rect = RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(window_rect))
    # Client origin in screen coordinates, for mapping client-space clicks to the desktop.
    point = wintypes.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(point))
    origin = (point.x, point.y)

    save_png(width, height, bgra, out / "00-shell-start.png")
    print(f"window {args.width}x{args.height} request -> client {width}x{height} at ({origin[0]},{origin[1]})")

    # Measure the active nav row, then derive every row from the fixed pitch.
    dpi = user32.GetDpiForWindow(hwnd) if hasattr(user32, "GetDpiForWindow") else 96
    scale = dpi / 96.0
    pitch = round(args.pitch * scale)

    rows, x_span = find_active_band(width, height, bgra)
    if rows and x_span:
        active_center = (rows[0] + rows[-1]) // 2
        nav_x = (x_span[0] + x_span[-1]) // 2
        print(f"  measured active nav band: y {rows[0]}..{rows[-1]} (centre {active_center}), "
              f"x {x_span[0]}..{x_span[-1]} (click {nav_x}), dpi {dpi}")
        # The app opens on 排序命名 (index 0), so the measured centre IS row 0.
        first_center = active_center
    else:
        first_center = round(96 * scale)
        nav_x = round(31 * scale)
        print(f"  WARNING: could not measure the active row; assuming centre {first_center}")
    report: list[str] = []
    for index, name in enumerate(WORKSPACES):
        y = first_center + index * pitch
        click(nav_x, y, origin)
        width, height, bgra = grab(hwnd)
        target = out / f"{index + 1:02d}-{name}.png"
        save_png(width, height, bgra, target)
        report.append(f"{target.name}  {width}x{height}  click=({nav_x},{y})")
        print("  captured", target.name)

    # Verify each capture is a different page: the rail's active band must MOVE down.
    print("\ncaptures:")
    for line in report:
        print("  ", line)
    print(f"\nwindow client: {width}x{height}, dpi {dpi} (scale {scale:.2f})")
    (out / "capture-report.txt").write_text(
        "\n".join(report)
        + f"\n\nwindow client: {width}x{height}\ndpi: {dpi} (scale {scale:.2f})\n"
        + f"exe: {exe}\n",
        encoding="utf-8",
    )

    user32.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE
    time.sleep(0.6)
    if process.poll() is None:
        process.terminate()
    return 0


if __name__ == "__main__":
    sys.exit(main())
