"""Catch documentation that contradicts the delivered state.

Three separate rounds of this project shipped documents that were true when written and
false when delivered:

  * KNOWN_ISSUES.md listed six workspaces as placeholders long after all eight worked;
  * TEST_REPORT.md and PERFORMANCE_REPORT.md listed measurements as 未执行 that had since
    been made;
  * COMPATIBILITY_DIFFS.md claimed "no image has been decoded, rendered or encoded by the
    native side yet".

A stale document is worse than a missing one: a reviewer trusts the reports most, so a
report understating the product is actively misleading. Reviewing prose by hand does not
scale and clearly did not work.

This script checks the specific falsifiable claims mechanically. Each rule is a phrase that
was true at some milestone, paired with the observable fact that now contradicts it. When a
rule fires, either the document is stale or the code regressed — both need a human, so it
fails rather than guessing which.

Usage:

    python tools/check_docs_truthful.py [--quiet]

Exit code 0 when no stale claim is present.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DOCS = REPO_ROOT / "docs"

# Documents that ship to users or reviewers. Internal notes are excluded deliberately: a
# design discussion may legitimately describe past states.
SHIPPED_DOCS = [
    DOCS / "DELIVERY.md",
    DOCS / "COMPATIBILITY_DIFFS.md",
    DOCS / "STATUS.md",
    DOCS / "KNOWN_ISSUES.md",
    DOCS / "BENCHMARK.md",
    DOCS / "VISUAL_DIFF.md",
    DOCS / "VISUAL_REVIEW.md",
    DOCS / "COMIC_CONTENT_DIFF.md",
    DOCS / "DPI_SCALING.md",
    DOCS / "FRESH_USER.md",
    DOCS / "CLEAN_ENVIRONMENT.md",
    DOCS / "RESOURCE_REPORT.md",
    DOCS / "WEBVIEW_TREE.md",
    DOCS / "PROTOCOL_CONTRACT.md",
    DOCS / "PARAM_USAGE.md",
    DOCS / "DEPENDENCIES.md",
    DOCS / "EXE_RESOURCES.md",
    DOCS / "TEST_MATRIX_AUDIT.md",
]


def frontend_workspaces() -> set[str]:
    """Workspace panels that actually exist."""
    directory = REPO_ROOT / "frontend" / "src" / "workspaces"
    if not directory.is_dir():
        return set()
    return {path.stem for path in directory.glob("*Workspace.svelte")}


def report_files() -> set[str]:
    """Report files that exist in docs/, which is what gets copied to the delivery."""
    return {path.stem for path in DOCS.glob("*.md")}


def router_methods() -> set[str]:
    """Methods the router implements."""
    source = REPO_ROOT / "native" / "application" / "src" / "command_router.cpp"
    if not source.is_file():
        return set()
    text = source.read_text(encoding="utf-8", errors="replace")
    return set(re.findall(r'method == "([a-zA-Z]+\.[a-zA-Z]+)"', text))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    workspaces = frontend_workspaces()
    reports = report_files()
    methods = router_methods()

    problems: list[str] = []
    checked = 0

    # ---- Rule 1: no document may claim the workspace UI is unwired, because it is.
    # The phrase survived in DELIVERY.md and KNOWN_ISSUES.md long after all eight panels
    # were implemented.
    stale_workspace_claims = [
        r"界面尚未接线", r"仍是占位面板", r"仅界面未接", r"尚未接入原生实现",
        r"六个工作区界面", r"workspaces? (are|is) (still )?placeholders?",
    ]
    # ---- Rule 2: claims that a measurement is unexecuted, when its report exists.
    # Matched as "X 未执行/尚未进行" where X names something with a report.
    unexecuted_patterns = {
        "逐像素差异": ["VISUAL_DIFF"],
        "视觉误差阈值": ["VISUAL_DIFF", "COMIC_CONTENT_DIFF"],
        "句柄与内存": ["RESOURCE_REPORT", "WEBVIEW_TREE"],
        "故障注入": ["TEST_REPORT"],
        "超长路径": ["TEST_REPORT"],
        "整书导出": ["BENCHMARK"],
        "缩略图首屏": ["BENCHMARK"],
        "峰值内存": ["BENCHMARK"],
        "取消耗时": ["BENCHMARK"],
    }
    unexecuted_markers = ["未执行", "尚未进行", "未测量", "未实测", "not executed",
                          "not measured", "not done yet"]

    # ---- Rule 3: no document may claim a workspace or method is missing when it exists.
    for document in SHIPPED_DOCS:
        if not document.is_file():
            continue
        text = document.read_text(encoding="utf-8", errors="replace")
        checked += 1
        body_lines = text.splitlines()

        for pattern in stale_workspace_claims:
            for match in re.finditer(pattern, text):
                line_start = text.rfind("\n", 0, match.start()) + 1
                line_end = text.find("\n", match.end())
                line = text[line_start:line_end if line_end > 0 else len(text)].strip()
                # A historical note explaining that a claim WAS wrong is legitimate; it is
                # recognised by naming the past tense explicitly.
                if any(marker in line for marker in ("上一版", "曾声称", "was true at", "previously read")):
                    continue
                problems.append(
                    f"{document.name}: claims the workspace UI is unwired, but "
                    f"{len(workspaces)} panels exist ({sorted(workspaces)[:3]}...): "
                    f'"{line[:100]}"'
                )

        for topic, needed_reports in unexecuted_patterns.items():
            if topic not in text:
                continue
            present = [name for name in needed_reports if name in reports]
            if not present:
                continue
            # Find the sentence containing the topic and an unexecuted marker.
            for match in re.finditer(re.escape(topic), text):
                window_start = max(0, match.start() - 200)
                window_end = min(len(text), match.end() + 200)
                window = text[window_start:window_end]
                if not any(marker in window for marker in unexecuted_markers):
                    continue
                # A line that names the report providing the evidence is a correct
                # cross-reference, not a stale claim.
                if any(name in window for name in present):
                    continue
                problems.append(
                    f"{document.name}: calls '{topic}' unexecuted, but "
                    f"{', '.join(present)}.md exists and measures it"
                )

        # ---- Rule 4: a document stating there is no project persistence, while the
        # methods exist, is stale.
        if re.search(r"(没有|尚未实现|未实现).{0,12}项目持久化", text):
            if "projects.save" in methods and "projects.load" in methods:
                problems.append(
                    f"{document.name}: says project persistence is missing, but "
                    f"projects.save/load are implemented"
                )
        if re.search(r"批量.{0,8}(未实现|未接线|尚未接入)", text):
            if "jobs.start" in methods:
                problems.append(
                    f"{document.name}: says the batch pipeline is unwired, but jobs.start "
                    f"handles runBatch"
                )

    if not args.quiet:
        print(f"==> checked {checked} shipped document(s)")
        print(f"    {len(workspaces)} workspace panel(s), {len(methods)} router method(s), "
              f"{len(reports)} report(s)")

    if problems:
        print(f"\nFAILED: {len(problems)} stale claim(s)", file=sys.stderr)
        seen: set[str] = set()
        for problem in problems:
            if problem in seen:
                continue
            seen.add(problem)
            print(f"  - {problem}", file=sys.stderr)
        print(
            "\nEach item is either a stale document or a code regression; both need a human "
            "decision, so this fails rather than guessing.",
            file=sys.stderr,
        )
        return 1

    if not args.quiet:
        print("DOCS_TRUTHFUL_OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
