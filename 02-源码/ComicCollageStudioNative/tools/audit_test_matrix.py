#!/usr/bin/env python3
"""Audit the test matrix in 05 §2 against what the suites actually assert.

05 §2 lists about fifteen scopes. Reading the suite names is not enough: a test called
"split export" might only cover the even-width case. This script maps each required scope
to the test cases that claim it, so a missing branch is visible instead of assumed.

It is an AUDIT, not a proof: a matching test name does not guarantee the assertion is
adequate. Its job is to surface gaps so they can be read and judged, which is why it
prints the matched case names rather than a percentage.

Usage:

    python tools/audit_test_matrix.py [--write]
"""

from __future__ import annotations

import argparse
import re
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TESTS = REPO_ROOT / "tests" / "native"
DOCS = REPO_ROOT / "docs" / "TEST_MATRIX_AUDIT.md"

# Each scope from 05 §2, with the key cases it names and the keywords that would identify a
# test covering them. The keywords are deliberately concrete: "split" alone is too broad,
# so the odd-width and direction rules are listed separately.
MATRIX = [
    {
        "scope": "扫描排序",
        "required": ["1/2/10", "大小写", "中文", "超长数字", "同排序键", "各工作区格式差异"],
        "keywords": ["natural", "1/2/10", "case insensitive", "casefold", "equal keys",
                     "extension", "policy", "filesystem-order"],
    },
    {
        "scope": "排序导出",
        "required": ["正倒序", "跨页拖拽", "点击/取消/再选", "合并/分目录", "起始号", "冲突"],
        "keywords": ["sort export", "start number", "digit width", "separate directories",
                     "source hash", "ordered"],
    },
    {
        "scope": "图片选取",
        "required": ["横竖方", "GIF首帧", "tif/tiff", "碰撞", "缩略图失败"],
        "keywords": ["selection export", "collision", "_00", "first frame", "gif",
                     "landscape"],
    },
    {
        "scope": "分割",
        "required": ["奇偶宽", "1px极限", "EXIF1-8", "国/日漫", "批处理固定策略"],
        "keywords": ["extra pixel", "odd width", "chinese direction", "exif",
                     "batch_compatible", "split"],
    },
    {
        "scope": "拼贴页序",
        "required": ["装订x方向x打印顺序", "页数0-17", "每组纸张2-5"],
        "keywords": ["page order", "saddle", "print order", "blank", "group", "golden"],
    },
    {
        "scope": "特殊页",
        "required": ["_01章节", "普通下划线", "空白", "重复路径", "长文件名"],
        "keywords": ["chapter", "_01", "blank", "duplicate", "long name"],
    },
    {
        "scope": "拼贴几何",
        "required": ["A4/A3", "边距间距极限", "字体偏移", "国/日漫"],
        "keywords": ["layout", "geometry", "rect", "margin", "spacing", "golden"],
    },
    {
        "scope": "DPI",
        "required": ["拼贴72/300/600", "封面300/600", "混合DPI", "PDF尺寸"],
        "keywords": ["dpi", "300", "metadata", "pdf size"],
    },
    {
        "scope": "图片格式",
        "required": ["PNG透明", "JPEG EXIF/ICC/CMYK", "BMP", "WebP", "TIFF", "GIF选取"],
        "keywords": ["png", "jpeg", "bmp", "webp", "tiff", "gif", "alpha", "format"],
    },
    {
        "scope": "封面",
        "required": ["普通/拼贴/双页", "勒口开关", "书脊0/小数", "展开>画布", "负偏移"],
        "keywords": ["cover", "flap", "spine", "unfold", "canvas", "golden"],
    },
    {
        "scope": "PDF",
        "required": ["空输入", "多页", "不同尺寸", "密码/损坏", "指定DPI", "取消"],
        "keywords": ["pdf", "password", "corrupt", "multi-page", "dpi"],
    },
    {
        "scope": "批处理",
        "required": ["顺序非法", "阶段失败", "空产物", "已有数字目录", "保留标记", "依赖阻断"],
        "keywords": ["pipeline", "blocked", "stale", "isolation", "terminal", "type mismatch"],
    },
    {
        "scope": "文件安全",
        "required": ["同源目标", "嵌套", "跨卷", "已有输出", "长路径", "中文", "只读", "磁盘满"],
        "keywords": ["long path", "overlap", "source inside", "read-only", "disk", "unicode"],
    },
    {
        "scope": "文件变化",
        "required": ["预览后替换", "执行中删除", "同大小mtime变更", "恢复时变化"],
        "keywords": ["deleted mid-run", "changed", "stale", "source changed", "missing"],
    },
    {
        "scope": "任务状态",
        "required": ["多次提交", "取消竞态", "关闭窗口", "旧预览晚到", "事件丢失重连"],
        "keywords": ["job", "cancel", "queue", "limit", "cancel"],
    },
    {
        "scope": "持久化",
        "required": ["损坏JSON", "旧任务名/字符串值", "缺失资产", "写入失败", "未知字段"],
        "keywords": ["project", "migrate", "schema", "unknown field", "corrupt", "legacy"],
    },
    {
        "scope": "宿主",
        "required": ["Runtime缺失", "无网络", "非管理员", "100/150/200%DPI", "键盘操作"],
        "keywords": ["dpi scaling", "runtime", "webview"],
        # Not a C++ TEST_CASE: the host matrix needs a real window, so it is verified by
        # these scripts against the built executable.
        "script_evidence": [
            "tools/verify_dpi_scaling.py (layout at three window sizes against the packaged EXE)",
            "tools/capture_workspaces.py (all eight panels render, process stays alive)",
            "tools/measure_webview_tree.py (WebView2 child processes appear)",
            "native/host/src/webview_host.cpp: webview2_runtime_available() gates a native MessageBoxW",
        ],
    },
    {
        "scope": "发布",
        "required": ["无Python/Node目标机", "干净目录解压启动"],
        "keywords": ["verify_package", "launch", "zip"],
        "script_evidence": [
            "tools/verify_package.py (PE imports prove no Python/Qt/Node/debug CRT; "
            "launches the packaged EXE; extracts the zip to a clean temp dir)",
        ],
    },
]


def collect_cases() -> list[tuple[str, str]]:
    """Return (file, case name) for every TEST_CASE in the native suites."""
    cases: list[tuple[str, str]] = []
    pattern = re.compile(r'TEST_CASE\(\s*"([^"]+)"')
    for path in sorted(TESTS.glob("*.cpp")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in pattern.finditer(text):
            cases.append((path.name, match.group(1)))
    return cases


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--write", action="store_true", help="write docs/TEST_MATRIX_AUDIT.md")
    args = parser.parse_args()

    cases = collect_cases()
    print(f"==> {len(cases)} test cases across {len({c[0] for c in cases})} suites")

    results = []
    for entry in MATRIX:
        matched: list[str] = []
        for filename, name in cases:
            lowered = name.lower()
            if any(keyword.lower() in lowered for keyword in entry["keywords"]):
                matched.append(f"{filename}: {name}")
        missing = [
            item for item in entry["required"]
            if not any(item.lower().split("/")[0] in name.lower() for name in matched)
        ]
        results.append({**entry, "matches": matched, "unclear": missing})
        print(f"  {entry['scope']:<10} {len(matched):2d} matching case(s)")

    if args.write:
        lines = [
            "# 测试矩阵覆盖审计",
            "",
            "本文件由 `tools/audit_test_matrix.py` 生成。它把 05 §2 的每个范围映射到实际"
            "存在的测试用例，用来**暴露缺口**，而不是证明覆盖充分——测试名称匹配不等于"
            "断言充分，因此下面列出的是名称与要求，供人工判断。",
            "",
            f"总计 {len(cases)} 个测试用例，来自 {len({c[0] for c in cases})} 个套件。",
            "",
            "## 覆盖映射",
            "",
        ]
        for entry in results:
            lines.append(f"### {entry['scope']}")
            lines.append("")
            lines.append("要求：" + "、".join(entry["required"]))
            lines.append("")
            if entry.get("script_evidence"):
                lines.append("由脚本而非 TEST_CASE 覆盖：")
                lines.append("")
                for item in entry["script_evidence"]:
                    lines.append(f"* {item}")
                lines.append("")
            if entry["matches"]:
                lines.append("匹配到的用例：")
                lines.append("")
                for item in entry["matches"]:
                    lines.append(f"* `{item}`")
            elif not entry.get("script_evidence"):
                lines.append("**没有匹配到任何用例。**")
            lines.append("")
            if entry["unclear"]:
                lines.append(
                    "名称中未直接体现的要求（不等于未测试，但需要人工确认）："
                    + "、".join(entry["unclear"])
                )
                lines.append("")
        DOCS.write_text("\n".join(lines), encoding="utf-8")
        print(f"wrote {DOCS}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
