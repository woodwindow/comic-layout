"""List string literals in a source file that contain non-ASCII characters.

Used to audit which literals got mangled by an encoding round-trip, so they can be fixed
with precise replacements instead of guessing.

Usage:  python tools/list_nonascii_literals.py <file>
"""

import re
import sys
from pathlib import Path


def main(argv):
    if len(argv) < 2:
        print("usage: list_nonascii_literals.py <file>", file=sys.stderr)
        return 2

    path = Path(argv[1])
    text = path.read_text(encoding="utf-8", errors="replace")
    pattern = re.compile(r'"((?:[^"\\]|\\.)*)"')

    for number, line in enumerate(text.split("\n"), 1):
        for match in pattern.finditer(line):
            literal = match.group(1)
            if not any(ord(ch) > 0x7F for ch in literal):
                continue
            # Classify: proper CJK (U+4E00..U+9FFF) is fine; anything in the Latin
            # supplement / extended range alongside CJK means the line was mangled.
            cjk = sum(1 for ch in literal if 0x4E00 <= ord(ch) <= 0x9FFF)
            latin = sum(1 for ch in literal if 0xC0 <= ord(ch) <= 0x24F)
            marker = "DAMAGED" if latin > 0 else "ok"
            print(f"{number:5d} {marker:8s} cjk={cjk:2d} latin={latin:2d} {literal[:60]!r}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
