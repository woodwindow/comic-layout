"""Programmatic Windows acceptance driver. Targets only the PID passed on the command line.

No cursor movement or global keyboard events. Read the UIA tree, send window-local
messages to the WebView2, answer the application's common dialog, or capture its client.
"""
import argparse
import ctypes
from pathlib import Path
import time

import win32api
import win32con as wc
import win32gui as wg
import win32process
import win32ui

ctypes.windll.user32.SetProcessDpiAwarenessContext(-4)
import uiautomation as ui
from PIL import Image


def windows(pid, cls):
    found = []
    def collect(hwnd, _):
        if win32process.GetWindowThreadProcessId(hwnd)[1] == pid and wg.GetClassName(hwnd) == cls:
            found.append(hwnd)
    wg.EnumWindows(collect, None)
    return found


def children(parent, cls):
    result = []
    wg.EnumChildWindows(parent, lambda h, _: result.append(h) if wg.GetClassName(h) == cls else None, None)
    return result


class Desktop:
    def __init__(self, pid):
        self.pid = pid
        matches = windows(pid, "ComicCollageStudioNativeWindow")
        if len(matches) != 1:
            raise ValueError(f"Expected one comic studio window for {pid}: {matches}")
        self.window = matches[0]
        if wg.IsIconic(self.window):
            self.resize()
        self.root = ui.ControlFromHandle(self.window)

    def resize(self, width=1440, height=900):
        # CSS pixel dimensions independently of the native title bar and monitor scaling.
        wg.ShowWindow(self.window, wc.SW_SHOWNOACTIVATE)
        scale = ctypes.windll.user32.GetDpiForWindow(self.window) / 96
        client = wg.GetClientRect(self.window)
        l, t, r, b = wg.GetWindowRect(self.window)
        wg.SetWindowPos(self.window, wc.HWND_BOTTOM, 0, 0, round(width*scale)+r-l-client[2],
                        round(height*scale)+b-t-client[3], wc.SWP_NOACTIVATE)
        time.sleep(.4)

    def controls(self):
        for control, _ in ui.WalkControl(self.root, maxDepth=28):
            if control.Name and not control.IsOffscreen:
                yield control

    def button(self, name, number=0):
        matches = [c for c in self.controls() if c.Name == name and c.ControlTypeName == "ButtonControl"]
        if len(matches) <= number:
            raise ValueError(f"Button unavailable: {name}")
        return matches[number]

    def click(self, control):
        if not control.IsEnabled:
            raise ValueError(f"Disabled: {control.Name}")
        box = control.BoundingRectangle
        widget, = children(self.window, "Chrome_RenderWidgetHostHWND")
        x, y = wg.ScreenToClient(widget, ((box.left+box.right)//2, (box.top+box.bottom)//2))
        point = win32api.MAKELONG(x, y)
        for msg, flag in ((wc.WM_MOUSEMOVE, 0), (wc.WM_LBUTTONDOWN, 1), (wc.WM_LBUTTONUP, 0)):
            wg.PostMessage(widget, msg, flag, point)
        time.sleep(.22)

    def answer_picker(self, path):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            dialogs = windows(self.pid, "#32770")
            if len(dialogs) == 1 and wg.IsWindowVisible(dialogs[0]):
                edits = [h for h in children(dialogs[0], "Edit")
                         if wg.IsWindowVisible(h) and wg.GetDlgCtrlID(h) in (1152, 1148)]
                buttons = [h for h in children(dialogs[0], "Button") if wg.GetDlgCtrlID(h) == 1]
                if edits and buttons:
                    # Common controls create the filename Edit before the shell view
                    # and its input-site callbacks have finished initialising.
                    time.sleep(.75)
                    send_text = ctypes.windll.user32.SendMessageW
                    send_text.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_size_t, ctypes.c_wchar_p]
                    send_text.restype = ctypes.c_ssize_t
                    send_text(edits[0], wc.WM_SETTEXT, 0, str(path.resolve()))
                    time.sleep(.3)
                    wg.PostMessage(buttons[0], wc.BM_CLICK, 0, 0)
                    time.sleep(.6)
                    return
            time.sleep(.1)
        raise TimeoutError("No file/folder dialog for the chosen application")

    def capture(self, target):
        if wg.IsIconic(self.window):
            self.resize()
        _, _, w, h = wg.GetClientRect(self.window)
        handle = wg.GetDC(self.window)
        source = win32ui.CreateDCFromHandle(handle)
        memory = source.CreateCompatibleDC()
        bitmap = win32ui.CreateBitmap()
        try:
            bitmap.CreateCompatibleBitmap(source, w, h)
            previous = memory.SelectObject(bitmap)
            capture = ctypes.windll.user32.PrintWindow
            capture.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint]
            capture.restype = ctypes.c_int
            if not capture(self.window, memory.GetSafeHdc(), 3):
                raise RuntimeError("The app window could not be captured")
            image = Image.frombytes("RGB", (w, h), bitmap.GetBitmapBits(True), "raw", "BGRX")
            memory.SelectObject(previous)
        finally:
            memory.DeleteDC()
            wg.ReleaseDC(self.window, handle)
            wg.DeleteObject(bitmap.GetHandle())
        target.parent.mkdir(parents=True, exist_ok=True)
        image.save(target)
        print(f"{target}  {w} x {h}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("pid", type=int)
    parser.add_argument("--resize", action="store_true")
    parser.add_argument("--click")
    parser.add_argument("--picker", type=Path)
    parser.add_argument("--capture", type=Path)
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--buttons", action="store_true")
    opts = parser.parse_args()
    app = Desktop(opts.pid)
    if opts.resize: app.resize()
    if opts.click: app.click(app.button(opts.click))
    if opts.picker: app.answer_picker(opts.picker)
    if opts.list or opts.buttons:
        for control in app.controls():
            if opts.list or control.ControlTypeName == "ButtonControl":
                print(control.ControlTypeName, control.Name, control.IsEnabled)
    if opts.capture: app.capture(opts.capture)
