"""Report and repair mojibake in a source file.

This is a diagnostic version: it prints what the bytes actually are before deciding.

Usage:  python tools/inspect_encoding.py <file> [line-number]
"""

import sys
from pathlib import Path


def describe(data: bytes) -> str:
    out = []
    for byte in data:
        if 0x20 <= byte < 0x7F:
            out.append(chr(byte))
        else:
            out.append(f"\\x{byte:02X}")
    return "".join(out)


def main(argv):
    if len(argv) < 2:
        print("usage: inspect_encoding.py <file> [line]", file=sys.stderr)
        return 2
    path = Path(argv[1])
    raw = path.read_bytes()
    text = raw.decode("utf-8", errors="replace")

    bad_lines = [
        (n, line) for n, line in enumerate(text.split("\n"), 1) if "\ufffd" in line or any(
            0x80 <= ord(ch) <= 0x9F for ch in line)
    ]
    print(f"{path}: {len(bad_lines)} suspicious line(s)")
    for number, line in bad_lines[:10]:
        print(f"  line {number}: {describe(line.encode('utf-8', errors='replace'))[:160]}")
        for encoding in ("gbk", "gb18030", "big5"):
            try:
                candidate = line.encode(encoding)
            except (UnicodeEncodeError, LookupError):
                continue
            try:
                fixed = candidate.decode("utf-8")
            except UnicodeDecodeError:
                continue
            print(f"    as {encoding} -> {fixed.strip()[:100]}")
            break
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
