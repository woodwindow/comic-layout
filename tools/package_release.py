"""Package the Windows x64 release after building the Release preset."""
import hashlib
import shutil
import zipfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "build/windows-x64-release/bin"
RELEASE = ROOT / "release/v1.0"
PROGRAM = RELEASE / "windows-x64"


def main():
    pdfium = ROOT / "third_party/pdfium"
    webp = ROOT / "third_party/src/libwebp-1.4.0/libwebp-1.4.0"
    webview = ROOT / "third_party/webview2-sdk"
    files = {
        "ComicCollageStudioNative.exe": BIN / "ComicCollageStudioNative.exe",
        "pdfium.dll": BIN / "pdfium.dll",
        "README.md": ROOT / "docs/releases/v1.0.md",
        "licenses/PDFium.txt": pdfium / "LICENSE",
        "licenses/libwebp.txt": webp / "COPYING",
        "licenses/libwebp-PATENTS.txt": webp / "PATENTS",
        "licenses/WebView2-SDK.txt": webview / "LICENSE.txt",
        "licenses/WebView2-NOTICE.txt": webview / "NOTICE.txt",
        "licenses/WebView2.txt": ROOT / "packaging/licenses/WebView2.txt",
        "licenses/nlohmann-json.txt": ROOT / "packaging/licenses/nlohmann-json.txt",
    }
    pdf_licenses = pdfium / "licenses"
    if not pdf_licenses.is_dir():
        raise FileNotFoundError(pdf_licenses)
    for path in pdf_licenses.rglob("*"):
        if path.is_file():
            files["licenses/PDFium-third-party/" + path.relative_to(pdf_licenses).as_posix()] = path
    for source in files.values():
        if not source.is_file():
            raise FileNotFoundError(source)

    archive = RELEASE / "comic-layout-1.0-windows-x64.zip"
    PROGRAM.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as bundle:
        for name, source in sorted(files.items()):
            target = PROGRAM / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
            bundle.write(target, name)

    checksums = []
    for asset in (archive, PROGRAM / "ComicCollageStudioNative.exe"):
        digest = hashlib.sha256(asset.read_bytes()).hexdigest()
        checksums.append(f"{digest}  {asset.name}\n")
    (RELEASE / "SHA256SUMS.txt").write_bytes("".join(checksums).encode("ascii"))
    shutil.copyfile(ROOT / "docs/releases/v1.0.md", RELEASE / "RELEASE.md")
    print(archive)


if __name__ == "__main__":
    main()
