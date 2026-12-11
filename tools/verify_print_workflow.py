"""Exercise one book through the native router and inspect the resulting PNG/PDF pixels.

Usage: python tools/verify_print_workflow.py --bin <release-bin> --out <new-fixture-dir>
Requires Pillow and PyMuPDF. The output directory must be new. No original books are used.
"""
import argparse
import hashlib
import io
import json
import shutil
import subprocess
import time
from collections import Counter
from pathlib import Path

import fitz
from PIL import Image, ImageChops, ImageDraw, ImageFont, ImageOps, ImageStat


def fixture(root):
    root.mkdir(parents=True, exist_ok=False)
    (root / ".acceptance-fixture").touch()
    for name in ("原稿", "编号", "选取", "分割", "印张", "PDF"):
        (root / name).mkdir()
    photos = sorted(Path("C:/Windows/Web/Wallpaper/Theme2").glob("*.jpg"))
    assert photos, "Test book needs the Windows landscape photographs"
    font = ImageFont.truetype("C:/Windows/Fonts/arialbd.ttf", 36)
    for index in range(1, 206):
        size = (540, 300) if index in {4, 201} else (228, 310)
        with Image.open(photos[index % len(photos)]) as src:
            image = ImageOps.fit(src.convert("RGB"), size)
        paint = ImageDraw.Draw(image)
        paint.rectangle((4, 4, 101, 55), fill="white")
        paint.text((13, 8), f"{index:03d}", fill="black", font=font)
        image.save(root / "原稿" / f"folio-{index:03d}.jpg", quality=84)


class Session:
    def __init__(self, exe, root):
        self.proc = subprocess.Popen([exe, root], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     text=True, encoding="utf-8")
        self.index = 0

    def send(self, message):
        self.proc.stdin.write(json.dumps(message, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"Fixture session closed: {self.proc.poll()}")
        return json.loads(line)

    def call(self, method, **params):
        self.index += 1
        result = self.send(dict(protocolVersion=1, kind="request", requestId=str(self.index),
                                method=method, params=params))
        if not result["ok"]:
            raise RuntimeError(f"{method}: {result['error']}")
        return result["result"]

    def terminal(self, operation, **params):
        job = self.call("jobs.start", operation=operation, **params)
        deadline = time.monotonic() + 600
        while time.monotonic() < deadline:
            result = self.call("jobs.get", jobId=job["jobId"])
            if result["state"] in {"succeeded", "failed", "cancelled", "partial"}:
                return result
            time.sleep(.1)
        raise TimeoutError(operation)

    def job(self, operation, **params):
        result = self.terminal(operation, **params)
        if result["state"] != "succeeded":
            raise RuntimeError(f"{operation}: {result}")
        return result["producedPaths"]

    def image(self, url):
        return Image.open(io.BytesIO(bytes.fromhex(self.send({"previewResource": url})["hex"]))).convert("RGB")

    def close(self):
        self.proc.stdin.close()
        self.proc.wait(timeout=60)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_batch(session, root):
    batch = root / "批量"
    for title, count in (("甲册", 8), ("乙册", 5)):
        originals = batch / title / "原文件"
        originals.mkdir(parents=True)
        for i in range(1, count + 1):
            shutil.copyfile(root / "原稿" / f"folio-{i:03d}.jpg", originals / f"{i:03d}.jpg")
    grant = session.send({"fixtureDirectory": batch.name, "purpose": "output"})["grantId"]
    recipe = dict(impositionVersion="corrected", baseMode="骑马钉", sheetsPerGroup=2, paper="A8",
                  orientation="landscape", margin=8, spacing=6, fillBlank=False)
    steps = [{"operation":"comic", "keep":True}]
    def preflight(**overrides):
        return session.call("batch.preflight", rootGrantId=grant, steps=steps, **(recipe | overrides))["books"]
    strict = {b["name"]:b for b in preflight()}
    assert strict["甲册"]["printStatus"] == "ready" and strict["乙册"]["printStatus"] == "blocked", strict
    padded = {b["name"]: b["printPlan"]["audit"]["blankCount"] for b in preflight(fillBlank=True)}
    assert padded == {"甲册":0,"乙册":3}
    trial, = preflight(bookPaths=[str(batch/"甲册")])
    assert trial["name"] == "甲册"
    result = session.terminal("runBatch", outputGrantId=grant, steps=steps, **recipe)
    assert result["state"] == "partial", result
    good = sorted((batch/"甲册").rglob("*.png"))
    assert len(good) == 4
    stamps = [(digest(p),p.stat().st_mtime_ns) for p in good]
    retried = session.terminal("runBatch", outputGrantId=grant, steps=steps,
                               **(recipe | {"fillBlank":True}), bookPaths=[str(batch/"乙册")])
    assert retried["state"] == "succeeded" and len(retried["items"]) == 1, retried
    assert len(list((batch/"乙册").rglob("*.png"))) == 4
    assert stamps == [(digest(p),p.stat().st_mtime_ns) for p in good]
    return {"preflight":{k:v["printStatus"] for k,v in strict.items()}, "blanksIfEnabled":padded,
            "trial":trial["name"], "batchState":result["state"], "retry":retried["items"],
            "previouslySuccessfulPNGsPreserved":len(stamps)}


def run(session, root):
    grants = {d.name: session.send({"fixtureDirectory": d.name,
              "purpose": "input" if d.name == "原稿" else "output"})["grantId"]
              for d in root.iterdir() if d.is_dir()}

    def scan(name, workspace):
        return session.call("assets.scan", directoryGrantId=grants[name], workspace=workspace,
                            probeDimensions=True)["assets"]

    source = scan("原稿", "sort")
    assert len(source) == 205
    fingerprints = {a["name"]: digest(Path(a["path"])) for a in source}
    thumbs = {}
    for ordinal in (201, 205):
        item = source[ordinal - 1]
        thumb = session.call("previews.thumbnail", assetId=item["path"], targetLongEdge=160)
        image = session.image(thumb["thumbnailUrl"])
        assert max(image.size) == 160
        thumbs[item["name"]] = image.size
    source.insert(2, source.pop(200))
    names = session.job("exportOrder", outputGrantId=grants["编号"],
                        orderedSources=[a["path"] for a in source], digits=3, startNumber=1)
    assert len(names) == 205 and digest(root / "编号" / names[2]) == fingerprints["folio-201.jpg"]
    ordered = scan("编号", "select")
    selected = {6, 204}
    for i, item in enumerate(ordered):
        item["selected"] = i in selected
    chosen = session.job("exportSelection", outputGrantId=grants["选取"], items=ordered)
    assert len(chosen) == 205 and sum("_00" in n for n in chosen) == 2
    split_input = scan("选取", "split")
    pieces = session.job("splitImages", outputGrantId=grants["分割"], items=split_input,
                         direction="chinese", batchCompatible=False)
    assert len(pieces) == 207
    paths = [str(root / "分割" / n) for n in pieces]
    recipe = dict(impositionVersion="corrected", baseMode="骑马钉", orientation="landscape",
                  readingDirection="chinese", printOrder="正常顺序", sheetsPerGroup=2,
                  paper="A8", margin=8, spacing=6, showPageNumbers=False, dpi=240, fillBlank=True)
    plan = session.call("plans.buildImposition", assets=paths, **recipe)
    counts = Counter(p["sourceIndex"] for c in plan["canvases"] for p in c["pages"] if not p["blank"])
    assert counts == Counter(range(1, 208))
    assert plan["audit"]["ok"] and plan["audit"]["blankCount"] == 1 and len(plan["canvases"]) == 104
    assert [p["assetPath"] for p in plan["readingPages"] if not p["blank"]] == paths
    identity = dict(planId=plan["planId"], planVersion=plan["planVersion"])
    faces = (0, 9, 100, 103)
    previews = {i: session.image(session.call("previews.request", **identity, canvasIndex=i,
                            targetLongEdge=874)["previewUrl"]) for i in faces}
    results = session.job("exportCollage", outputGrantId=grants["印张"], **identity)
    png = [root / "印张" / n for n in results if n.lower().endswith(".png")]
    assert len(png) == 104
    differences = []
    for index, picture in previews.items():
        with Image.open(png[index]) as out:
            assert out.size == (874, 614), (index, out.size)  # A8 at the fixed 300-DPI pixel grid
            assert out.info.get("dpi") and abs(out.info["dpi"][0] - 240) < 1
            reference = out.convert("RGB").resize(picture.size)
            difference = sum(ImageStat.Stat(ImageChops.difference(reference, picture)).mean) / 3
            assert difference < 2, (index, difference)
            differences.append(round(difference, 4))
    files = session.job("imagesToPdf", outputGrantId=grants["PDF"], images=list(map(str, png)),
                        fileName="核对本.pdf", fallbackDpi=240)
    with fitz.open(root / "PDF" / files[0]) as pdf:
        assert len(pdf) == len(png)
        pdf_errors = []
        for i, page in enumerate(pdf):
            xref = page.get_images()[0][0]
            pixmap = fitz.Pixmap(pdf, xref)
            inside = Image.frombytes("RGB", (pixmap.width, pixmap.height), pixmap.samples)
            with Image.open(png[i]) as frame:
                assert inside.size == frame.size
                delta = ImageChops.difference(inside, frame.convert("RGB"))
                error = sum(ImageStat.Stat(delta).mean) / 3
                assert error < 4, (i, error)
                pdf_errors.append(error)
    assert all(digest(root / "原稿" / name) == value for name, value in fingerprints.items())
    return {"sourceFiles":205, "lateThumbnails":thumbs, "reorderedOriginal201To":3,
            "selected":2,"splitInputs":2,"splitOutputs":len(pieces), "planId":identity["planId"],
            "audit":plan["audit"], "pngFaces":len(png),"pdfPages":len(png),
            "pixelChecksAtFaces":[i+1 for i in faces],"previewMeanPixelErrors":differences,
            "maxPdfMeanPixelError":round(max(pdf_errors),4),"unchangedOriginalFiles":205}


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    target = args.out.resolve()
    fixture(target)
    verify = Session(args.bin.resolve() / "ccs_fixture_session.exe", target)
    try:
        report = run(verify, target)
        report["batchBooks"] = verify_batch(verify, target)
        (target / "workflow-result.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), "utf-8")
        print(json.dumps(report, ensure_ascii=False))
    finally:
        verify.close()
