#!/usr/bin/env python3
"""Verify a built delivery without a dev environment.

Checks that the portable package is genuinely self-sufficient, rather than assuming it:

  1. every required file exists and is non-empty;
  2. the EXE is a real PE64 binary with the expected subsystem;
  3. the embedded frontend is actually inside the EXE (not a leftover empty table);
  4. the EXE does not import a Python, Qt or Node runtime, and does not depend on a
     debug CRT that a clean machine would lack;
  5. pdfium.dll is present and is a PE64 DLL;
  6. every licence the dependency record requires is shipped;
  7. the reports exist and their recorded exit codes are zero;
  8. the BUILD_MANIFEST hashes match the files on disk.

Exit code 0 only when every check passes.  A failing check prints the concrete reason.

Usage:

    python tools/verify_package.py [--delivery PATH] [--skip-launch]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_PARENT = REPO_ROOT.parent
# The delivery lives at <workspace>/03-交付, a SIBLING of 02-源码 where
# the source tree sits -- see 00-阅读入口与决策.md. SOURCE_PARENT is 02-源码,
# so the workspace root is its parent. Joining onto SOURCE_PARENT put the delivery one
# level too deep (02-源码/03-交付) instead of where the docs specify.
WORKSPACE_ROOT = SOURCE_PARENT.parent
DEFAULT_DELIVERY = WORKSPACE_ROOT / "03-交付" / "ComicCollageStudioNative"

# Libraries that must NOT appear as runtime imports: the packaged application is native.
FORBIDDEN_IMPORTS = {
    "python3": "Python runtime",
    "python31": "Python runtime",
    "python312": "Python runtime",
    "python313": "Python runtime",
    "python314": "Python runtime",
    "qwindows": "Qt",
    "qt5core": "Qt",
    "qt6core": "Qt",
    "pyside6": "PySide6",
    "node.exe": "Node",
    "libnode": "Node",
}

REQUIRED_LICENCES = [
    "PDFium.txt",
    "libwebp.txt",
    "nlohmann-json.txt",
    "WebView2.txt",
]


class Checker:
    def __init__(self) -> None:
        self.failures: list[str] = []
        self.notes: list[str] = []

    def check(self, condition: bool, message: str) -> bool:
        if not condition:
            self.failures.append(message)
            print(f"  FAIL  {message}")
            return False
        return True

    def note(self, message: str) -> None:
        self.notes.append(message)
        print(f"  ok    {message}")

    def report(self) -> int:
        print()
        if self.failures:
            print(f"VERIFY_FAILED ({len(self.failures)} problem(s))")
            for failure in self.failures:
                print(f"  - {failure}")
            return 1
        print("VERIFY_OK")
        return 0


def read_pe(data: bytes) -> dict | None:
    """Minimal PE header reader: machine, subsystem, and imported DLL names."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if e_lfanew + 0x18 > len(data) or data[e_lfanew : e_lfanew + 4] != b"PE\0\0":
        return None
    machine = struct.unpack_from("<H", data, e_lfanew + 4)[0]
    section_count = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    optional_offset = e_lfanew + 24
    magic = struct.unpack_from("<H", data, optional_offset)[0]
    pe32_plus = magic == 0x20B
    subsystem = struct.unpack_from("<H", data, optional_offset + 68)[0]

    # Import directory: entry 1 of the data directory.
    dd_offset = optional_offset + (112 if pe32_plus else 96)
    import_rva, import_size = struct.unpack_from("<II", data, dd_offset + 8)

    # Section table, to convert RVAs to file offsets.
    section_offset = optional_offset + struct.unpack_from(
        "<H", data, e_lfanew + 20
    )[0]
    sections = []
    for index in range(section_count):
        base = section_offset + index * 40
        if base + 40 > len(data):
            break
        virtual_size, virtual_address = struct.unpack_from("<II", data, base + 8)
        raw_size, raw_pointer = struct.unpack_from("<II", data, base + 16)
        sections.append((virtual_address, virtual_size, raw_pointer, raw_size))

    def rva_to_offset(rva: int) -> int | None:
        for virtual_address, virtual_size, raw_pointer, raw_size in sections:
            span = max(virtual_size, raw_size)
            if virtual_address <= rva < virtual_address + span:
                return raw_pointer + (rva - virtual_address)
        return None

    imports: list[str] = []
    if import_rva and import_size:
        offset = rva_to_offset(import_rva)
        if offset is not None:
            while offset + 20 <= len(data):
                original_first_thunk, _, _, name_rva, first_thunk = struct.unpack_from(
                    "<IIIII", data, offset
                )
                if name_rva == 0:
                    break
                name_offset = rva_to_offset(name_rva)
                if name_offset is None:
                    break
                end = data.find(b"\0", name_offset)
                if end < 0:
                    break
                imports.append(data[name_offset:end].decode("ascii", "replace"))
                offset += 20
                if not (original_first_thunk or first_thunk):
                    break

    return {
        "machine": machine,
        "subsystem": subsystem,
        "imports": imports,
        "pe32_plus": pe32_plus,
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--delivery", default=str(DEFAULT_DELIVERY))
    parser.add_argument("--skip-launch", action="store_true",
                        help="skip the launch smoke test")
    args = parser.parse_args()

    delivery = Path(args.delivery)
    checker = Checker()

    print(f"==> verifying {delivery}")
    if not checker.check(delivery.is_dir(), f"delivery directory missing: {delivery}"):
        return checker.report()

    portable = delivery / "portable-x64"
    reports = delivery / "reports"

    # ---------------------------------------------------------------- 1. files
    print("==> required files")
    required = {
        portable / "ComicCollageStudioNative.exe": "main executable",
        portable / "pdfium.dll": "PDF renderer",
        portable / "README.txt": "user documentation",
        portable / "licenses": "licence directory",
        delivery / "ComicCollageStudioNative-x64.zip": "release zip",
        delivery / "source" / "ComicCollageStudioNative-source.zip": "source archive",
    }
    for path, description in required.items():
        exists = path.exists()
        checker.check(exists, f"missing {description}: {path}")
        if exists and path.is_file():
            checker.check(path.stat().st_size > 0, f"empty {description}: {path}")

    # ---------------------------------------------------------------- 2. EXE
    print("==> executable")
    exe = portable / "ComicCollageStudioNative.exe"
    if exe.is_file():
        data = exe.read_bytes()
        pe = read_pe(data)
        if checker.check(pe is not None, "executable is not a valid PE file"):
            assert pe is not None
            # 0x8664 = AMD64.
            checker.check(pe["machine"] == 0x8664, f"unexpected machine 0x{pe['machine']:04X}, want x64")
            # 2 = WINDOWS_GUI: a console subsystem would flash a console window.
            checker.check(pe["subsystem"] == 2, f"unexpected subsystem {pe['subsystem']}, want GUI (2)")
            checker.check(pe["pe32_plus"], "executable is not PE32+")

            lower_imports = [name.lower() for name in pe["imports"]]
            found_forbidden = [
                (name, label)
                for name, label in FORBIDDEN_IMPORTS.items()
                if any(name in imported for imported in lower_imports)
            ]
            checker.check(
                not found_forbidden,
                "executable imports a forbidden runtime: "
                + ", ".join(f"{name} ({label})" for name, label in found_forbidden),
            )
            # The debug CRT cannot be assumed on a clean machine.
            debug_crt = [n for n in lower_imports if n.startswith("vcruntimed") or n.startswith("ucrtbased")]
            checker.check(not debug_crt, f"executable imports a debug CRT: {debug_crt}")

            # 04 §3 requires the CRT strategy to be stated AND to hold. DEPENDENCIES.md
            # claims static linkage, which means the RELEASE CRT must not be imported
            # either: dynamic linkage would need the VC++ redistributable installed on the
            # target machine, and its absence shows up as "VCRUNTIME140.dll not found" with
            # no hint about what to install. Asserting it here is what makes the documented
            # claim checkable rather than aspirational.
            release_crt = [
                n for n in lower_imports
                if n.startswith(("vcruntime140", "msvcp140", "ucrtbase", "api-ms-win-crt"))
            ]
            checker.check(
                not release_crt,
                "executable dynamically links the release CRT "
                f"({release_crt}); DEPENDENCIES.md claims static linkage",
            )
            # pdfium must be a runtime import, or PDF support silently cannot load.
            checker.check(
                any("pdfium" in n for n in lower_imports),
                "executable does not import pdfium.dll",
            )
            checker.note(f"PE64 GUI, {len(pe['imports'])} imports, no Python/Qt/Node/debug CRT")

    # ---------------------------------------------------------------- 3. embedded frontend
    print("==> embedded frontend")
    if exe.is_file():
        blob = exe.read_bytes()
        # The embedded bundle contains the entry document's marker text.
        checker.check(b"<div id=\"app\">" in blob or b"id=\"app\"" in blob,
                      "the embedded frontend entry document was not found inside the EXE")
        # A real Svelte bundle is tens of kilobytes; an empty table would be tiny.
        checker.check(len(blob) > 400_000,
                      f"executable looks too small to contain the frontend ({len(blob)} bytes)")
        checker.note(f"frontend assets present in a {len(blob):,}-byte executable")

    # ---------------------------------------------------------------- 4. pdfium
    print("==> pdfium.dll")
    pdfium = portable / "pdfium.dll"
    if pdfium.is_file():
        pdf_data = pdfium.read_bytes()
        pdf_pe = read_pe(pdf_data)
        if checker.check(pdf_pe is not None, "pdfium.dll is not a valid PE file"):
            assert pdf_pe is not None
            checker.check(pdf_pe["machine"] == 0x8664, "pdfium.dll is not x64")
            checker.note(f"pdfium.dll is PE64 ({len(pdf_data):,} bytes)")

    # ---------------------------------------------------------------- 5. licences
    print("==> licences")
    licences = portable / "licenses"
    for name in REQUIRED_LICENCES:
        path = licences / name
        exists = path.is_file() and path.stat().st_size > 0
        checker.check(exists, f"missing licence: licenses/{name}")
    third_party = licences / "PDFium-third-party"
    checker.check(third_party.is_dir() and any(third_party.iterdir()),
                  "missing bundled PDFium third-party licences")
    if third_party.is_dir():
        checker.note(f"{len(list(third_party.iterdir()))} PDFium third-party licences shipped")

    # ---------------------------------------------------------------- 6. reports
    print("==> reports")
    expected_reports = [
        "TEST_REPORT.md",
        "COMPATIBILITY_DIFFS.md",
        "SIZE_REPORT.md",
        "PERFORMANCE_REPORT.md",
        "BUILD_MANIFEST.json",
        "KNOWN_ISSUES.md",
        "VISUAL_DIFF.md",
        "RESOURCE_REPORT.md",
        "WEBVIEW_TREE.md",
        "DPI_SCALING.md",
        "VISUAL_REVIEW.md",
        "COMIC_CONTENT_DIFF.md",
        "TEST_MATRIX_AUDIT.md",
        "CLEAN_ENVIRONMENT.md",
        "PROTOCOL_CONTRACT.md",
        "FRESH_USER.md",
        "DEPENDENCIES.md",
        "PARAM_USAGE.md",
        "BENCHMARK.md",
        "EXE_RESOURCES.md",
        "protocol.schema.json",
        "contract-samples.json",
    ]
    for name in expected_reports:
        path = reports / name
        exists = path.is_file() and path.stat().st_size > 0
        checker.check(exists, f"missing report: reports/{name}")

    manifest_path = reports / "BUILD_MANIFEST.json"
    if manifest_path.is_file():
        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as error:
            checker.check(False, f"BUILD_MANIFEST.json is not valid JSON: {error}")
            manifest = {}
        if manifest:
            results = manifest.get("testResults", {})
            for key in ("ctestExitCode", "frontendCheckExitCode",
                        "frontendTestExitCode", "frontendBuildExitCode"):
                code = results.get(key)
                checker.check(code == 0, f"{key} is {code!r}, expected 0")
            # Hashes must match what is on disk.
            mismatches = []
            for entry in manifest.get("files", []):
                target = portable / entry["path"]
                if not target.is_file():
                    mismatches.append(f"{entry['path']} (missing)")
                    continue
                digest = hashlib.sha256(target.read_bytes()).hexdigest()
                if digest != entry["sha256"]:
                    mismatches.append(f"{entry['path']} (hash differs)")
            checker.check(not mismatches,
                          "manifest does not match the files on disk: " + ", ".join(mismatches[:5]))
            if not mismatches:
                checker.note(f"manifest hashes verified for {len(manifest.get('files', []))} files")

    # ---------------------------------------------------------------- 7. docs sanity
    print("==> documentation")
    readme = portable / "README.txt"
    if readme.is_file():
        text = readme.read_text(encoding="utf-8", errors="replace")
        # The runtime requirement must be stated, not left to discovery.
        checker.check("WebView2" in text, "README does not mention the WebView2 requirement")
        checker.check(len(text) > 300, "README is suspiciously short")

    # ---------------------------------------------------------------- 8. launch
    if not args.skip_launch and exe.is_file():
        print("==> launch smoke test")
        try:
            process = subprocess.Popen(
                [str(exe)],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                cwd=str(portable),
            )
        except OSError as error:
            checker.check(False, f"could not launch the packaged executable: {error}")
            process = None
        if process is not None:
            # Give it time to create its window, then confirm it is still alive: an
            # immediate exit means the package cannot start on this machine.
            time.sleep(8)
            alive = process.poll() is None
            checker.check(alive, "the packaged executable exited immediately on launch")
            if alive:
                checker.note("packaged executable launched and stayed running")
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()

    # ---------------------------------------------------------------- 9. clean-dir extraction
    print("==> clean directory extraction")
    zip_path = delivery / "ComicCollageStudioNative-x64.zip"
    if zip_path.is_file():
        with tempfile.TemporaryDirectory(prefix="ccs-verify-") as temporary:
            try:
                shutil.unpack_archive(str(zip_path), temporary)
            except (shutil.ReadError, OSError) as error:
                checker.check(False, f"the release zip could not be extracted: {error}")
            else:
                extracted = Path(temporary)
                checker.check((extracted / "ComicCollageStudioNative.exe").is_file(),
                              "the zip does not contain the executable at its root")
                checker.check((extracted / "pdfium.dll").is_file(),
                              "the zip does not contain pdfium.dll")
                checker.check((extracted / "README.txt").is_file(),
                              "the zip does not contain README.txt")
                checker.note("zip extracts to a complete runnable directory")

    return checker.report()


if __name__ == "__main__":
    raise SystemExit(main())
