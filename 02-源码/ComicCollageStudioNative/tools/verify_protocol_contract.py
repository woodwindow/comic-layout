"""Verify the protocol contract between the native router and the TypeScript client.

The frontend and the native side are separate codebases with a hand-maintained shared
shape. Nothing forces them to agree: a renamed field or a changed optionality would still
compile on both sides and then fail at runtime with `undefined`, which is exactly the kind
of bug that a unit test on either side alone cannot catch.

This script checks the contract from both directions:

  1. extract the field names each TypeScript interface declares;
  2. collect the response keys the native router actually emits for the same method;
  3. report any field the client READS but the host never sends (a broken promise), and
     any field the host sends that the client ignores (harmless, but worth seeing).

The native side exposes the response shapes through a small probe binary that calls the
router with synthetic parameters and prints the JSON, so the check is against real output
rather than against a second hand-written table.

Usage:

    python tools/verify_protocol_contract.py
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
PROBE = (SOURCE_PARENT / ".build" / "windows-x64-release" / "bin" / "ccs_protocol_probe.exe")
CLIENT = REPO_ROOT / "frontend" / "src" / "lib" / "hostClient.ts"
PROTOCOL = REPO_ROOT / "frontend" / "src" / "lib" / "protocol.ts"
DOCS = REPO_ROOT / "docs" / "PROTOCOL_CONTRACT.md"

# TypeScript interface name -> the native method whose result it describes.
INTERFACE_TO_METHOD = {
    "DirectoryGrant": None,          # comes from dialogs.selectDirectory
    "ScanResult": "assets.scan",
    "BatchPreflight": "batch.preflight",
    "CoverPreview": "covers.preview",
    "ImpositionResult": "plans.buildImposition",
    "PreviewResult": "previews.request",
    "JobAccepted": "jobs.start",
    "JobInfo": "jobs.get",
}

# Fields the client treats as optional, so a missing value is tolerated by design.
KNOWN_OPTIONAL = {
    "JobInfo.total",
    "JobInfo.producedPaths",
    "ScanResult.warnings",
}

# Interfaces whose accepted-response shape the probe cannot observe, because observing it
# would require actually starting a job (which blocks a non-interactive probe). Their fields
# are checked against the C++ SOURCE instead: the keys the router returns in jobs_start and
# jobs_get are read out of command_router.cpp. That is a weaker check than a live response,
# and the report says so rather than implying a live capture.
NON_LIVE = {
    "JobAccepted": ("jobs_start", "command_router.cpp"),
    "JobInfo": ("jobs_get", "command_router.cpp"),
}


def parse_interfaces(path: Path) -> dict[str, dict]:
    """Extract `export interface Name { field?: type; ... }` blocks."""
    text = path.read_text(encoding="utf-8")
    interfaces: dict[str, dict] = {}
    pattern = re.compile(r"export\s+interface\s+(\w+)\s*\{([^}]*)\}", re.S)
    for match in pattern.finditer(text):
        name = match.group(1)
        body = match.group(2)
        fields: dict[str, bool] = {}
        for line in body.splitlines():
            line = line.strip()
            if not line or line.startswith("//") or line.startswith("*"):
                continue
            field_match = re.match(r"(\w+)(\?)?:\s*(.+?);?$", line)
            if field_match:
                fields[field_match.group(1)] = field_match.group(2) is not None
        interfaces[name] = fields
    return interfaces


def parse_nested_scan_assets(path: Path) -> dict[str, bool]:
    """ScanResult.assets is `ScannedAsset[]`; its fields matter as much."""
    text = path.read_text(encoding="utf-8")
    match = re.search(r"export\s+interface\s+ScannedAsset\s*\{([^}]*)\}", text, re.S)
    if not match:
        return {}
    fields: dict[str, bool] = {}
    for line in match.group(1).splitlines():
        line = line.strip()
        if not line or line.startswith("//") or line.startswith("*"):
            continue
        field_match = re.match(r"(\w+)(\?)?:\s*(.+?);?$", line)
        if field_match:
            fields[field_match.group(1)] = field_match.group(2) is not None
    return fields


def keys_returned_by(source_path: Path, function_prefix: str) -> set[str]:
    """Extract the JSON keys a router function returns.

    Reads `Json{{"key", value}, ...}` and `result["key"] = ...` constructions inside the
    function body. This is a textual check, not a compile-time one, so the report labels it
    as source-level evidence rather than a live capture.
    """
    if not source_path.is_file():
        return set()
    text = source_path.read_text(encoding="utf-8", errors="replace")
    start = text.find(f"Json CommandRouter::{function_prefix}")
    if start < 0:
        return set()
    # Take the function body: from the opening brace to the matching close.
    brace = text.find("{", start)
    if brace < 0:
        return set()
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
    # Json{{"key", ...} , {"key2", ...}}
    keys.update(re.findall(r'\{"([A-Za-z][\w]*)"\s*,', body))
    # result["key"] = ...
    keys.update(re.findall(r'\[\s*"([A-Za-z][\w]*)"\s*\]\s*=', body))
    # Build the JobInfo mapping: also pick keys assigned into a `Json info` / `Json job`.
    keys.update(re.findall(r'\b(?:info|job|result)\s*\[\s*"([A-Za-z][\w]*)"\s*\]', body))
    return keys


def call_probe() -> dict:
    """Ask the native probe for real router responses.

    A short timeout with an explicit failure, because a probe that hangs would block the
    whole verification and tell us nothing. The probe is expected to finish in seconds; if
    it does not, that is itself a finding worth surfacing rather than waiting on.
    """
    try:
        completed = subprocess.run([str(PROBE), "--json"], capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        raise RuntimeError(
            "the protocol probe did not finish within 120s. A jobs.start call that begins "
            "real work would block here; the probe should only describe response shapes."
        ) from None
    text = (completed.stdout or b"").decode("utf-8", "replace")
    if completed.returncode != 0:
        stderr = (completed.stderr or b"").decode("utf-8", "replace")
        raise RuntimeError(f"probe failed ({completed.returncode}): {text}\n{stderr}")
    start = text.find("{")
    if start < 0:
        raise RuntimeError(f"probe produced no JSON:\n{text}")
    return json.loads(text[start:])


def main() -> int:
    if not PROBE.is_file():
        print(f"error: protocol probe not found at {PROBE}", file=sys.stderr)
        print("build it first: cmake --build --preset windows-x64-release", file=sys.stderr)
        return 1

    interfaces = parse_interfaces(CLIENT)
    client_fields = dict(interfaces)
    shared_fields = {name: fields for name, fields in interfaces.items()}
    if "ScanResult" in shared_fields:
        assets = parse_nested_scan_assets(CLIENT)
        if assets:
            shared_fields["ScannedAsset"] = assets

    print("==> asking the native router for real responses")
    responses = call_probe()
    print(f"    {len(responses)} method response(s) captured")

    results = []
    problems: list[str] = []

    for interface_name, fields in shared_fields.items():
        method = INTERFACE_TO_METHOD.get(interface_name)
        if method is None:
            continue

        if interface_name in NON_LIVE:
            # Observed by reading the C++ that returns the object, because a live capture
            # would need a real job.
            function_name, source_file = NON_LIVE[interface_name]
            source_path = REPO_ROOT / "native" / "application" / "src" / source_file
            host_fields = keys_returned_by(source_path, function_name)
            missing = sorted(
                field for field in fields
                if field not in host_fields
                and f"{interface_name}.{field}" not in KNOWN_OPTIONAL
            )
            if missing:
                problems.append(
                    f"{interface_name}: client reads {missing}, the router's {function_name} "
                    f"never returns them"
                )
            results.append({
                "interface": interface_name,
                "method": method,
                "captured": True,
                "live": False,
                "evidence": f"{source_file}:{function_name}",
                "clientFields": sorted(fields),
                "hostFields": sorted(host_fields),
                "missing": missing,
                "extra": sorted(host_fields - set(fields)),
            })
            verdict = "ok (源码核对)" if not missing else f"MISSING {missing}"
            print(f"  {interface_name:<20} {method:<26} {verdict}")
            continue

        response = responses.get(method)
        if response is None:
            problems.append(f"{interface_name}: no response captured for {method}")
            results.append({"interface": interface_name, "method": method,
                            "missing": sorted(fields), "extra": [], "captured": False})
            continue

        # A response is either {"ok":true,"result":{...}} or the result directly, depending
        # on how the probe wrapped it; accept both.
        body = response.get("result", response)
        if not isinstance(body, dict):
            problems.append(f"{interface_name}: {method} returned a non-object result")
            continue

        if interface_name == "ScannedAsset":
            sample = (body.get("assets") or [{}])[0]
            host_fields = set(sample.keys())
        elif interface_name == "ImpositionResult":
            # canvases[0] holds CanvasSummary's fields.
            canvases = body.get("canvases") or [{}]
            host_fields = set(body.keys()) | set(canvases[0].keys())
        elif interface_name == "JobInfo":
            host_fields = set(body.keys())
        else:
            host_fields = set(body.keys())

        missing = [
            field for field in fields
            if field not in host_fields
            and f"{interface_name}.{field}" not in KNOWN_OPTIONAL
        ]
        extra = sorted(host_fields - set(fields))
        if missing:
            problems.append(f"{interface_name}: client reads {missing}, host never sends them")
        results.append({
            "interface": interface_name,
            "method": method,
            "captured": True,
            "clientFields": sorted(fields),
            "hostFields": sorted(host_fields),
            "missing": sorted(missing),
            "extra": extra,
        })
        status = "ok" if not missing else f"MISSING {missing}"
        print(f"  {interface_name:<20} {method:<26} {status}")

    write_doc(results, problems, responses)
    print(f"wrote {DOCS}")
    if problems:
        print(f"\nFAILED: {len(problems)} contract problem(s)", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print("PROTOCOL_CONTRACT_OK")
    return 0


def write_doc(results: list[dict], problems: list[str], responses: dict) -> None:
    lines = [
        "# 协议契约核对",
        "",
        "本文件由 `tools/verify_protocol_contract.py` 生成。前端（TypeScript）与原生路由"
        "（C++）是两个代码库，共享的结构是**手工维护**的——没有任何东西强制两边一致。"
        "字段改名或可选性变化在两边都能编译，然后在运行时变成 `undefined`，这正是单侧"
        "单元测试抓不到的一类缺陷。",
        "",
        "## 方法",
        "",
        "1. 解析 `frontend/src/lib/hostClient.ts` 中每个 `export interface` 声明的字段；",
        "2. 用 `ccs_protocol_probe` **实际调用**原生路由，取回真实响应 JSON；",
        "3. 比对：客户端读取但宿主从不发送的字段是**违约**；宿主发送而客户端忽略的字段"
        "只是冗余，列出来供参考。",
        "",
        "### 两处例外，用源码核对而非实时响应",
        "",
        "`JobAccepted` 与 `JobInfo` 的「成功响应」形状无法在非交互探针里取得：观测它必须"
        "真正启动一个任务，而任务会阻塞进程退出（第一版就是这样写的，结果整个核对超时、"
        "什么证据都没产出——比浅一点但可靠的检查更糟）。",
        "",
        "因此这两项改为读取 `command_router.cpp` 中 `jobs_start` / `jobs_get` 实际构造的"
        "JSON 键名。**这是源码级证据，不是实时捕获**，强度低于前三项，表格中已标注区分。",
        "",
        "## 比对结果",
        "",
        "| 接口 | 方法 | 证据 | 客户端字段数 | 宿主字段数 | 缺失 |",
        "| --- | --- | --- | ---: | ---: | --- |",
    ]
    for entry in results:
        if not entry.get("captured"):
            lines.append(
                f"| {entry['interface']} | {entry['method']} | — | — | — | **未取到响应** |"
            )
            continue
        live = entry.get("live", True)
        evidence = "实时响应" if live else f"源码（`{entry.get('evidence', '')}`）"
        missing = "、".join(entry["missing"]) if entry["missing"] else "无"
        lines.append(
            f"| {entry['interface']} | `{entry['method']}` | {evidence} | "
            f"{len(entry['clientFields'])} | {len(entry['hostFields'])} | {missing} |"
        )
    lines.append("")
    lines.append("## 逐接口详情")
    lines.append("")
    for entry in results:
        if not entry.get("captured"):
            continue
        lines.append(f"### {entry['interface']}")
        lines.append("")
        lines.append("客户端声明：" + "、".join(f"`{f}`" for f in entry["clientFields"]))
        lines.append("")
        lines.append("宿主返回：" + "、".join(f"`{f}`" for f in entry["hostFields"]))
        lines.append("")
        if entry["missing"]:
            lines.append("**缺失（违约）：** " + "、".join(f"`{f}`" for f in entry["missing"]))
        else:
            lines.append("无缺失字段。")
        if entry["extra"]:
            lines.append("")
            lines.append(
                "宿主额外发送（客户端未使用，不构成违约）："
                + "、".join(f"`{f}`" for f in entry["extra"])
            )
        lines.append("")
    lines.append("## 结论")
    lines.append("")
    if problems:
        lines.append(f"**发现 {len(problems)} 处违约：**")
        lines.append("")
        for problem in problems:
            lines.append(f"* {problem}")
    else:
        lines.append(
            "所有被核对的接口都没有缺失字段：客户端读取的每个字段，宿主都确实发送。"
        )
        lines.append("")
        lines.append(
            "**限制**：本核对只比较**字段名是否存在**，不比较类型（`number` 与 `string`）、"
            "取值范围或语义。字段名一致但类型不符仍可能在运行时出错；那属于类型层面的"
            "契约，需要由 `frontend/src/lib/protocol.test.ts` 与原生 `protocol_test` "
            "各自覆盖。"
        )
    lines.append("")
    DOCS.write_text("\n".join(lines), encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
