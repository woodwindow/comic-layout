"""Check that every parameter the TypeScript client sends is one the router reads.

A different failure class from the field-name contract check: there, the page read a field
the host never sent. Here, the page SENDS a parameter the host ignores — and the host then
quietly uses its default. Nothing errors; the behaviour is just not what the page asked for.

The concrete case that motivated this: `assets.scan` was called with `probeDimensions` and
the router read `withDetails`, so asking for dimensions silently did nothing.

Method: extract the parameter keys the client sends per method from hostClient.ts, extract
the keys the router reads per method from command_router.cpp, and report keys that are sent
but never read. Extra keys the host reads but the client never sends are also reported,
because those are features the UI cannot reach.

Usage:

    python tools/check_param_usage.py
"""

from __future__ import annotations

import json
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
CLIENT = REPO_ROOT / "frontend" / "src" / "lib" / "hostClient.ts"
ROUTER = REPO_ROOT / "native" / "application" / "src" / "command_router.cpp"
DOCS = REPO_ROOT / "docs" / "PARAM_USAGE.md"

# method -> the C++ member function that serves it.
METHOD_FUNCTIONS = {
    "app.initialize": "app_initialize",
    "dialogs.selectDirectory": "dialogs_select_directory",
    "dialogs.selectFiles": "dialogs_select_files",
    "grants.list": "grants_list",
    "files.list": "files_list",
    "assets.scan": "assets_scan",
    "organize.scan": "organize_scan",
    "organize.plan": "organize_plan",
    "plans.buildImposition": "plans_build_imposition",
    "plans.buildCanvas": "plans_build_canvas",
    "previews.request": "previews_request",
    "previews.thumbnail": "previews_thumbnail",
    "jobs.start": "jobs_start",
    "jobs.get": "jobs_get",
    "jobs.cancel": "jobs_cancel",
    "jobs.list": "jobs_list",
    "outputs.preflight": "outputs_preflight",
    "outputs.recover": "outputs_recover",
    "projects.save": "projects_save",
    "projects.load": "projects_load",
    "settings.migrateLegacy": "settings_migrate_legacy",
}

# Parameters the client sends that the router legitimately receives indirectly, or that are
# envelope-level rather than method-level.
ENVELOPE_KEYS = {"protocolVersion", "kind", "requestId", "method", "params"}


def client_sends() -> dict[str, set[str]]:
    """Extract `this.protocol.request<...>('method', { key: ... })` object keys."""
    text = CLIENT.read_text(encoding="utf-8")
    result: dict[str, set[str]] = {}

    # Match the request call and capture the method plus the balanced object literal that
    # follows it.
    for match in re.finditer(r"request<[^>]*>\(\s*\n?\s*'([^']+)'\s*,\s*", text):
        method = match.group(1)
        start = match.end()
        if start >= len(text) or text[start] != "{":
            continue
        depth = 0
        end = start
        for index in range(start, len(text)):
            if text[index] == "{":
                depth += 1
            elif text[index] == "}":
                depth -= 1
                if depth == 0:
                    end = index
                    break
        body = text[start : end + 1]
        keyed: set[str] = set()
        # Top-level keys only: an identifier at depth 1 immediately followed by ':'.
        # The previous version scanned every character position, so `directoryGrantId:`
        # also matched at offsets 1..N and produced fragments like "ectoryGrantId" --
        # a bug in this checker, not in the code it was checking.
        depth = 0
        index = 0
        token = re.compile(r"([A-Za-z_][\w]*)\s*:")
        while index < len(body):
            char = body[index]
            if char == "{":
                depth += 1
                index += 1
                continue
            if char == "}":
                depth -= 1
                index += 1
                continue
            if depth == 1 and (char.isalpha() or char == "_"):
                found = token.match(body, index)
                if found:
                    keyed.add(found.group(1))
                    index = found.end()
                    continue
            index += 1
        # Spreads copy a dynamic bag; record the spread so it is not silently ignored.
        if "..." in body:
            keyed.add("...(spread)")
        result.setdefault(method, set()).update(keyed)
    return result


def router_reads() -> dict[str, set[str]]:
    """Extract the parameter keys each router function reads."""
    text = ROUTER.read_text(encoding="utf-8")
    result: dict[str, set[str]] = {}
    for method, function in METHOD_FUNCTIONS.items():
        start = text.find(f"Json CommandRouter::{function}")
        if start < 0:
            continue
        brace = text.find("{", start)
        depth = 0
        end = len(text)
        for index in range(brace, len(text)):
            if text[index] == "{":
                depth += 1
            elif text[index] == "}":
                depth -= 1
                if depth == 0:
                    end = index
                    break
        body = text[brace:end]
        keys: set[str] = set()
        # contains("key"), value("key", ...), require_string(params, "key", ...)
        keys.update(re.findall(r'contains\(\s*"([A-Za-z_][\w]*)"', body))
        keys.update(re.findall(r'\.value\(\s*"([A-Za-z_][\w]*)"', body))
        keys.update(re.findall(r'params\s*\[\s*"([A-Za-z_][\w]*)"\s*\]', body))
        keys.update(re.findall(r'require_string\([^,]+,\s*"([A-Za-z_][\w]*)"', body))
        keys.update(re.findall(r'optional_(?:int|bool)\([^,]+,\s*"([A-Za-z_][\w]*)"', body))
        result[method] = keys
    return result


def recipe_keys_sent() -> set[str]:
    """plans.buildImposition spreads a recipe object, whose keys come from the callers.

    Those keys are validated by recipe_from_params, so they count as read.
    """
    text = ROUTER.read_text(encoding="utf-8")
    start = text.find("recipe_from_params")
    if start < 0:
        return set()
    # Recipe keys are read across several helpers; take the union of quoted keys in the
    # recipe-related region plus the known field names used by the protocol.
    region = text[start : start + 12000]
    keys: set[str] = set()
    keys.update(re.findall(r'contains\(\s*"([A-Za-z_][\w]*)"', region))
    keys.update(re.findall(r'\.value\(\s*"([A-Za-z_][\w]*)"', region))
    keys.update(re.findall(r'require_string\([^,]+,\s*"([A-Za-z_][\w]*)"', region))
    keys.update(re.findall(r'optional_(?:int|bool)\([^,]+,\s*"([A-Za-z_][\w]*)"', region))
    return keys


def main() -> int:
    sent = client_sends()
    read = router_reads()
    recipe_keys = recipe_keys_sent()

    print(f"==> client sends parameters for {len(sent)} method(s)")
    rows = []
    problems: list[str] = []

    for method in sorted(sent):
        client_keys = sent[method]
        host_keys = read.get(method, set())
        if method == "plans.buildImposition":
            host_keys = host_keys | recipe_keys
        # The client spreads a params bag into jobs.start; those operation-specific keys are
        # validated per operation, so treat the spread as accounted for.
        ignored = sorted(
            key for key in client_keys
            if key not in host_keys
            and key not in ENVELOPE_KEYS
            and key != "...(spread)"
        )
        unused = sorted(host_keys - client_keys)
        rows.append({
            "method": method,
            "clientKeys": sorted(client_keys),
            "hostKeys": sorted(host_keys),
            "ignored": ignored,
            "unreachable": unused,
        })
        if ignored:
            problems.append(f"{method}: client sends {ignored} but the router never reads them")
        status = "ok" if not ignored else f"IGNORED {ignored}"
        print(f"  {method:<28} {status}")

    write_doc(rows, problems)
    print(f"wrote {DOCS}")
    if problems:
        print(f"\nFAILED: {len(problems)} parameter mismatch(es)", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print("PARAM_USAGE_OK")
    return 0


def write_doc(rows: list[dict], problems: list[str]) -> None:
    lines = [
        "# 参数使用核对",
        "",
        "本文件由 `tools/check_param_usage.py` 生成。这与「字段名核对」是**另一类**缺陷："
        "字段名核对检查「页面读取了宿主从不发送的字段」；这里检查「页面发送了宿主从不读取的"
        "参数」。后者不会报错——宿主会静默使用默认值，只是行为不是页面所要求的。",
        "",
        "触发本例的真实缺陷：`assets.scan` 被调用时传入 `probeDimensions`，而路由读取的是 "
        "`withDetails`，因此「请求尺寸」这个参数完全无效，却没有产生任何错误。",
        "",
        "## 方法",
        "",
        "从 `hostClient.ts` 提取每个方法实际发送的参数键，从 `command_router.cpp` 提取每个"
        "方法实际读取的键，两者相减。",
        "",
        "## 结果",
        "",
        "| 方法 | 页面发送 | 宿主读取 | 被忽略的参数 |",
        "| --- | ---: | ---: | --- |",
    ]
    for row in rows:
        ignored = "、".join(f"`{k}`" for k in row["ignored"]) if row["ignored"] else "无"
        lines.append(
            f"| `{row['method']}` | {len(row['clientKeys'])} | {len(row['hostKeys'])} | {ignored} |"
        )
    lines.append("")
    lines.append("## 详情")
    lines.append("")
    for row in rows:
        lines.append(f"### {row['method']}")
        lines.append("")
        lines.append("页面发送：" + "、".join(f"`{k}`" for k in row["clientKeys"]))
        lines.append("")
        lines.append("宿主读取：" + "、".join(f"`{k}`" for k in row["hostKeys"]))
        lines.append("")
        if row["ignored"]:
            lines.append("**被忽略（缺陷）：** " + "、".join(f"`{k}`" for k in row["ignored"]))
        else:
            lines.append("无被忽略的参数。")
        if row["unreachable"]:
            lines.append("")
            lines.append(
                "宿主支持但页面未使用（不是缺陷，但说明该能力界面上不可达）："
                + "、".join(f"`{k}`" for k in row["unreachable"])
            )
        lines.append("")
    lines.append("## 结论")
    lines.append("")
    if problems:
        lines.append(f"**发现 {len(problems)} 处参数未被读取：**")
        lines.append("")
        for problem in problems:
            lines.append(f"* {problem}")
    else:
        lines.append(
            "所有方法中，页面发送的每个参数宿主都实际读取，没有静默忽略的情况。"
        )
        lines.append("")
        lines.append(
            "**限制**：本核对基于源码文本提取，不是运行时追踪。参数被读取但语义被误用"
            "（例如把像素当毫米）不在本检查范围内。"
        )
    lines.append("")
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
