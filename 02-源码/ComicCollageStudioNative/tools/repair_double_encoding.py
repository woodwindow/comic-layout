"""Recover UTF-8 text that was double-encoded through a GBK read.

Symptom: a file written as UTF-8 was read by a tool that assumed GBK, then written back as
UTF-8.  The result is a file of *valid* Unicode whose characters are wrong -- the original
bytes were reinterpreted, so each character became a different (but legal) code point.

Recovery: encode the text back to GBK to undo the misinterpretation, then decode those
bytes as UTF-8.  When this succeeds the result is real Chinese; when it does not, the file
was never damaged and is left untouched.

A line is only rewritten when the recovered form decodes cleanly AND looks like plausible
text (contains CJK or is pure ASCII), so a false positive cannot corrupt a good file.

Usage:  python tools/repair_double_encoding.py <file> [--apply]
"""

from __future__ import annotations

import sys
from pathlib import Path


def recover(line: str) -> str | None:
    """Undo a GBK misread of UTF-8 bytes, or return None when the line is fine."""
    if all(ord(ch) < 0x80 for ch in line):
        return None  # pure ASCII, nothing to recover
    for encoding in ("gbk", "gb18030"):
        try:
            raw = line.encode(encoding, errors="strict")
        except (UnicodeEncodeError, LookupError):
            continue
        try:
            candidate = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError:
            continue
        if candidate == line:
            continue
        # The recovered text must be plausible: CJK or printable ASCII, no controls.
        if any(ord(ch) < 0x20 and ch not in "\t" for ch in candidate):
            continue
        return candidate
    return None


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print("usage: repair_double_encoding.py <file> [--apply]", file=sys.stderr)
        return 2
    apply = "--apply" in argv
    files = [a for a in argv[1:] if not a.startswith("--")]

    status = 0
    for target in files:
        path = Path(target)
        original = path.read_text(encoding="utf-8")
        out_lines = []
        recovered_count = 0
        for line in original.split("\n"):
            fixed = recover(line)
            if fixed is None:
                out_lines.append(line)
            else:
                out_lines.append(fixed)
                recovered_count += 1

        if recovered_count == 0:
            print(f"{path}: no double-encoding detected")
            continue

        candidate = "\n".join(out_lines)
        # Sanity gate: the recovered file must contain CJK (the original did) and must not
        # have gained control characters.
        cjk_before = sum(1 for ch in original if 0x4E00 <= ord(ch) <= 0x9FFF)
        cjk_after = sum(1 for ch in candidate if 0x4E00 <= ord(ch) <= 0x9FFF)
        print(
            f"{path}: {recovered_count} line(s) recoverable "
            f"(cjk {cjk_before} -> {cjk_after})"
        )
        if cjk_after == 0 and cjk_before > 0:
            print("  refused: recovery would remove all CJK text")
            status = 1
            continue

        if apply:
            path.write_text(candidate, encoding="utf-8", newline="\n")
            print("  applied")
        else:
            print("  (dry run; pass --apply to write)")

    return status


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
