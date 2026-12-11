"""Draw duplex A4 verification sheets from ccs_print_plan_samples JSON."""

import argparse
import json
import os
from pathlib import Path

from reportlab.lib import colors
from reportlab.lib.units import mm
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen.canvas import Canvas


def arrow(canvas, x, y, length):
    canvas.line(x, y, x, y + length)
    canvas.line(x, y + length, x - 4, y + length - 5)
    canvas.line(x, y + length, x + 4, y + length - 5)


def draw_slot(canvas, page, x, y, width, height, position):
    ink = colors.HexColor("#131F38")
    quiet = colors.HexColor("#42526B")
    canvas.setFillColor(colors.HexColor("#F0F2F5") if page["blank"] else colors.white)
    canvas.setStrokeColor(colors.HexColor("#A0ACBE"))
    canvas.setLineWidth(0.6)
    canvas.rect(x + 15, y + 15, width - 30, height - 30, stroke=1, fill=1)
    center = x + width / 2

    canvas.setFillColor(ink)
    canvas.setStrokeColor(ink)
    canvas.setLineWidth(1.25)
    arrow(canvas, center, y + height * 0.75, 20)
    canvas.setFont("SampleBold", 11)
    canvas.drawCentredString(center, y + height * 0.75 - 14, "TOP")
    canvas.setFont("SampleBold", min(88, height / 5))
    canvas.drawCentredString(center, y + height * 0.44, str(page["pageNumber"]))

    canvas.setFont("SampleRegular", 12)
    label = "BLANK / END OF SIGNATURE" if page["blank"] else f"ORIGINAL {page['sourceIndex']:02d}"
    canvas.drawCentredString(center, y + height * 0.34, label)
    canvas.setFont("SampleBold", 8)
    canvas.setFillColor(quiet)
    canvas.drawCentredString(center, y + 33, position)


def draw_marks(canvas, width, height, cut):
    canvas.setStrokeColor(colors.HexColor("#131F38"))
    canvas.setFillColor(colors.HexColor("#131F38"))
    canvas.setLineWidth(0.65)
    canvas.setDash(6, 3)
    canvas.line(width / 2, 9, width / 2, height - 9)
    canvas.setDash()
    canvas.setFont("SampleBold", 7)
    canvas.drawString(width / 2 + 5, 10, "FOLD")
    if cut:
        canvas.setDash(2, 2)
        canvas.line(9, height / 2, width - 9, height / 2)
        canvas.setDash()
        canvas.drawString(11, height / 2 + 3, "CUT")


def draw_sample(sample, output):
    width = sample["paperWidthMm"] * mm
    height = sample["paperHeightMm"] * mm
    cut = sample["printInstructions"]["cut"] == "horizontal_center"
    slot_width = width / 2
    slot_height = height / (2 if cut else 1)
    direction = "RTL" if sample["sample"].endswith("japanese") else "LTR"
    flip = sample["printInstructions"]["duplexFlip"].replace("_", " ").upper()
    canvas = Canvas(str(output), pagesize=(width, height), pageCompression=1,
                    initialFontName="SampleRegular")
    canvas.setTitle(f"Duplex print check - {sample['sample']}")
    for side in sample["canvases"]:
        for page in side["pages"]:
            row, col = divmod(page["visualSlot"], 2)
            x = col * slot_width
            y = height - (row + 1) * slot_height
            pos = ("TOP " if row == 0 else "BOTTOM ") if cut else ""
            pos += "LEFT" if col == 0 else "RIGHT"
            draw_slot(canvas, page, x, y, slot_width, slot_height, pos)
        draw_marks(canvas, width, height, cut)
        canvas.setFillColor(colors.HexColor("#131F38"))
        canvas.setFont("SampleBold", 9)
        canvas.drawString(18, height - 31, f"SIG {side['signatureNumber']} / SHEET {side['sheetNumber']} / {side['side'].upper()}")
        canvas.drawRightString(width - 18, height - 31, f"A4 / {flip} / {direction} / 100%")
        canvas.showPage()
    canvas.save()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plan_json", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--font-dir", type=Path,
                        default=Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts")
    args = parser.parse_args()
    pdfmetrics.registerFont(TTFont("SampleRegular", str(args.font_dir / "arial.ttf")))
    pdfmetrics.registerFont(TTFont("SampleBold", str(args.font_dir / "arialbd.ttf")))
    samples = json.loads(args.plan_json.read_text(encoding="utf-8-sig"))
    args.output.mkdir(parents=True, exist_ok=True)
    for sample in samples:
        draw_sample(sample, args.output / (sample["sample"] + ".pdf"))


if __name__ == "__main__":
    main()
