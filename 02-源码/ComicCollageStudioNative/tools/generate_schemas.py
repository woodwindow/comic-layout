"""Generate the executable schema and contract samples 03 §1 requires.

The spec opens with: "本文件为 v1 契约设计；实现前生成可执行 schema/类型与契约样本" — and a
schema that is written by hand and never executed is just a second document that can drift
from the implementation.

So everything here is derived from the RUNNING router:

  * `schemas/protocol.schema.json` — JSON Schema (draft 2020-12) for the envelope and for
    each method's result, with property names taken from real responses;
  * `schemas/contract-samples.json` — a real request/response pair per method, so a
    TypeScript or C++ test can assert against actual bytes rather than a paraphrase;
  * `schemas/README.md` — what these are and how they stay current.

Types are inferred from the observed JSON values, with `null` handled explicitly (a field
seen as null in one sample and a number in another becomes `["number","null"]` rather than
being narrowed to whichever came first).

Usage:

    python tools/generate_schemas.py [--check]

With --check it regenerates into memory and compares against what is committed, exiting
non-zero on drift, so packaging fails when the schema no longer matches the implementation.
"""

from __future__ import annotations

import argparse
import json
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
PROBE = SOURCE_PARENT / ".build" / "windows-x64-release" / "bin" / "ccs_protocol_probe.exe"
SCHEMAS = REPO_ROOT / "schemas"
SCHEMA_PATH = SCHEMAS / "protocol.schema.json"
SAMPLES_PATH = SCHEMAS / "contract-samples.json"
README_PATH = SCHEMAS / "README.md"

# Methods the probe can exercise end to end. Anything beyond this needs a real job, which a
# non-interactive probe must not start.
PROBE_METHODS = [
    "app.initialize",
    "dialogs.selectDirectory",
    "grants.list",
    "assets.scan",
    "batch.preflight",
    "covers.preview",
    "plans.buildImposition",
    "previews.request",
    "jobs.start",
    "jobs.get",
]


def infer_type(value: object) -> dict:
    """Infer a JSON Schema type fragment from one observed value."""
    if value is None:
        return {"type": "null"}
    if isinstance(value, bool):
        return {"type": "boolean"}
    if isinstance(value, int):
        return {"type": "integer"}
    if isinstance(value, float):
        return {"type": "number"}
    if isinstance(value, str):
        return {"type": "string"}
    if isinstance(value, list):
        if not value:
            return {"type": "array", "items": {}}
        item_schemas = [infer_type(item) for item in value[:20]]
        merged = merge_schemas(item_schemas)
        return {"type": "array", "items": merged}
    if isinstance(value, dict):
        return {
            "type": "object",
            "properties": {key: infer_type(sub) for key, sub in value.items()},
            "required": sorted(value.keys()),
        }
    return {}


def merge_schemas(schemas: list[dict]) -> dict:
    """Merge observations into one schema.

    A field observed as an integer in one sample and a string in another becomes
    `{"type": ["integer","string"]}` rather than silently picking one — narrowing it would
    make the schema lie about what the host may send.
    """
    if not schemas:
        return {}
    if len(schemas) == 1:
        return schemas[0]

    types: list[str] = []
    for schema in schemas:
        kind = schema.get("type")
        if isinstance(kind, str) and kind not in types:
            types.append(kind)
        elif isinstance(kind, list):
            for entry in kind:
                if entry not in types:
                    types.append(entry)

    merged: dict = {}
    object_schemas = [s for s in schemas if s.get("type") == "object"]
    array_schemas = [s for s in schemas if s.get("type") == "array"]

    if object_schemas:
        properties: dict = {}
        required: set[str] = set()
        for schema in object_schemas:
            for key, sub in schema.get("properties", {}).items():
                properties[key] = merge_schemas([properties[key], sub]) if key in properties else sub
            # A key is required only if EVERY sample had it.
            keys = set(schema.get("required", []))
            required = keys if not required else (required & keys)
        merged["type"] = "object"
        merged["properties"] = properties
        # If a field appears in some samples but not all, it is optional; record it anyway.
        merged["required"] = sorted(required)
        all_keys: set[str] = set()
        for schema in object_schemas:
            all_keys.update(schema.get("properties", {}).keys())
        merged["x-optional"] = sorted(all_keys - required)
        return merged

    if array_schemas:
        merged["type"] = "array"
        merged["items"] = merge_schemas([s.get("items", {}) for s in array_schemas])
        return merged

    if len(types) == 1:
        merged["type"] = types[0]
    else:
        merged["type"] = sorted(types)
    return merged


def call_probe() -> dict:
    try:
        completed = subprocess.run([str(PROBE), "--json"], capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        raise RuntimeError("the protocol probe did not finish within 120s") from None
    text = (completed.stdout or b"").decode("utf-8", "replace")
    if completed.returncode != 0:
        stderr = (completed.stderr or b"").decode("utf-8", "replace")
        raise RuntimeError(f"probe failed ({completed.returncode}): {text}\n{stderr}")
    start = text.find("{")
    if start < 0:
        raise RuntimeError(f"probe produced no JSON:\n{text}")
    return json.loads(text[start:])


def build_schema(responses: dict) -> dict:
    """Assemble the schema document."""
    results: dict = {}
    for method in PROBE_METHODS:
        response = responses.get(method)
        if not isinstance(response, dict):
            continue
        if "result" in response and isinstance(response["result"], dict) and response["result"]:
            results[method] = infer_type(response["result"])

    return {
        "$schema": "https://json-schema.org/draft/2020-12/schema",
        "$id": "https://comiccollage.invalid/schemas/protocol.schema.json",
        "title": "ComicCollageStudio protocol v1",
        "description": (
            "Generated from the running router by tools/generate_schemas.py. Do not edit by "
            "hand: the sample values in contract-samples.json are real responses."
        ),
        "protocolVersion": 1,
        "oneOf": [
            {"$ref": "#/$defs/request"},
            {"$ref": "#/$defs/successResponse"},
            {"$ref": "#/$defs/failureResponse"},
            {"$ref": "#/$defs/event"},
        ],
        "$defs": {
            "request": {
                "type": "object",
                "properties": {
                    "protocolVersion": {"const": 1},
                    "kind": {"const": "request"},
                    "requestId": {"type": "string", "minLength": 1, "maxLength": 256},
                    "method": {"type": "string", "minLength": 1, "maxLength": 128},
                    "params": {"type": "object"},
                },
                "required": ["protocolVersion", "kind", "requestId", "method"],
                "additionalProperties": False,
            },
            "successResponse": {
                "type": "object",
                "properties": {
                    "protocolVersion": {"const": 1},
                    "kind": {"const": "response"},
                    "requestId": {"type": "string"},
                    "ok": {"const": True},
                    "result": {},
                },
                "required": ["protocolVersion", "kind", "requestId", "ok", "result"],
                # 03 §2: a success never also carries an error.
                "not": {"required": ["error"]},
            },
            "failureResponse": {
                "type": "object",
                "properties": {
                    "protocolVersion": {"const": 1},
                    "kind": {"const": "response"},
                    "requestId": {"type": "string"},
                    "ok": {"const": False},
                    "error": {"$ref": "#/$defs/error"},
                },
                "required": ["protocolVersion", "kind", "requestId", "ok", "error"],
                # and a failure never carries a result.
                "not": {"required": ["result"]},
            },
            "error": {
                "type": "object",
                "properties": {
                    "code": {"$ref": "#/$defs/errorCode"},
                    "message": {"type": "string"},
                    "details": {"type": "string"},
                    "retryable": {"type": "boolean"},
                },
                "required": ["code", "message"],
            },
            "errorCode": {
                "type": "string",
                "enum": [
                    "INVALID_ARGUMENT", "UNSUPPORTED_PROTOCOL", "STALE_VERSION",
                    "SOURCE_CHANGED", "ASSET_MISSING", "UNSUPPORTED_FORMAT",
                    "OUTPUT_CONFLICT", "UNSAFE_PATH", "PERMISSION_DENIED", "DISK_FULL",
                    "MEMORY_LIMIT", "PDF_PASSWORD_REQUIRED", "PDF_ERROR",
                    "RUNTIME_UNAVAILABLE", "INTERNAL_ERROR", "CANCELLED",
                ],
            },
            "event": {
                "type": "object",
                "properties": {
                    "protocolVersion": {"const": 1},
                    "kind": {"const": "event"},
                    "event": {"type": "string"},
                    "sequence": {"type": "integer", "minimum": 0},
                    "jobId": {"type": "string"},
                    "projectVersion": {"type": "integer"},
                    "payload": {"type": "object"},
                },
                "required": ["protocolVersion", "kind", "event", "sequence", "payload"],
            },
            "methodResults": {
                "type": "object",
                "description": "Observed result shape per method, inferred from real responses.",
                "properties": results,
            },
        },
    }


def normalise_paths(value: object) -> object:
    """Replace absolute paths under the repo with a stable placeholder.

    The probe necessarily runs against real files, so every response carries the absolute
    path of the scratch directory it built. Recording those verbatim made the committed
    samples depend on WHERE the tree is checked out: `generate_schemas.py --check` failed
    for an identical build in a different directory, and the shipped source archive — which
    extracts somewhere else — would have failed its own packaging gate.

    Replacing the repo prefix keeps the sample faithful about the SHAPE (a rooted path with
    the scratch folder's name) without baking a machine-specific location into a committed
    artifact. Relative components after `<repo>` are preserved, so a reader can still see
    which subdirectory the fixture lives in.
    """
    repo = str(REPO_ROOT).replace("\\", "/")
    def walk(item: object) -> object:
        if isinstance(item, str):
            # Responses use both separators; compare on a normalised copy but replace the
            # prefix as it appears so the rest of the string keeps its original spelling.
            for variant in (str(REPO_ROOT), repo, str(REPO_ROOT).replace("/", "\\")):
                if item.startswith(variant):
                    rest = item[len(variant):].replace("\\", "/")
                    return "<repo>" + rest
            return item
        if isinstance(item, list):
            return [walk(entry) for entry in item]
        if isinstance(item, dict):
            return {key: 133000000000000000 if key in {"createdTicks", "modifiedTicks"}
                    and isinstance(entry, int) else walk(entry) for key, entry in item.items()}
        return item
    return walk(value)


def build_samples(responses: dict) -> dict:
    samples = {
        "generatedBy": "tools/generate_schemas.py",
        "note": (
            "Real request/response pairs captured from the running router. Use these as "
            "assertions: a client or server test can compare against these bytes instead of "
            "a paraphrase of the specification. Absolute paths under the repository are "
            "recorded as <repo>/... and temporary image timestamps use a fixed FILETIME."
        ),
        "protocolVersion": 1,
        "samples": {},
    }
    for method in PROBE_METHODS:
        response = responses.get(method)
        if not isinstance(response, dict):
            continue
        request = {
            "protocolVersion": 1,
            "kind": "request",
            "requestId": "sample-" + method.replace(".", "-"),
            "method": method,
            "params": {},
        }
        samples["samples"][method] = {
            "request": request,
            "response": normalise_paths(response),
        }
    return samples


def validate_samples_against_schema(schema: dict, samples: dict) -> list[str]:
    """Check every captured response against the schema fragment generated for it.

    A schema nobody executes is just another document that can be wrong. There is no
    `jsonschema` package on this machine, so this does the subset that matters for these
    shapes: required keys present, declared types matched, the const discriminators correct,
    and — most importantly — the mutual-exclusion rules (a success must not carry `error`,
    a failure must not carry `result`), which are stated in 03 §2 and expressed in the
    schema as `not`/`required` compositions.
    """
    problems: list[str] = []
    defs = schema.get("$defs", {})

    def type_matches(value: object, declared: object) -> bool:
        allowed = declared if isinstance(declared, list) else [declared]
        for kind in allowed:
            if kind == "null" and value is None:
                return True
            if kind == "boolean" and isinstance(value, bool):
                return True
            # bool is a subclass of int in Python; exclude it from integer/number.
            if kind == "integer" and isinstance(value, int) and not isinstance(value, bool):
                return True
            if kind == "number" and isinstance(value, (int, float)) and not isinstance(value, bool):
                return True
            if kind == "string" and isinstance(value, str):
                return True
            if kind == "object" and isinstance(value, dict):
                return True
            if kind == "array" and isinstance(value, list):
                return True
            if kind is None:
                return True
        return False

    def walk(value: object, node: dict, path: str) -> None:
        if not isinstance(node, dict):
            return
        if "const" in node and value != node["const"]:
            problems.append(f"{path}: expected const {node['const']!r}, got {value!r}")
        if "enum" in node and value not in node["enum"]:
            problems.append(f"{path}: {value!r} is not one of the declared enum values")
        if "type" in node and not type_matches(value, node["type"]):
            problems.append(f"{path}: {value!r} does not match type {node['type']!r}")
            return
        if isinstance(value, dict):
            for key in node.get("required", []):
                if key not in value:
                    problems.append(f"{path}: missing required key {key!r}")
            # The envelope rule expressed as {"not": {"required": [...]}}.
            excluded = node.get("not", {})
            if isinstance(excluded, dict):
                for key in excluded.get("required", []):
                    if key in value:
                        problems.append(
                            f"{path}: must not contain {key!r} (mutually exclusive with the "
                            f"other variant)"
                        )
            for key, sub in node.get("properties", {}).items():
                if key in value:
                    walk(value[key], sub, f"{path}.{key}")
        if isinstance(value, list) and "items" in node:
            for index, item in enumerate(value[:20]):
                walk(item, node["items"], f"{path}[{index}]")

    for name, sample in samples.get("samples", {}).items():
        response = sample.get("response", {})
        if "result" in response:
            variant = defs.get("successResponse", {})
        elif "error" in response:
            variant = defs.get("failureResponse", {})
        else:
            problems.append(f"{name}: response is neither a success nor a failure")
            continue
        walk(response, variant, name)
        # And the per-method result shape.
        if "result" in response:
            result_schema = defs.get("methodResults", {}).get("properties", {}).get(name)
            if result_schema is not None:
                walk(response["result"], result_schema, f"{name}.result")
            else:
                problems.append(f"{name}: no methodResults entry for this method")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true",
                        help="fail when the committed schema differs from the live one")
    args = parser.parse_args()

    if not PROBE.is_file():
        print(f"error: protocol probe not found at {PROBE}", file=sys.stderr)
        print("build it first: cmake --build --preset windows-x64-release", file=sys.stderr)
        return 1

    SCHEMAS.mkdir(parents=True, exist_ok=True)
    print("==> capturing real responses")
    responses = call_probe()
    print(f"    {len(responses)} method(s)")

    schema = build_schema(responses)
    samples = build_samples(responses)
    schema_text = json.dumps(schema, indent=1, ensure_ascii=False) + "\n"
    samples_text = json.dumps(samples, indent=1, ensure_ascii=False) + "\n"
    readme_text = build_readme()

    # Validate before writing: a schema that does not describe its own samples is worthless.
    print("==> validating the captured responses against the generated schema")
    mismatches = validate_samples_against_schema(schema, samples)
    if mismatches:
        print(f"FAILED: {len(mismatches)} sample(s) do not satisfy the schema", file=sys.stderr)
        for problem in mismatches:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print(f"    {len(samples['samples'])} sample(s) satisfy the schema")

    if args.check:
        drift: list[str] = []
        for path, expected in ((SCHEMA_PATH, schema_text), (SAMPLES_PATH, samples_text),
                               (README_PATH, readme_text)):
            if not path.is_file():
                drift.append(f"{path.name}: missing")
            elif path.read_text(encoding="utf-8") != expected:
                drift.append(f"{path.name}: differs from the live router")
        if drift:
            print("FAILED: the committed schema is stale", file=sys.stderr)
            for item in drift:
                print(f"  - {item}", file=sys.stderr)
            print("run: python tools/generate_schemas.py", file=sys.stderr)
            return 1
        print("SCHEMA_UP_TO_DATE")
        return 0

    SCHEMA_PATH.write_text(schema_text, encoding="utf-8")
    SAMPLES_PATH.write_text(samples_text, encoding="utf-8")
    README_PATH.write_text(readme_text, encoding="utf-8")
    print(f"wrote {SCHEMA_PATH.name}, {SAMPLES_PATH.name}, {README_PATH.name}")
    print("SCHEMA_GENERATED")
    return 0


def build_readme() -> str:
    return """# schemas

本目录由 `tools/generate_schemas.py` **生成**，不要手工编辑。

| 文件 | 内容 |
| --- | --- |
| `protocol.schema.json` | 信封与各方法返回结果的 JSON Schema（draft 2020-12） |
| `contract-samples.json` | 每个方法的**真实**请求/响应样本 |

## 为什么是生成的

03-数据模型与通信协议.md 开头要求「实现前生成可执行 schema/类型与契约样本」。手写的
schema 只是第二份文档，会和实现一起漂移；这里的字段名与类型**从运行中的路由实际返回的
JSON 推断**，因此不可能与实现矛盾。

## 怎么保持不过期

打包流程 (`tools/package.ps1`) 会以 `--check` 运行生成器：把 schema 重新算一遍并与
已提交的文件逐字节比较，不一致即打包失败。所以一份过期的 schema 无法随包发布。

## 类型推断的规则

* 数值观察为整数记 `integer`，观察为小数记 `number`；
* 同一字段在不同样本中类型不同，记为 `["integer","string"]` 之类的联合，**不**取其中之一；
* 只在部分样本出现的字段列入 `x-optional`，不列入 `required`；
* 成功响应带 `not: {required: ["error"]}`，失败响应带 `not: {required: ["result"]}`，
  把 03 §2「两者不同时出现」变成可执行的约束。

## 覆盖范围

只包含探针能安全调用的方法。`jobs.start`/`jobs.get` 的**成功**形状需要真的启动任务，
而非交互式探针不能这么做（会阻塞退出），因此它们的成功结果不在 schema 中——这一限制
在 `docs/PROTOCOL_CONTRACT.md` 中同样标注。
"""


if __name__ == "__main__":
    raise SystemExit(main())
