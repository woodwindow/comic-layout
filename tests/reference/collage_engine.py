from __future__ import annotations

import json
import logging
import os
import shutil
import threading
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Callable, Iterable, Optional

from PIL import Image, ImageDraw, ImageFont, ImageOps

from utils import PAPER_SIZES, SUPPORTED_EXT, natural_sort_key

ProgressCallback = Callable[[int, int, str], None]
LogCallback = Callable[[str], None]


@dataclass(slots=True)
class CollageSettings:
    # Defaults are the defaults from the user's original comic_print.py/utils.py.
    paper: str = "A4"
    orientation: str = "landscape"
    mode: str = "japanese"
    spacing: int = 60
    margin: int = 80
    dpi: int = 300
    threads: int = 4
    font_path: str = ""
    base_mode: str = "自然顺序"
    print_order: str = "正常顺序"
    sheets_per_group: int = 4
    name_digits: int = 3
    start_num: int = 1
    fill_blank: bool = True
    ext: str = ".png"
    show_page_num: bool = True
    page_font_size: int = 40
    page_offset_x: int = 0
    page_offset_y: int = 0
    show_guides: bool = False

    @classmethod
    def from_mapping(cls, values: dict) -> "CollageSettings":
        fields = cls.__dataclass_fields__
        clean = {key: values[key] for key in fields if key in values}
        int_fields = {
            "spacing", "margin", "dpi", "threads", "sheets_per_group", "name_digits",
            "start_num", "page_font_size", "page_offset_x", "page_offset_y",
        }
        bool_fields = {"fill_blank", "show_page_num", "show_guides"}
        for key in int_fields:
            if key in clean:
                try:
                    clean[key] = int(clean[key])
                except (TypeError, ValueError):
                    clean.pop(key)
        for key in bool_fields:
            if key in clean:
                clean[key] = bool(clean[key])
        return cls(**clean)

    def to_dict(self) -> dict:
        return asdict(self)

    def normalized(self) -> "CollageSettings":
        """Normalize only value types and enumerations; do not alter collage formulas."""
        result = CollageSettings.from_mapping(self.to_dict())
        if result.paper not in PAPER_SIZES:
            result.paper = "A4"
        if result.orientation not in {"landscape", "portrait"}:
            result.orientation = "landscape"
        if result.mode not in {"chinese", "japanese"}:
            result.mode = "japanese"
        if result.base_mode not in {"自然顺序", "骑马钉", "单页装订（竖版）"}:
            result.base_mode = "自然顺序"
        if result.print_order not in {"正常顺序", "双页打印", "单页打印"}:
            result.print_order = "正常顺序"
        if result.sheets_per_group < 2:
            result.sheets_per_group = 2
        if result.threads < 1:
            result.threads = 1
        if result.dpi <= 0:
            result.dpi = 300
        if result.name_digits < 1:
            result.name_digits = 1
        return result


@dataclass(slots=True)
class PageEntry:
    items: list[Optional[str]]
    page_nums: list[Optional[int]]


@dataclass(slots=True)
class ExportResult:
    output_dir: str
    total_pages: int
    serial_json: str


def scan_image_folder(folder_path: str) -> list[str]:
    folder = Path(folder_path)
    if not folder.is_dir():
        raise FileNotFoundError("选择的图片文件夹不存在。")
    files = [path for path in folder.iterdir() if path.is_file() and path.suffix.lower() in SUPPORTED_EXT]
    files.sort(key=lambda path: natural_sort_key(path.name))
    if not files:
        raise ValueError("该文件夹中没有可用的图片文件。")
    return [str(path) for path in files]


def calc_rearrange_order(total_pages: int) -> list[int]:
    """双页打印页序改为完全倒序排列。"""
    return list(range(total_pages, 0, -1))


def page_order(total_pages: int) -> list[int]:
    """Copied from the user's original comic_print.py."""
    even_pages = sorted([p for p in range(1, total_pages + 1) if p % 2 == 0])
    odd_pages = sorted([p for p in range(1, total_pages + 1) if p % 2 != 0], reverse=True)
    return even_pages + odd_pages


class CollageEngine:
    """
    PySide6-facing adapter for the user's original comic_print.py algorithms.

    Page ordering, canvas size, scaling, special-image placement, page-number placement,
    naming and grouping intentionally follow the uploaded original implementation.
    """

    def __init__(self, settings: CollageSettings):
        self.settings = settings.normalized()

    def update_settings(self, settings: CollageSettings) -> None:
        self.settings = settings.normalized()

    @staticmethod
    def _adjust_chapter_pages(file_list: Iterable[str]) -> list[Optional[str]]:
        adjusted_list: list[Optional[str]] = []
        for item in file_list:
            current_page = len(adjusted_list) + 1
            is_chapter_start = False
            if item is not None:
                filename = os.path.basename(item)
                if "_01" in filename:
                    is_chapter_start = True
            if is_chapter_start and current_page % 2 == 1:
                adjusted_list.append(None)
            adjusted_list.append(item)
        return adjusted_list

    def _generate_vertical_normal_order(
        self,
        file_list: list[Optional[str]],
        *,
        batch_compatible: bool = False,
    ) -> list[tuple[Optional[str], int]]:
        total = len(file_list)
        if total == 0:
            return []
        remainder = total % 8
        if remainder != 0:
            need = 8 - remainder
            file_list = file_list + [None] * need
            y = total + need
        else:
            y = total

        # batch_process(1).py hard-codes 4 here; comic_print(1).py reads the UI setting.
        t = 4 if batch_compatible else int(self.settings.sheets_per_group)
        total_canvases = y // 4
        result: list[tuple[Optional[str], int]] = []

        for j in range(1, total_canvases + 1):
            _x = (j // t) * t * 2  # Kept to mirror the original calculation.
            if j % 2 != 0:
                a = j
                b = y // 4 + j
                c = y // 2 + j
                d = (y // 4) * 3 + j
            else:
                a = y // 4 + j
                b = j
                c = (y // 4) * 3 + j
                d = y // 2 + j

            result.append((file_list[a - 1], a))
            result.append((file_list[b - 1], b))
            result.append((file_list[c - 1], c))
            result.append((file_list[d - 1], d))

        return result

    @staticmethod
    def _saddle_stitch_order(total_pages: int, group_size: int) -> list[int]:
        if group_size < 2:
            raise ValueError("group_size 必须 >= 2")
        group_size_pages = group_size * 2
        result: list[int] = []
        for start in range(1, total_pages + 1, group_size_pages):
            end = start + group_size_pages - 1
            left, right = start, end
            order: list[int] = []
            while left < right:
                order.extend([right, left, left + 1, right - 1])
                left += 2
                right -= 2
            result.extend(order)
        return result

    def _reorder_files(
        self,
        file_list: list[Optional[str]],
        *,
        batch_compatible: bool = False,
        log: Optional[LogCallback] = None,
    ) -> list[tuple[Optional[str], int]]:
        total = len(file_list)
        if total == 0:
            return []

        sheets_per_group = int(self.settings.sheets_per_group)
        if sheets_per_group < 2:
            sheets_per_group = 2
        group_size_pages = sheets_per_group * 2
        remainder = total % group_size_pages
        if remainder != 0:
            need = group_size_pages - remainder
            if not self.settings.fill_blank and not batch_compatible:
                orient_name = "横版" if self.settings.orientation == "landscape" else "竖版"
                raise ValueError(
                    f"{orient_name}骑马钉总页数需为 {group_size_pages} 的倍数，当前共 {total} 页，"
                    "请勾选“自动补白”或调整页数。"
                )
            file_list = file_list + [None] * need
            total = len(file_list)
            if batch_compatible and log:
                if self.settings.fill_blank:
                    log(f"    自动补 {need} 个空白页，满足骑马钉分组要求")
                else:
                    log(f"    ⚠️ 骑马钉总页数非 {group_size_pages} 倍数，已自动补 {need} 个空白页")

        seq = self._saddle_stitch_order(total, sheets_per_group)
        reordered: list[tuple[Optional[str], int]] = []
        for page in seq:
            if 1 <= page <= total:
                reordered.append((file_list[page - 1], page))
            else:
                raise IndexError(f"页码 {page} 超出范围 (1~{total})")
        return reordered

    def _reorder_for_vertical_saddle(
        self, work_list: list[tuple[Optional[str], int]]
    ) -> list[tuple[Optional[str], int]]:
        total = len(work_list)
        if total == 0:
            return work_list
        sheets_per_group = int(self.settings.sheets_per_group)
        if sheets_per_group < 2:
            sheets_per_group = 2
        seq = self._saddle_stitch_order(total, sheets_per_group)
        half = len(seq) // 2
        first_half = seq[:half]
        second_half = seq[half:]
        new_seq: list[int] = []
        for i in range(0, len(first_half), 2):
            a = first_half[i]
            b = first_half[i + 1] if i + 1 < len(first_half) else None
            c = second_half[i]
            d = second_half[i + 1] if i + 1 < len(second_half) else None
            if a is not None and b is not None and c is not None and d is not None:
                new_seq.extend([a, b, c, d])
        page_to_path = {page: path for path, page in work_list}
        new_work_list: list[tuple[Optional[str], int]] = []
        for page in new_seq:
            if page in page_to_path:
                new_work_list.append((page_to_path[page], page))
        return new_work_list

    def build_page_entries(
        self,
        image_paths: list[str],
        *,
        batch_compatible: bool = False,
        log: Optional[LogCallback] = None,
    ) -> list[PageEntry]:
        if not image_paths:
            return []

        adjusted_paths = self._adjust_chapter_pages(image_paths)
        base = self.settings.base_mode
        print_ord = self.settings.print_order
        orientation = self.settings.orientation
        work_list: list[tuple[Optional[str], int]]

        if base == "骑马钉":
            try:
                work_list = self._reorder_files(
                    adjusted_paths,
                    batch_compatible=batch_compatible,
                    log=log,
                )
                if orientation == "portrait":
                    work_list = self._reorder_for_vertical_saddle(work_list)
            except Exception as exc:
                if not batch_compatible:
                    raise
                if log:
                    log(f"    骑马钉重排失败：{exc}，回退自然顺序")
                if orientation == "landscape":
                    if len(adjusted_paths) % 2 != 0:
                        adjusted_paths.append(None)
                    work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]
                else:
                    remainder = len(adjusted_paths) % 4
                    if remainder != 0:
                        adjusted_paths += [None] * (4 - remainder)
                    work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]
        elif base == "单页装订（竖版）":
            if orientation == "landscape":
                if len(adjusted_paths) % 2 != 0:
                    adjusted_paths.append(None)
                work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]
            else:
                work_list = self._generate_vertical_normal_order(
                    adjusted_paths, batch_compatible=batch_compatible
                )
        else:
            if orientation == "landscape":
                if len(adjusted_paths) % 2 != 0:
                    adjusted_paths.append(None)
                work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]
            else:
                remainder = len(adjusted_paths) % 4
                if remainder != 0:
                    adjusted_paths += [None] * (4 - remainder)
                work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]

        step = 2 if orientation == "landscape" else 4
        # 双页打印不再按页组重排，而是将图片整体倒序后再重新分组：40,39,38,37...
        if print_ord == "双页打印":
            work_list = list(reversed(work_list))

        # The original batch code had an additional compatibility pad. Keep it only in batch mode.
        if batch_compatible and len(work_list) % step != 0:
            need = step - (len(work_list) % step)
            work_list.extend([(None, 0)] * need)
            if log:
                log(f"    补 {need} 个空白页，确保分组完整")

        entries: list[PageEntry] = []
        for i in range(0, len(work_list), step):
            items: list[Optional[str]] = []
            page_nums: list[Optional[int]] = []
            for j in range(step):
                item, pn = work_list[i + j]
                items.append(item)
                page_nums.append(pn)
            entries.append(PageEntry(items=items, page_nums=page_nums))

        if print_ord == "单页打印":
            order = page_order(len(entries))
            new_entries = []
            for idx in order:
                if 1 <= idx <= len(entries):
                    new_entries.append(entries[idx - 1])
            entries = new_entries

        return entries

    @staticmethod
    def _get_scale_factor(paper_w: int, paper_h: int) -> float:
        base_w = 3508
        return paper_w / base_w

    def _font(self, size: int) -> ImageFont.ImageFont:
        font_path = self.settings.font_path
        if font_path:
            try:
                return ImageFont.truetype(font_path, size)
            except Exception:
                try:
                    return ImageFont.truetype(font_path + ".ttf", size)
                except Exception:
                    pass
        try:
            return ImageFont.truetype("arial", size)
        except Exception:
            return ImageFont.load_default()

    def generate_image(self, entry: PageEntry, dpi_override: Optional[int] = None) -> Image.Image:
        """
        Generate a collage with the placement formulas from comic_print(1).py.

        Normal export keeps the original fixed 300-DPI canvas exactly. ``dpi_override`` is used
        only by the GUI preview worker to build a proportionally smaller canvas, so importing a
        folder does not have to render a full print-resolution A/B/C-size page before the dialog
        can close. It does not change exported image dimensions, ordering, placement or metadata.
        """
        settings = self.settings
        w, h = PAPER_SIZES[settings.paper]
        if settings.orientation == "landscape":
            w, h = h, w
        if dpi_override is not None:
            preview_ratio = max(0.1, min(1.0, float(dpi_override) / 300.0))
            w = max(1, int(round(w * preview_ratio)))
            h = max(1, int(round(h * preview_ratio)))
        scale = self._get_scale_factor(w, h)
        margin = int(settings.margin * scale)
        spacing = int(settings.spacing * scale)
        offset_x = int(settings.page_offset_x * scale)
        offset_y = int(settings.page_offset_y * scale)
        page_font_size = int(settings.page_font_size * scale)
        canvas = Image.new("RGB", (w, h), "white")
        show_page = settings.show_page_num

        def draw_num(draw_obj, text, cx, cy, fnt, x_off=0, y_off=0):
            bbox = draw_obj.textbbox((0, 0), text, font=fnt)
            tw = bbox[2] - bbox[0]
            th = bbox[3] - bbox[1]
            draw_obj.text(
                (cx - tw // 2 + x_off, cy - th // 2 + y_off),
                text,
                fill="black",
                font=fnt,
            )

        def is_special(item):
            if item is None:
                return False
            return "_" in os.path.basename(item)

        def load_and_fit(item, tile_w, tile_h):
            if item is not None:
                with Image.open(item) as opened:
                    img = opened.convert("RGB")
                    return ImageOps.fit(
                        img,
                        (tile_w, tile_h),
                        Image.Resampling.LANCZOS,
                        centering=(0.5, 0.5),
                    )
            return Image.new("RGB", (tile_w, tile_h), "white")

        def load_special(item, region_x0, region_y0, region_x1, region_y1, halign, valign):
            region_w = region_x1 - region_x0
            region_h = region_y1 - region_y0
            if item is None:
                return Image.new("RGB", (region_w, region_h), "white"), region_x0, region_y0
            with Image.open(item) as opened:
                img = opened.convert("RGB")
                img_w, img_h = img.size
                scale_ratio = min(region_w / img_w, region_h / img_h)
                new_w = int(img_w * scale_ratio)
                new_h = int(img_h * scale_ratio)
                resized_img = img.resize((new_w, new_h), Image.Resampling.LANCZOS)
            if halign == "left":
                paste_x = region_x0
            elif halign == "right":
                paste_x = region_x1 - new_w
            else:
                paste_x = region_x0 + (region_w - new_w) // 2
            if valign == "top":
                paste_y = region_y0
            elif valign == "bottom":
                paste_y = region_y1 - new_h
            else:
                paste_y = region_y0 + (region_h - new_h) // 2
            return resized_img, paste_x, paste_y

        mode = settings.mode
        items = entry.items
        page_nums = entry.page_nums
        if len(items) == 2:
            tile_height = h - 2 * margin
            tile_width = (w - 2 * margin - spacing) // 2
            left_x = margin
            right_x = margin + tile_width + spacing
            if mode == "chinese":
                left_item, right_item = items[0], items[1]
                left_page, right_page = page_nums[0], page_nums[1]
            else:
                left_item, right_item = items[1], items[0]
                left_page, right_page = page_nums[1], page_nums[0]

            left_is_special = is_special(left_item)
            if left_is_special:
                left_img, left_paste_x, left_paste_y = load_special(
                    left_item, 0, 0, w // 2, h, "right", "center"
                )
            else:
                left_img = load_and_fit(left_item, tile_width, tile_height)
                left_paste_x = left_x
                left_paste_y = margin

            right_is_special = is_special(right_item)
            if right_is_special:
                right_img, right_paste_x, right_paste_y = load_special(
                    right_item, w // 2, 0, w, h, "left", "center"
                )
            else:
                right_img = load_and_fit(right_item, tile_width, tile_height)
                right_paste_x = right_x
                right_paste_y = margin

            canvas.paste(left_img, (left_paste_x, left_paste_y))
            canvas.paste(right_img, (right_paste_x, right_paste_y))
            left_img.close()
            right_img.close()
            draw = ImageDraw.Draw(canvas)
            font = self._font(page_font_size)
            y_pos = h - margin // 2
            if show_page:
                if not left_is_special and left_item is not None and left_page is not None:
                    cx = left_x + tile_width // 2
                    draw_num(draw, str(left_page), cx, y_pos, font, x_off=-offset_x, y_off=offset_y)
                if not right_is_special and right_item is not None and right_page is not None:
                    cx = right_x + tile_width // 2
                    draw_num(draw, str(right_page), cx, y_pos, font, x_off=offset_x, y_off=offset_y)

        elif len(items) == 4:
            tile_w = (w - 2 * margin - spacing) // 2
            tile_h = (h - 2 * margin - spacing) // 2
            tiles_pos = [
                (margin, margin, tile_w, tile_h),
                (margin + tile_w + spacing, margin, tile_w, tile_h),
                (margin, margin + tile_h + spacing, tile_w, tile_h),
                (margin + tile_w + spacing, margin + tile_h + spacing, tile_w, tile_h),
            ]
            if mode == "chinese":
                order = [0, 1, 2, 3]
            else:
                order = [1, 0, 3, 2]
            draw = ImageDraw.Draw(canvas)
            font = self._font(page_font_size)
            for idx_in_entry, (item, page_num) in enumerate(zip(items, page_nums)):
                tile_idx = order[idx_in_entry]
                x0, y0, rw, rh = tiles_pos[tile_idx]
                special = is_special(item)
                if special:
                    if tile_idx == 0:
                        img, paste_x, paste_y = load_special(
                            item, 0, 0, w // 2, h // 2, "right", "center"
                        )
                    elif tile_idx == 1:
                        img, paste_x, paste_y = load_special(
                            item, w // 2, 0, w, h // 2, "left", "center"
                        )
                    elif tile_idx == 2:
                        img, paste_x, paste_y = load_special(
                            item, 0, h // 2, w // 2, h, "right", "center"
                        )
                    elif tile_idx == 3:
                        img, paste_x, paste_y = load_special(
                            item, w // 2, h // 2, w, h, "left", "center"
                        )
                    else:
                        img = load_and_fit(item, rw, rh)
                        paste_x, paste_y = x0, y0
                else:
                    img = load_and_fit(item, rw, rh)
                    paste_x = x0
                    paste_y = y0
                canvas.paste(img, (paste_x, paste_y))
                img.close()
                if show_page and not special and item is not None and page_num is not None:
                    cx = x0 + rw // 2
                    cy = y0 + rh - margin // 2
                    x_off = -offset_x if tile_idx in (0, 2) else offset_x
                    draw_num(draw, str(page_num), cx, cy, font, x_off=x_off, y_off=offset_y)
        else:
            raise ValueError("items 长度必须为2或4")
        return canvas

    def draw_guides_on_image(self, image: Image.Image, entry: PageEntry) -> None:
        settings = self.settings
        if not settings.show_guides:
            return
        width, height = image.size
        paper_w, paper_h = PAPER_SIZES.get(settings.paper, PAPER_SIZES["A4"])
        if settings.orientation == "landscape":
            paper_w, paper_h = paper_h, paper_w
        logic_scale = self._get_scale_factor(width, height)
        margin = int(settings.margin * logic_scale)
        spacing = int(settings.spacing * logic_scale)
        draw = ImageDraw.Draw(image)
        guide = (239, 91, 104)

        def dashed_line(xy, width_px=1, dash=12, gap=8):
            x1, y1, x2, y2 = xy
            if x1 == x2:
                start, end = sorted((int(round(y1)), int(round(y2))))
                x = int(round(x1))
                for y in range(start, end, dash + gap):
                    draw.line((x, y, x, min(y + dash, end)), fill=guide, width=width_px)
            elif y1 == y2:
                start, end = sorted((int(round(x1)), int(round(x2))))
                y = int(round(y1))
                for x in range(start, end, dash + gap):
                    draw.line((x, y, min(x + dash, end), y), fill=guide, width=width_px)

        def dashed_rect(x0, y0, x1, y1):
            dashed_line((x0, y0, x1, y0))
            dashed_line((x0, y1, x1, y1))
            dashed_line((x0, y0, x0, y1))
            dashed_line((x1, y0, x1, y1))

        if len(entry.items) == 2:
            tile_width = (width - 2 * margin - spacing) // 2
            dashed_line((width // 2, 0, width // 2, height))
            left_rect = (margin, margin, margin + tile_width, height - margin)
            right_rect = (margin + tile_width + spacing, margin, width - margin, height - margin)
            for rect in (left_rect, right_rect):
                dashed_rect(*rect)
        elif len(entry.items) == 4:
            tile_w = (width - 2 * margin - spacing) // 2
            tile_h = (height - 2 * margin - spacing) // 2
            dashed_line((width // 2, 0, width // 2, height))
            dashed_line((0, height // 2, width, height // 2))
            rects = [
                (margin, margin, margin + tile_w, margin + tile_h),
                (margin + tile_w + spacing, margin, width - margin, margin + tile_h),
                (margin, margin + tile_h + spacing, margin + tile_w, height - margin),
                (margin + tile_w + spacing, margin + tile_h + spacing, width - margin, height - margin),
            ]
            for rect in rects:
                dashed_rect(*rect)

    def serial_number_data(self, image_paths: list[str], entries: list[PageEntry]) -> dict[str, dict[str, int]]:
        region_keys = ["a", "b"] if self.settings.orientation == "landscape" else ["a", "b", "c", "d"]
        path_to_index = {os.path.normpath(path): idx + 1 for idx, path in enumerate(image_paths)}
        serial_number_data: dict[str, dict[str, int]] = {}
        for i, entry in enumerate(entries, start=1):
            page_map: dict[str, int] = {}
            for idx, item in enumerate(entry.items):
                page_map[region_keys[idx]] = 0 if item is None else path_to_index.get(os.path.normpath(item), 0)
            serial_number_data[str(i)] = page_map
        return serial_number_data

    def export(
        self,
        image_paths: list[str],
        entries: list[PageEntry],
        output_dir: str,
        clear_output: bool = True,
        progress: Optional[ProgressCallback] = None,
        cancel_event: Optional[threading.Event] = None,
    ) -> ExportResult:
        if not image_paths or not entries:
            raise ValueError("没有可导出的拼贴页面。")
        target = Path(output_dir)
        if target.exists() and clear_output:
            shutil.rmtree(target)
        target.mkdir(parents=True, exist_ok=True)

        serial_path = target / "serial_number.json"
        serial_path.write_text(
            json.dumps(
                {"Serial number": self.serial_number_data(image_paths, entries)},
                ensure_ascii=False,
                indent=4,
            ),
            encoding="utf-8",
        )

        settings = self.settings
        if settings.base_mode == "骑马钉":
            name_format = f"{{:0{settings.name_digits}d}}.png"
            start_number = settings.start_num
        else:
            name_format = "{:03d}.png"
            start_number = 1

        use_groups = settings.print_order == "单页打印"
        group_dirs: dict[str, Path] = {}
        if use_groups:
            group_dirs = {"a": target / "a组", "b": target / "b组"}
            for directory in group_dirs.values():
                directory.mkdir(parents=True, exist_ok=True)

        total = len(entries)
        completed = 0
        completed_lock = threading.Lock()

        def save_one(i: int, entry: PageEntry) -> str:
            if cancel_event and cancel_event.is_set():
                raise InterruptedError("导出已取消。")
            image = self.generate_image(entry)
            filename = name_format.format(start_number + i)
            if use_groups:
                try:
                    page_num = int(filename.split(".")[0])
                except Exception:
                    page_num = i + 1
                # 单页打印分组命名互换：原 odd->a组 / even->b组 改为 odd->b组 / even->a组
                destination = group_dirs["b" if page_num % 2 == 1 else "a"] / filename
            else:
                destination = target / filename
            try:
                image.save(destination, dpi=(settings.dpi, settings.dpi))
            finally:
                image.close()
            return filename

        worker_count = max(1, int(settings.threads))
        with ThreadPoolExecutor(max_workers=worker_count) as executor:
            futures = [executor.submit(save_one, i, entry) for i, entry in enumerate(entries)]
            for future in as_completed(futures):
                if cancel_event and cancel_event.is_set():
                    for pending in futures:
                        pending.cancel()
                    raise InterruptedError("导出已取消。")
                filename = future.result()
                with completed_lock:
                    completed += 1
                    done = completed
                if progress:
                    progress(done, total, filename)

        logging.info("导出完成：%s，共 %s 页", target, total)
        return ExportResult(str(target), total, str(serial_path))
