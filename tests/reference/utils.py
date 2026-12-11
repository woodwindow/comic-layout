from __future__ import annotations

import json
import logging
import os
import re
import sys
from pathlib import Path
from typing import Any

SERIES_MAP = {
    "A系列": [f"A{i}" for i in range(11)],
    "B系列": [f"B{i}" for i in range(11)],
    "C系列": [f"C{i}" for i in range(11)],
    "开本规格": ["全开", "对开", "4开", "8开", "16开", "32开", "64开"],
}

PAPER_SIZES_MM = {
    "A0": (841, 1189), "A1": (594, 841), "A2": (420, 594), "A3": (297, 420),
    "A4": (210, 297), "A5": (148, 210), "A6": (105, 148), "A7": (74, 105),
    "A8": (52, 74), "A9": (37, 52), "A10": (26, 37),
    "B0": (1000, 1414), "B1": (707, 1000), "B2": (500, 707), "B3": (353, 500),
    "B4": (250, 353), "B5": (176, 250), "B6": (125, 176), "B7": (88, 125),
    "B8": (62, 88), "B9": (44, 62), "B10": (31, 44),
    "C0": (917, 1297), "C1": (648, 917), "C2": (458, 648), "C3": (324, 458),
    "C4": (229, 324), "C5": (162, 229), "C6": (114, 162), "C7": (81, 114),
    "C8": (57, 81), "C9": (40, 57), "C10": (28, 40),
    "全开": (889, 1194), "对开": (597, 889), "4开": (444, 597),
    "8开": (298, 444), "16开": (222, 298), "32开": (148, 222), "64开": (111, 148),
}

PAPER_SIZES = {name: (max(1, int(round(w * 300 / 25.4))), max(1, int(round(h * 300 / 25.4)))) for name, (w, h) in PAPER_SIZES_MM.items()}

SUPPORTED_EXT = (".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff")


def mm_to_px(mm: float, dpi: int = 300) -> int:
    return max(1, int(round(mm * dpi / 25.4)))


def paper_size_px(name: str, dpi: int = 300, orientation: str = "portrait") -> tuple[int, int]:
    width_mm, height_mm = PAPER_SIZES_MM.get(name, PAPER_SIZES_MM["A4"])
    width = mm_to_px(width_mm, dpi)
    height = mm_to_px(height_mm, dpi)
    if orientation == "landscape":
        width, height = height, width
    return width, height


def natural_sort_key(value: str) -> list[Any]:
    return [int(text) if text.isdigit() else text.casefold() for text in re.split(r"(\d+)", value)]


def app_dir() -> Path:
    if getattr(sys, "frozen", False):
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parent


CONFIG_PATH = app_dir() / "config.json"
LOG_PATH = app_dir() / "app.log"

DEFAULT_CONFIG: dict[str, Any] = {
    "paper": "A4",
    "orientation": "portrait",
    "mode": "japanese",
    "spacing": 95,
    "margin": 55,
    "dpi": 300,
    "threads": 8,
    "font_path": "",
    "sheets_per_group": 4,
    "name_digits": 3,
    "start_num": 1,
    "fill_blank": True,
    "ext": ".png",
    "show_page_num": True,
    "page_font_size": 40,
    "page_offset_x": 0,
    "page_offset_y": 46,
    "base_mode": "骑马钉",
    "print_order": "正常顺序",
    "show_guides": True,
    "last_folder": "",
    "window_geometry": "1440x920",
    "batch_task_list": ["自动分割", "漫画拼贴", "最终整理"],
    "cover_canvas_paper": "A4",
    "cover_dpi": "300",
    "cover_book_paper": "A4",
    "cover_book_orientation": "landscape",
    "cover_spine_width": "10",
    "cover_show_flap": True,
    "cover_show_guides": False,
    "cover_show_crop_marks": False,
    "cover_puzzle_mode": False,
    "cover_hide_crop_horizontal": False,
    "cover_double_export": False,
    "spine_color": "#cccccc",
    "presets": {
        "landscape": {"spacing": 60, "margin": 80, "page_font_size": 40, "page_offset_x": 0, "page_offset_y": -10},
        "portrait": {"spacing": 95, "margin": 55, "page_font_size": 40, "page_offset_x": 0, "page_offset_y": 46},
    },
}


def load_config() -> dict[str, Any]:
    data = dict(DEFAULT_CONFIG)
    data["presets"] = {k: dict(v) for k, v in DEFAULT_CONFIG["presets"].items()}
    try:
        if CONFIG_PATH.exists():
            raw = json.loads(CONFIG_PATH.read_text(encoding="utf-8-sig"))
            if isinstance(raw, dict):
                for key, value in raw.items():
                    if key == "presets" and isinstance(value, dict):
                        for orient, preset in value.items():
                            if orient in data["presets"] and isinstance(preset, dict):
                                data["presets"][orient].update(preset)
                    else:
                        data[key] = value
    except Exception as exc:
        logging.warning("读取配置失败，将使用默认配置：%s", exc)
    return data


def save_config(config: dict[str, Any]) -> None:
    try:
        CONFIG_PATH.write_text(json.dumps(config, ensure_ascii=False, indent=2), encoding="utf-8")
    except Exception as exc:
        logging.error("保存配置失败：%s", exc)


def setup_logging() -> None:
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s - %(levelname)s - %(message)s",
        handlers=[logging.FileHandler(LOG_PATH, encoding="utf-8"), logging.StreamHandler()],
        force=True,
    )


def scan_system_fonts() -> dict[str, str]:
    font_dirs: list[Path] = []
    if os.name == "nt":
        windir = Path(os.environ.get("WINDIR", "C:/Windows"))
        font_dirs.append(windir / "Fonts")
        local = Path(os.environ.get("LOCALAPPDATA", ""))
        roaming = Path(os.environ.get("APPDATA", ""))
        if str(local):
            font_dirs.append(local / "Microsoft" / "Windows" / "Fonts")
        if str(roaming):
            font_dirs.append(roaming / "Microsoft" / "Windows" / "Fonts")
    elif sys.platform == "darwin":
        font_dirs.extend([Path("/System/Library/Fonts"), Path("/Library/Fonts"), Path.home() / "Library/Fonts"])
    else:
        font_dirs.extend([Path("/usr/share/fonts"), Path("/usr/local/share/fonts"), Path.home() / ".fonts"])

    fonttools_available = True
    try:
        from fontTools.ttLib import TTFont
    except Exception:
        fonttools_available = False
        TTFont = None  # type: ignore

    result: dict[str, str] = {}
    for directory in font_dirs:
        if not directory.is_dir():
            continue
        try:
            for path in directory.rglob("*"):
                if path.suffix.lower() not in {".ttf", ".otf", ".ttc"}:
                    continue
                display = path.stem
                if fonttools_available:
                    try:
                        font = TTFont(str(path), fontNumber=0, lazy=True)
                        names = []
                        for record in font["name"].names:
                            if record.nameID == 1:
                                try:
                                    names.append(record.toUnicode())
                                except Exception:
                                    continue
                        font.close()
                        chinese = next((n for n in names if any("\u4e00" <= c <= "\u9fff" for c in n)), None)
                        display = chinese or (names[0] if names else display)
                    except Exception:
                        pass
                result.setdefault(display, str(path))
        except Exception as exc:
            logging.debug("扫描字体目录失败 %s: %s", directory, exc)
    return dict(sorted(result.items(), key=lambda item: item[0].casefold()))
