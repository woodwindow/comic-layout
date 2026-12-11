"""Repair mojibake in a C++ source file.

A PowerShell `Get-Content`/`Set-Content` round-trip read a UTF-8 file as GBK and wrote it
back as UTF-8, producing sequences where each original multi-byte character became several
Latin/garbage code points.  The damage is reversible: encode the mojibake text back to the
intermediate code page (GBK) and decode the resulting bytes as UTF-8 again.

Only lines that still fail to look like clean Chinese are touched, and the script refuses to
write anything if the round-trip does not reduce the mojibake count, so a mis-detection
cannot make the file worse.

Usage:  python tools/repair_mojibake.py <file> [<file> ...]
"""

from __future__ import annotations

import sys
from pathlib import Path


def mojibake_score(text: str) -> int:
    """Count characters that are typical of GBK-as-UTF-8 damage.

    C1 control characters, replacement characters and the Latin-1 supplement range are the
    tell-tale signs; genuine Chinese text in the CJK block never contains them.
    """
    score = 0
    for ch in text:
        code = ord(ch)
        if 0x80 <= code <= 0x9F:  # C1 controls
            score += 3
        elif ch == "\ufffd":
            score += 3
        elif 0xA0 <= code <= 0x24F and code not in (0xA0,):
            score += 2
        elif 0x370 <= code <= 0x3FF:  # Greek, appears in GBK damage
            score += 1
    return score


def attempt_repair(line: str) -> str | None:
    """Try to reverse the GBK->UTF-8 mojibake on one line."""
    for encoding in ("gbk", "gb18030", "cp936", "big5"):
        try:
            raw = line.encode(encoding, errors="strict")
        except (UnicodeEncodeError, LookupError):
            continue
        try:
            repaired = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError:
            continue
        if mojibake_score(repaired) < mojibake_score(line):
            return repaired
    return None


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print("usage: repair_mojibake.py <file> [...]", file=sys.stderr)
        return 2

    status = 0
    for target in argv[1:]:
        path = Path(target)
        original = path.read_text(encoding="utf-8")
        before = mojibake_score(original)

        repaired_lines = []
        changed = 0
        unrepaired: list[int] = []
        for number, line in enumerate(original.split("\n"), start=1):
            if mojibake_score(line) == 0:
                repaired_lines.append(line)
                continue
            fixed = attempt_repair(line)
            if fixed is None:
                unrepaired.append(number)
                repaired_lines.append(line)
            else:
                repaired_lines.append(fixed)
                changed += 1

        candidate = "\n".join(repaired_lines)
        after = mojibake_score(candidate)

        if after >= before or changed == 0:
            print(f"{path}: nothing repairable (score {before} -> {after})")
            if unrepaired:
                status = 1
            continue

        path.write_text(candidate, encoding="utf-8", newline="\n")
        print(f"{path}: repaired {changed} line(s), score {before} -> {after}")
        if unrepaired:
            print(f"  still damaged lines: {unrepaired[:20]}")
            status = 1

    return status


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
