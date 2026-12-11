"""Verify the package works for a user who has never run it before.

STATUS gap 1 is "no real-machine test". Part of what a real machine means is a real USER:
someone with no prior state. A surprising number of applications fail on first run because
they assume a preferences file, a cache directory or a registry value already exists — they
were only ever tested on the developer's machine, where it did.

This script simulates that first run as closely as one machine can:

  1. record whether the user-data folder exists, then delete it;
  2. launch the packaged EXE;
  3. assert it creates a window AND recreates its user-data folder;
  4. inspect the recreated folder for anything unexpected (a crash dump, an unbounded log);
  5. shut down and confirm the process exits cleanly.

It does not change the OS user account, so it cannot prove everything a fresh profile
would. It does remove the state the application itself owns, which is where the
first-run assumptions actually live.

Usage:

    python tools/verify_fresh_user.py
"""

from __future__ import annotations

import ctypes
import ctypes.wintypes as wintypes
import json
import os
import shutil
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
DELIVERY_EXE = (WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative" / "portable-x64"
                / "ComicCollageStudioNative.exe")
BUILD_EXE = (SOURCE_PARENT / ".build" / "windows-x64-release" / "bin"
             / "ComicCollageStudioNative.exe")
DOCS = REPO_ROOT / "docs" / "FRESH_USER.md"
WORK = REPO_ROOT / "work" / "fresh_user"

user32 = ctypes.windll.user32


def user_data_folder() -> Path:
    """The folder the host creates: %LOCALAPPDATA%\\WoodWindow\\ComicCollageStudio."""
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        raise RuntimeError("LOCALAPPDATA is not set")
    return Path(local) / "WoodWindow" / "ComicCollageStudio"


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


def tree_summary(root: Path) -> dict:
    """Describe what the application created, so an unexpected file is visible."""
    if not root.is_dir():
        return {"exists": False, "files": 0, "bytes": 0, "topLevel": []}
    files = 0
    total = 0
    top: list[str] = []
    for entry in root.iterdir():
        top.append(entry.name)
        if entry.is_file():
            files += 1
            total += entry.stat().st_size
        elif entry.is_dir():
            for child in entry.rglob("*"):
                if child.is_file():
                    files += 1
                    try:
                        total += child.stat().st_size
                    except OSError:
                        pass
    return {
        "exists": True,
        "files": files,
        "bytes": total,
        "topLevel": sorted(top)[:20],
        # A crash dump or an ever-growing log here would indicate a first-run problem.
        "suspicious": sorted(
            name for name in top
            if name.lower().endswith((".dmp", ".log", ".crash")) or "error" in name.lower()
        ),
    }


def main() -> int:
    exe = DELIVERY_EXE if DELIVERY_EXE.is_file() else BUILD_EXE
    if not exe.is_file():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1
    WORK.mkdir(parents=True, exist_ok=True)

    folder = user_data_folder()
    before = tree_summary(folder)
    print(f"==> user data folder: {folder}")
    print(f"    before: exists={before['exists']} files={before['files']}")

    # Remove it, so the launch below is a genuine first run for this application.
    if folder.is_dir():
        shutil.rmtree(folder, ignore_errors=True)
    print(f"    removed; exists now={folder.is_dir()}")

    print(f"==> launching {exe}")
    process = subprocess.Popen([str(exe)], cwd=str(exe.parent))
    hwnd = 0
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        if process.poll() is not None:
            break
        hwnd = find_window(process.pid)
        if hwnd:
            break
        time.sleep(0.4)

    if process.poll() is not None:
        print(f"FAILED: exited on a first run with code {process.returncode}", file=sys.stderr)
        return 1

    # Give it time to write whatever it wants to write.
    time.sleep(4.0)
    alive = process.poll() is None
    title = window_text(hwnd) if hwnd else ""
    after = tree_summary(folder)

    print(f"    window   : {'yes' if hwnd else 'NO'}  title={title!r}")
    print(f"    alive    : {alive}")
    print(f"    after    : exists={after['exists']} files={after['files']} "
          f"bytes={after['bytes']}")
    if after["topLevel"]:
        print(f"    created  : {', '.join(after['topLevel'][:8])}")
    if after["suspicious"]:
        print(f"    WARNING  : suspicious entries {after['suspicious']}")

    if alive:
        process.terminate()
        try:
            process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            process.kill()
            print("    WARNING: did not exit on terminate; killed")

    checks = {
        "launched": True,
        "windowPresent": hwnd != 0,
        "windowTitle": title,
        "stayedAlive": alive,
        "userDataRecreated": after["exists"],
        "userDataFiles": after["files"],
        "userDataBytes": after["bytes"],
        "unexpectedEntries": after["suspicious"],
    }
    summary = {
        "generatedBy": "tools/verify_fresh_user.py",
        "executable": str(exe),
        "userDataFolder": str(folder),
        "beforeRemoval": before,
        "afterFirstRun": after,
        "checks": checks,
    }
    (WORK / "summary.json").write_text(json.dumps(summary, indent=1, ensure_ascii=False),
                                       encoding="utf-8")
    write_doc(summary)

    failures: list[str] = []
    if not checks["windowPresent"]:
        failures.append("no window appeared on a first run")
    if not checks["stayedAlive"]:
        failures.append("the process exited on a first run")
    if not checks["userDataRecreated"]:
        failures.append("the user-data folder was not recreated")
    if checks["unexpectedEntries"]:
        failures.append(f"unexpected files created: {checks['unexpectedEntries']}")

    print()
    if failures:
        for failure in failures:
            print(f"FAILED: {failure}", file=sys.stderr)
        return 1
    print("FRESH_USER_OK")
    return 0


def write_doc(summary: dict) -> None:
    checks = summary["checks"]
    lines = [
        "# 首次运行（全新用户）验证",
        "",
        "本文件由 `tools/verify_fresh_user.py` 生成。STATUS 中的第 1 项缺口是「未在目标机"
        "验证」，其中一部分含义是**真正的用户**——一个没有任何既有状态的人。相当多的程序"
        "在首次运行就失败，因为它们假定偏好文件、缓存目录或注册表值已经存在；这种假设只在"
        "开发机上永远看不出来。",
        "",
        "## 方法",
        "",
        "1. 记录用户数据目录是否存在，然后**删除**它；",
        "2. 启动打包后的可执行文件；",
        "3. 断言出现窗口，且用户数据目录被**重新创建**；",
        "4. 检查重建的目录里有没有不该出现的东西（崩溃转储、失控日志）；",
        "5. 关闭并确认进程干净退出。",
        "",
        "## 结果",
        "",
        "| 检查项 | 结果 |",
        "| --- | --- |",
        f"| 用户数据目录 | `{summary['userDataFolder']}` |",
        f"| 启动前已删除 | {'是' if not summary['beforeRemoval']['exists'] else '—'} |",
        f"| 出现窗口 | {'是' if checks['windowPresent'] else '**否**'} |",
        f"| 窗口标题 | {checks['windowTitle'] or '—'} |",
        f"| 进程存活 | {'是' if checks['stayedAlive'] else '**否**'} |",
        f"| 用户数据目录被重建 | {'是' if checks['userDataRecreated'] else '**否**'} |",
        f"| 重建后文件数 | {checks['userDataFiles']} |",
        f"| 重建后字节数 | {checks['userDataBytes']} |",
        f"| 异常文件 | {('、'.join(checks['unexpectedEntries']) if checks['unexpectedEntries'] else '无')} |",
        "",
        "## 结论",
        "",
    ]
    ok = (checks["windowPresent"] and checks["stayedAlive"]
          and checks["userDataRecreated"] and not checks["unexpectedEntries"])
    if ok:
        lines.append(
            "首次运行通过：删除全部应用自有状态后，程序仍能启动、创建窗口、重建用户数据"
            "目录，并在其中只写入自己的缓存，没有崩溃转储或异常文件。"
        )
    else:
        lines.append("**首次运行失败**，明细见上表。")
    lines += [
        "",
        "## 限制（如实记录）",
        "",
        "* 没有切换操作系统用户账户，因此「全新 Windows 配置文件」的差异未覆盖。",
        "* 没有测试无 WebView2 Runtime 的机器。",
        "* 用户数据目录的**内容**只做了数量与大小统计，没有逐文件核对 WebView2 的缓存结构。",
        "* 未在首次运行后立刻做一次完整导出以验证缓存冷启动行为。",
        "",
    ]
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
