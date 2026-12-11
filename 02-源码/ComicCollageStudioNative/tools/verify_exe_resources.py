"""Verify the executable carries the resources 04 §3 requires.

Three things are easy to lose silently because nothing in the build fails without them:

  * the **manifest** declaring DPI awareness and longPathAware — without it the process is
    not DPI-aware at the OS level and paths over MAX_PATH behave inconsistently, even though
    the code attempts both;
  * the **icon** — a missing icon is invisible until a user sees a generic EXE in Explorer;
  * the **version resource** — blank Properties fields look unfinished, and `Unsigned build`
    in the copyright field is the honest counterpart to having no signature.

Rather than eyeballing the built file, this reads the PE resource directory and the manifest
bytes, so a regression fails the check.

Usage:

    python tools/verify_exe_resources.py [--exe PATH]

Exit code 0 only when every requirement is present.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
WORKSPACE_ROOT = REPO_ROOT.parent.parent
DEFAULT_EXE = (WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative" / "portable-x64"
               / "ComicCollageStudioNative.exe")
BUILD_EXE = (REPO_ROOT.parent / ".build" / "windows-x64-release" / "bin"
             / "ComicCollageStudioNative.exe")
DOCS = REPO_ROOT / "docs" / "EXE_RESOURCES.md"

# Declarations the manifest must contain, and why each matters.
REQUIRED_MANIFEST = {
    b"longPathAware": "长路径支持：超过 MAX_PATH 的路径需要进程级声明才会稳定工作",
    b"dpiAwareness": "DPI 感知：缺少时 Windows 会位图拉伸窗口，150/200% 下界面变模糊",
    b"permonitorv2": "per-monitor v2：WebView2 宿主在多显示器/缩放下必须用这一档",
    b"asInvoker": "不请求提权：程序是每用户安装，请求提权会破坏普通用户的使用",
    b"ComicCollageStudio": "程序集标识：区分于通用 EXE",
}

REQUIRED_VERSION_FIELDS = [
    "FileDescription", "ProductName", "FileVersion", "CompanyName", "LegalCopyright",
]


def read_pe_resources(data: bytes) -> dict:
    """Report which resource types the PE contains.

    Returns a mapping of resource type id -> list of names/ids, so the presence of an icon
    group (RT_GROUP_ICON = 14) and a manifest (RT_MANIFEST = 24) can be asserted.
    """
    if len(data) < 0x40 or data[:2] != b"MZ":
        return {}
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew : e_lfanew + 4] != b"PE\0\0":
        return {}
    section_count = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    optional_offset = e_lfanew + 24
    magic = struct.unpack_from("<H", data, optional_offset)[0]
    pe32_plus = magic == 0x20B
    # Resource directory is data directory index 2.
    dd_offset = optional_offset + (112 if pe32_plus else 96)
    resource_rva, resource_size = struct.unpack_from("<II", data, dd_offset + 16)
    if resource_rva == 0 or resource_size == 0:
        return {}

    section_offset = optional_offset + struct.unpack_from("<H", data, e_lfanew + 20)[0]
    sections = []
    for index in range(section_count):
        base = section_offset + index * 40
        if base + 40 > len(data):
            break
        virtual_size, virtual_address = struct.unpack_from("<II", data, base + 8)
        raw_size, raw_pointer = struct.unpack_from("<II", data, base + 16)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_pointer))

    def rva_to_offset(rva: int) -> int | None:
        for virtual_address, span, raw_pointer in sections:
            if virtual_address <= rva < virtual_address + span:
                return raw_pointer + (rva - virtual_address)
        return None

    base_offset = rva_to_offset(resource_rva)
    if base_offset is None:
        return {}

    resources: dict[int, list[str]] = {}

    def walk(offset: int, depth: int, type_id: int = -1) -> None:
        if depth > 2:
            return
        directory = base_offset + offset
        if directory + 16 > len(data):
            return
        named = struct.unpack_from("<H", data, directory + 12)[0]
        id_count = struct.unpack_from("<H", data, directory + 14)[0]
        for index in range(named + id_count):
            entry = directory + 16 + index * 8
            if entry + 8 > len(data):
                return
            name_field, data_field = struct.unpack_from("<II", data, entry)
            current_type = type_id if type_id >= 0 else (name_field & 0x7FFFFFFF)
            is_directory = (data_field & 0x80000000) != 0
            if is_directory:
                walk(data_field & 0x7FFFFFFF, depth + 1, current_type)
            else:
                resources.setdefault(current_type, []).append(str(name_field & 0x7FFFFFFF))

    walk(0, 0)
    return resources


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=None)
    args = parser.parse_args()

    exe = Path(args.exe) if args.exe else (
        DEFAULT_EXE if DEFAULT_EXE.is_file() else BUILD_EXE)
    if not exe.is_file():
        print(f"error: executable not found: {exe}", file=sys.stderr)
        return 1

    data = exe.read_bytes()
    checks: list[dict] = []
    problems: list[str] = []

    def check(name: str, passed: bool, detail: str) -> None:
        checks.append({"name": name, "passed": passed, "detail": detail})
        if not passed:
            problems.append(f"{name}: {detail}")
        print(f"  {'ok  ' if passed else 'FAIL'} {name:<26} {detail}")

    print(f"==> inspecting {exe}")

    # 1. Manifest declarations.
    print("==> manifest")
    for token, reason in REQUIRED_MANIFEST.items():
        check(f"manifest {token.decode()}",
              token in data,
              "present" if token in data else f"MISSING - {reason}")

    # 2. Icon.
    print("==> icon")
    resources = read_pe_resources(data)
    has_icon = 14 in resources and bool(resources[14])
    check("RT_GROUP_ICON", has_icon,
          f"{len(resources.get(14, []))} icon group(s)" if has_icon else "no icon resource")
    has_icon_images = 3 in resources and bool(resources[3])
    check("RT_ICON images", has_icon_images,
          f"{len(resources.get(3, []))} icon image(s)" if has_icon_images else "no icon images")

    # 3. Manifest resource present as RT_MANIFEST (24), not merely as bytes.
    check("RT_MANIFEST", 24 in resources and bool(resources[24]),
          f"resource id(s) {resources.get(24, [])}" if 24 in resources else "absent")

    # 4. Version resource.
    print("==> version info")
    check("RT_VERSION", 16 in resources and bool(resources[16]),
          "present" if 16 in resources else "absent")
    for field in REQUIRED_VERSION_FIELDS:
        # Version strings are stored UTF-16 in the resource.
        needle = field.encode("utf-16-le")
        check(f"version {field}", needle in data,
              "present" if needle in data else "MISSING from the version resource")

    # 5. Honest signature status: the build is unsigned and must say so.
    print("==> signature")
    signature_absent = b"pkcs7" not in data.lower()
    # Version strings live in the resource as UTF-16, so an ASCII search reports a false
    # miss. Check both encodings and accept either.
    unsigned_declared = (b"Unsigned build" in data
                         or "Unsigned build".encode("utf-16-le") in data)
    check("unsigned declared", unsigned_declared,
          "copyright states 'Unsigned build'" if unsigned_declared
          else "MISSING - an unsigned build must not imply a trusted publisher")
    check("no embedded signature", signature_absent,
          "no signature block" if signature_absent else "a signature block is present")

    write_doc(exe, checks, resources)
    print(f"\nwrote {DOCS}")

    if problems:
        print(f"\nFAILED: {len(problems)} requirement(s) missing", file=sys.stderr)
        return 1
    print("EXE_RESOURCES_OK")
    return 0


def write_doc(exe: Path, checks: list[dict], resources: dict) -> None:
    lines = [
        "# 可执行文件资源检查",
        "",
        "本文件由 `tools/verify_exe_resources.py` 生成。它直接读取 PE 资源目录与清单字节，"
        "而不是凭印象断言，因此回归会失败而不是被忽略。",
        "",
        "04 §3 要求：**「Windows 主入口使用 Unicode API，启用正确 DPI awareness、长路径相关 "
        "manifest 和图标」**。这三项在构建时都不会因为缺失而报错，所以需要一个显式检查。",
        "",
        "## 为什么每一项都重要",
        "",
        "| 声明 | 缺失的后果 |",
        "| --- | --- |",
        "| `longPathAware` | 超过 MAX_PATH 的路径行为不确定；程序的深路径输出正是依赖它 |",
        "| `dpiAwareness` / `permonitorv2` | Windows 会位图拉伸窗口，150/200% 下界面模糊，多显示器下更明显 |",
        "| `asInvoker` | 请求提权会破坏每用户安装；普通用户无法运行 |",
        "| 图标 | 资源管理器与任务栏显示通用 EXE 图标，看起来像未完成 |",
        "| 版本资源 | 属性页一片空白，无法判断版本 |",
        "| `Unsigned build` | 04 §3 禁止在无签名时暗示可信发布者 |",
        "",
        "## 检查结果",
        "",
        f"可执行文件：`{exe}`",
        "",
        "| 检查项 | 结果 | 说明 |",
        "| --- | --- | --- |",
    ]
    for entry in checks:
        verdict = "通过" if entry["passed"] else "**失败**"
        lines.append(f"| `{entry['name']}` | {verdict} | {entry['detail']} |")
    lines += [
        "",
        "## PE 资源类型",
        "",
        "| 类型 ID | 含义 | 数量 |",
        "| ---: | --- | ---: |",
    ]
    type_names = {
        3: "RT_ICON（图标图像）",
        14: "RT_GROUP_ICON（图标组）",
        16: "RT_VERSION（版本信息）",
        24: "RT_MANIFEST（应用程序清单）",
    }
    for type_id in sorted(resources):
        lines.append(f"| {type_id} | {type_names.get(type_id, '其他')} | {len(resources[type_id])} |")
    lines += [
        "",
        "## 未做的检查",
        "",
        "* **签名验证**：本构建未签名。检查只断言「没有签名块」且版权字段写明未签名，"
        "不暗示已签名或可信。",
        "* **图标在各 DPI 下的实际观感**：生成过程见 `tools/make_icon.py`，包含 7 个尺寸；"
        "系统如何选择尺寸不在本检查范围。",
        "* **清单在旧版 Windows 上的行为**：只声明了 Windows 10/11，更早系统未验证。",
        "",
    ]
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
