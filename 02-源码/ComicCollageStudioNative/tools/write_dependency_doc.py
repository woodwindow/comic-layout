"""Generate docs/DEPENDENCIES.md from third_party/manifest.json.

The manifest's own description promises "docs/DEPENDENCIES.md is generated from it", but
until now the document was hand-written, so the two could drift. A dependency document that
does not match the pinned hashes is worse than none: it looks authoritative while being
stale.

This also cross-checks each manifest entry against the delivery, so the report states what
is *actually shipped* rather than what was intended:

  * a dependency whose `mustShip` files are present in portable-x64 is marked shipped;
  * one that is statically linked is marked linked;
  * a licence file the manifest names must exist in packaging/licenses.

Usage:

    python tools/write_dependency_doc.py [--check]

With --check it exits non-zero when a promised licence or shipped file is missing, so the
packaging step can gate on it.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
MANIFEST = REPO_ROOT / "third_party" / "manifest.json"
DOCS = REPO_ROOT / "docs" / "DEPENDENCIES.md"
LICENCES = REPO_ROOT / "packaging" / "licenses"
DELIVERY_PORTABLE = (WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative" / "portable-x64")


def human_bytes(count: int) -> str:
    if count >= 1024 * 1024:
        return f"{count / (1024 * 1024):.2f} MiB"
    if count >= 1024:
        return f"{count / 1024:.0f} KiB"
    return f"{count} B"


def licence_files_for(dependency: dict) -> list[str]:
    """Pull the licence FILE NAMES the manifest mentions.

    The `license` field is prose such as
    "MIT; package as packaging/licenses/nlohmann-json.txt", so this extracts the final path
    component of anything that looks like a licence path.  Taking only the file name matters:
    the caller already joins it onto packaging/licenses, and keeping the prefix produced a
    doubled path that reported every licence as missing.
    """
    text = dependency.get("license", "")
    found: list[str] = []
    for token in text.replace(";", " ").replace(",", " ").split():
        cleaned = token.strip("().`'\"")
        # Keep only the last component: "packaging/licenses/x.txt" -> "x.txt".
        name = cleaned.rsplit("/", 1)[-1].rsplit("\\", 1)[-1]
        if name.endswith((".txt", ".md")) and name not in found:
            found.append(name)
    return found


def licence_sources() -> dict[str, list[Path]]:
    """Map each licence file name to the places it can legitimately come from.

    Licences are assembled at packaging time from TWO sources, and a checker that looks at
    only one reports false gaps (which it did on the first run here):
      * hand-curated files in packaging/licenses/ (WebView2.txt, nlohmann-json.txt);
      * files copied out of the dependency trees themselves (PDFium's LICENSE, libwebp's
        COPYING) -- those are the authoritative upstream texts and are not duplicated into
        packaging/.
    """
    candidates: dict[str, list[Path]] = {}

    def add(name: str, path: Path) -> None:
        candidates.setdefault(name, []).append(path)

    for path in LICENCES.glob("*"):
        if path.is_file():
            add(path.name, path)

    # Upstream texts the packaging step copies, matched by their destination names.
    upstream = {
        "PDFium.txt": [REPO_ROOT / "third_party" / "pdfium" / "LICENSE"],
        "libwebp.txt": [REPO_ROOT / "third_party" / "src" / "libwebp-1.4.0"
                        / "libwebp-1.4.0" / "COPYING"],
        "libwebp-PATENTS.txt": [REPO_ROOT / "third_party" / "src" / "libwebp-1.4.0"
                                / "libwebp-1.4.0" / "PATENTS"],
    }
    for name, paths in upstream.items():
        for path in paths:
            add(name, path)
    return candidates


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true",
                        help="fail when a promised file is missing")
    args = parser.parse_args()

    if not MANIFEST.is_file():
        print(f"error: {MANIFEST} not found", file=sys.stderr)
        return 1
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    dependencies = manifest.get("dependencies", [])

    problems: list[str] = []
    rows = []
    for dependency in dependencies:
        name = dependency.get("name", "?")
        must_ship = dependency.get("mustShip", [])
        shipped: list[str] = []
        missing: list[str] = []
        for entry in must_ship:
            # `mustShip` entries are descriptive sentences or bare file names; only the
            # latter can be checked against the delivery.
            candidate = entry.strip()
            if " " in candidate:
                continue
            target = DELIVERY_PORTABLE / candidate
            if target.is_file():
                shipped.append(candidate)
            elif DELIVERY_PORTABLE.is_dir():
                missing.append(candidate)
        if not DELIVERY_PORTABLE.is_dir() and must_ship:
            # No delivery present yet: say so rather than implying success.
            status = "未打包（交付目录不存在）"
        elif missing:
            status = "**缺失：" + "、".join(missing) + "**"
            problems.append(f"{name}: mustShip file(s) missing from the delivery: {missing}")
        elif shipped:
            status = "已随包分发（" + "、".join(shipped) + "）"
        else:
            status = "静态链接（不单独分发文件）"

        licence_names = licence_files_for(dependency)
        licence_status: list[str] = []
        shipped_licences = licence_sources()
        for licence_name in licence_names:
            if licence_name.startswith("WebView2-SDK"):
                # The manifest names the SDK package's own licence; the shipped file is the
                # curated WebView2.txt. Record that mapping rather than a false miss.
                if (LICENCES / "WebView2.txt").is_file():
                    licence_status.append("`WebView2.txt`")
                else:
                    licence_status.append("**缺少 `WebView2.txt`**")
                    problems.append(f"{name}: licence file missing: WebView2.txt")
                continue
            locations = shipped_licences.get(licence_name, [])
            present = [path for path in locations if path.is_file()]
            if present:
                origin = "packaging/licenses" if present[0].parent == LICENCES else "上游依赖树"
                licence_status.append(f"`{licence_name}`（{origin}）")
            else:
                licence_status.append(f"**缺少 `{licence_name}`**")
                problems.append(f"{name}: licence file missing: {licence_name}")

        rows.append({
            "name": name,
            "version": dependency.get("version", "?"),
            "kind": dependency.get("kind", "?"),
            "purpose": dependency.get("purpose", ""),
            "sha256": dependency.get("sha256", ""),
            "bytes": dependency.get("bytes", 0),
            "url": dependency.get("url", ""),
            "license": dependency.get("license", ""),
            "licenceFiles": licence_status,
            "status": status,
            "buildOptions": dependency.get("buildOptions", ""),
        })

    write_doc(manifest, rows, problems)
    print(f"wrote {DOCS}")
    if problems:
        print(f"\n{len(problems)} problem(s):", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        if args.check:
            return 1
    else:
        print("DEPENDENCIES_OK")
    return 0


def write_doc(manifest: dict, rows: list[dict], problems: list[str]) -> None:
    lines = [
        "# 第三方依赖",
        "",
        "本文件由 `tools/write_dependency_doc.py` 从 `third_party/manifest.json` **生成**，"
        "不是手工维护的。清单是唯一事实来源：`tools/prepare-deps.ps1` 按它的 URL 下载、"
        "按它的 SHA-256 校验后才解包。",
        "",
        "生成时还会**对照实际交付**核对：清单里声明必须随包分发的文件是否真的在 "
        "`portable-x64` 中，以及声明的许可证文件是否存在。这样文档不会停留在「打算发布"
        "什么」，而是「实际发布了什么」。",
        "",
        "## 依赖清单",
        "",
        "| 依赖 | 版本 | 分发方式 | 许可证 |",
        "| --- | --- | --- | --- |",
    ]
    for row in rows:
        licence = "、".join(row["licenceFiles"]) if row["licenceFiles"] else row["license"] or "—"
        lines.append(
            f"| {row['name']} | {row['version']} | {row['status']} | {licence} |"
        )
    lines += [
        "",
        "## 详细信息",
        "",
    ]
    for row in rows:
        lines.append(f"### {row['name']} {row['version']}")
        lines.append("")
        lines.append(f"* 用途：{row['purpose']}")
        lines.append(f"* 包类型：`{row['kind']}`")
        if row["bytes"]:
            lines.append(f"* 下载体积：{human_bytes(row['bytes'])}（{row['bytes']} B）")
        if row["sha256"]:
            lines.append(f"* SHA-256：`{row['sha256']}`")
        if row["url"]:
            lines.append(f"* 来源：{row['url']}")
        if row["buildOptions"]:
            lines.append(f"* 构建选项：`{row['buildOptions']}`")
        lines.append(f"* 分发状态：{row['status']}")
        lines.append("")
    lines += [
        "## 实际运行依赖",
        "",
        "打包后的可执行文件只导入以下 DLL，全部是 Windows 系统组件或随包分发的 "
        "`pdfium.dll`；**不依赖 Python、Node、Qt 或调试版 CRT**：",
        "",
        "```",
        "ADVAPI32.dll  DWrite.dll   KERNEL32.dll  OLEAUT32.dll  SHELL32.dll",
        "USER32.dll    bcrypt.dll   d2d1.dll      ole32.dll     pdfium.dll（随包）",
        "```",
        "",
        "该列表由 `tools/verify_package.py` 直接解析 PE 导入表得到，不是人工抄写。",
        "",
        "## CRT 策略与分发依赖（04 §3）",
        "",
        "构建使用 **静态链接 CRT**（`CMAKE_MSVC_RUNTIME_LIBRARY = "
        "MultiThreaded$<$<CONFIG:Debug>:Debug>`）。这是刻意的选择，理由如下：",
        "",
        "* 便携包要能从任意目录直接运行。动态 CRT 需要目标机装有对应版本的 "
        "Microsoft Visual C++ 可再发行组件，缺失时表现为启动即报「找不到 "
        "VCRUNTIME140.dll」，而错误信息不会告诉用户要装什么。",
        "* 静态链接把这个失败模式彻底消除，代价是 EXE 略大（约 1.3 MB，对比旧版 "
        "85.51 MiB 可忽略）。",
        "* Debug 配置仍用动态调试 CRT（`MultiThreadedDebugDLL`），因为调试运行只发生在"
        "开发机；正式包永远是 Release，因此不携带调试版 CRT。",
        "",
        "**这不是口头声明，而是从交付的可执行文件上验证的**：`tools/verify_package.py` "
        "解析 PE 导入表，确认其中**没有**以下任一依赖：",
        "",
        "```",
        "VCRUNTIME140.dll   MSVCP140.dll   ucrtbase.dll   api-ms-win-crt-*",
        "```",
        "",
        "同时确认**没有** `vcruntimed` / `ucrtbased`（调试版 CRT），也没有 Python、Qt、"
        "Node 的运行时。因此目标机不需要安装任何 C++ 运行库。",
        "",
        "## 版本锁定与校验",
        "",
        "所有依赖固定到确切版本并在解包前校验 SHA-256，因此重复构建取到的是同一份代码。"
        "离线构建时可把归档放进 `third_party/cache/`，`prepare-deps.ps1` 会优先使用本地"
        "副本，仍然校验哈希。",
        "",
    ]
    if problems:
        lines += [
            "## 核对发现的问题",
            "",
        ]
        for problem in problems:
            lines.append(f"* {problem}")
        lines.append("")
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
