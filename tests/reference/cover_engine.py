from __future__ import annotations

import logging
import os
import threading
from typing import Callable, Optional

from PIL import Image, ImageDraw

from utils import PAPER_SIZES_MM

ProgressCallback = Callable[[int, int, str], None]


def _noop_progress(_done: int, _total: int, _detail: str = "") -> None:
    pass


def _check_cancel(cancel_event: Optional[threading.Event]) -> None:
    if cancel_event is not None and cancel_event.is_set():
        raise InterruptedError("已取消封面生成。")


def _resize_contain(path: str, target_size: tuple[int, int]) -> Image.Image:
    """按原版 resize_contain：等比例完整放入目标区域并居中。"""
    target_w, target_h = (int(target_size[0]), int(target_size[1]))
    with Image.open(path) as opened:
        source = opened.convert("RGBA")
    try:
        img_w, img_h = source.size
        if img_w == 0 or img_h == 0:
            return Image.new("RGBA", (target_w, target_h), (255, 255, 255, 0))
        ratio = min(target_w / img_w, target_h / img_h)
        new_w = int(img_w * ratio)
        new_h = int(img_h * ratio)
        resized = source.resize((new_w, new_h), Image.Resampling.LANCZOS)
    finally:
        source.close()
    canvas = Image.new("RGBA", (target_w, target_h), (255, 255, 255, 0))
    x = (target_w - new_w) // 2
    y = (target_h - new_h) // 2
    canvas.paste(resized, (x, y), resized)
    resized.close()
    return canvas


def _draw_dashed(
    draw: ImageDraw.ImageDraw,
    xy: tuple[int, int, int, int],
    fill,
    *,
    width: int = 1,
    dash_len: int = 5,
    gap_len: int = 5,
) -> None:
    x1, y1, x2, y2 = (int(round(v)) for v in xy)
    if x1 == x2:
        start_y, end_y = sorted((y1, y2))
        for pos in range(start_y, end_y, dash_len + gap_len):
            draw.rectangle([x1, pos, x1 + width, min(pos + dash_len, end_y)], fill=fill)
    elif y1 == y2:
        start_x, end_x = sorted((x1, x2))
        for pos in range(start_x, end_x, dash_len + gap_len):
            draw.rectangle([pos, y1, min(pos + dash_len, end_x), y1 + width], fill=fill)
    else:
        draw.line((x1, y1, x2, y2), fill=fill, width=width)


def _paste_canvas_window(target: Image.Image, source: Image.Image, pos: tuple[int, int]) -> None:
    """Paste only the portion of ``source`` that falls inside the target canvas.

    This keeps the full cover/unfold image intact, while the canvas acts purely as a visible
    window. Content outside the canvas is not rendered into the canvas preview/export.
    """
    x, y = int(pos[0]), int(pos[1])
    left = max(0, x)
    top = max(0, y)
    right = min(target.width, x + source.width)
    bottom = min(target.height, y + source.height)
    if right <= left or bottom <= top:
        return
    src_box = (left - x, top - y, right - x, bottom - y)
    region = source.crop(src_box)
    try:
        target.paste(region, (left, top))
    finally:
        region.close()



def render_cover(
    settings: dict,
    paths: dict[str, str],
    preview_dpi: Optional[int] = None,
    *,
    progress: Optional[ProgressCallback] = None,
    cancel_event: Optional[threading.Event] = None,
) -> dict:
    """
    Pure-Pillow port of the original CustomTkinter cover_generator.py canvas logic.

    Red guide lines are applied only to ``preview_image``. Export canvases remain unchanged,
    except for optional black crop marks exactly as in the original implementation.
    """
    progress = progress or _noop_progress
    _check_cancel(cancel_event)

    try:
        dpi = int(preview_dpi if preview_dpi is not None else settings.get("dpi", 300))
    except (TypeError, ValueError):
        dpi = 300
    if dpi <= 0:
        dpi = 300

    canvas_paper = str(settings.get("canvas_paper", "A4"))
    cw_mm, ch_mm = PAPER_SIZES_MM.get(canvas_paper, (210, 297))
    canvas_w_mm = max(cw_mm, ch_mm)
    canvas_h_mm = min(cw_mm, ch_mm)

    def mm_to_px(value: float) -> int:
        return int(round(float(value) * dpi / 25.4))

    canvas_w_px = mm_to_px(canvas_w_mm)
    canvas_h_px = mm_to_px(canvas_h_mm)

    book_paper = str(settings.get("book_paper", "A4"))
    x_mm, y_mm = PAPER_SIZES_MM.get(book_paper, (210, 297))
    book_long = max(x_mm, y_mm)
    book_short = min(x_mm, y_mm)

    orient = str(settings.get("book_orientation", "landscape"))
    show_flap = bool(settings.get("show_flap", True))
    show_guides = bool(settings.get("guides", False))
    show_crop_marks = bool(settings.get("crop_marks", False))
    puzzle_mode = bool(settings.get("puzzle_mode", False))
    double_export = bool(settings.get("double_export", False)) and puzzle_mode
    hide_horizontal = bool(settings.get("hide_horizontal", False))
    spine_color = str(settings.get("spine_color", "#cccccc") or "#cccccc")

    if orient == "landscape":
        region_h_mm = book_short
        cover_w_mm = book_long / 2
    else:
        region_h_mm = book_long / 2
        cover_w_mm = book_short / 2

    flap_w_mm = cover_w_mm * 0.618 if show_flap else 0.0
    try:
        spine_w_mm = float(settings.get("spine_width", 10))
    except (TypeError, ValueError):
        spine_w_mm = 10.0

    total_w_mm = 2 * flap_w_mm + 2 * cover_w_mm + spine_w_mm
    total_h_mm = region_h_mm
    total_w_px = mm_to_px(total_w_mm)
    total_h_px = mm_to_px(total_h_mm)
    cover_w_px = mm_to_px(cover_w_mm)
    flap_w_px = mm_to_px(flap_w_mm) if show_flap else 0
    spine_w_px = mm_to_px(spine_w_mm) if spine_w_mm > 0 else 0

    sizes = {
        "cover_w_px": cover_w_px,
        "flap_w_px": flap_w_px,
        "spine_w_px": spine_w_px,
        "total_h_px": total_h_px,
        "total_w_px": total_w_px,
        "canvas_w_px": canvas_w_px,
        "canvas_h_px": canvas_h_px,
        "canvas_w_mm": canvas_w_mm,
        "canvas_h_mm": canvas_h_mm,
        "cover_w_mm": cover_w_mm,
        "flap_w_mm": flap_w_mm,
        "spine_w_mm": spine_w_mm,
        "total_h_mm": total_h_mm,
        "total_w_mm": total_w_mm,
    }

    guide_lines: list[tuple[int, int, int, int]] = []
    full_canvas_left: Optional[Image.Image] = None
    full_canvas_right: Optional[Image.Image] = None
    info_text = ""
    progress(1, 4, "计算封面与画布尺寸")

    def paste_region(target: Image.Image, key: str, pos: tuple[int, int], size: tuple[int, int]) -> None:
        path = paths.get(key, "")
        if not path or not os.path.isfile(path):
            return
        _check_cancel(cancel_event)
        try:
            image = _resize_contain(path, size)
            try:
                target.paste(image, pos, image)
            finally:
                image.close()
        except Exception as exc:
            labels = {
                "left_cover": "左封面", "right_cover": "右封面",
                "left_flap": "左勒口", "right_flap": "右勒口", "spine": "书脊",
            }
            logging.error("%s加载失败: %s", labels.get(key, key), exc)

    if not puzzle_mode:
        cover = Image.new("RGBA", (total_w_px, total_h_px), (255, 255, 255, 0))
        draw = ImageDraw.Draw(cover)
        flap_left_x = 0
        cover_left_x = flap_left_x + flap_w_px
        spine_x = cover_left_x + cover_w_px
        cover_right_x = spine_x + spine_w_px
        flap_right_x = cover_right_x + cover_w_px

        draw.rectangle([cover_left_x, 0, cover_left_x + cover_w_px, total_h_px], fill="white")
        draw.rectangle([cover_right_x, 0, cover_right_x + cover_w_px, total_h_px], fill="white")
        draw.rectangle(
            [spine_x, 0, spine_x + spine_w_px, total_h_px],
            fill="white" if paths.get("spine") and os.path.isfile(paths["spine"]) else spine_color,
        )
        if show_flap:
            draw.rectangle([flap_left_x, 0, flap_left_x + flap_w_px, total_h_px], fill="white")
            draw.rectangle([flap_right_x, 0, flap_right_x + flap_w_px, total_h_px], fill="white")

        paste_region(cover, "left_cover", (cover_left_x, 0), (cover_w_px, total_h_px))
        paste_region(cover, "right_cover", (cover_right_x, 0), (cover_w_px, total_h_px))
        if spine_w_px > 0:
            paste_region(cover, "spine", (spine_x, 0), (spine_w_px, total_h_px))
        if show_flap:
            paste_region(cover, "left_flap", (flap_left_x, 0), (flap_w_px, total_h_px))
            paste_region(cover, "right_flap", (flap_right_x, 0), (flap_w_px, total_h_px))

        canvas = Image.new("RGB", (canvas_w_px, canvas_h_px), "white")
        x_offset = (canvas_w_px - total_w_px) // 2
        y_offset = (canvas_h_px - total_h_px) // 2
        flattened = cover.convert("RGB")
        _paste_canvas_window(canvas, flattened, (x_offset, y_offset))
        flattened.close()
        pages = [canvas]

        if show_guides:
            x_positions = [x_offset]
            if show_flap:
                x_positions.append(x_offset + flap_w_px)
            x_positions.append(x_offset + flap_w_px + cover_w_px)
            x_positions.append(x_offset + flap_w_px + cover_w_px + spine_w_px)
            if show_flap:
                x_positions.append(x_offset + flap_w_px + cover_w_px + spine_w_px + cover_w_px)
            x_positions.append(x_offset + total_w_px)
            for x in x_positions:
                guide_lines.append((x, 0, x, canvas_h_px))
            guide_lines.append((0, y_offset, canvas_w_px, y_offset))
            guide_lines.append((0, y_offset + total_h_px, canvas_w_px, y_offset + total_h_px))

        if show_crop_marks:
            draw_canvas = ImageDraw.Draw(canvas)
            off = 1
            if not hide_horizontal:
                _draw_dashed(draw_canvas, (x_offset - off, y_offset - off, x_offset + total_w_px + off, y_offset - off), (0, 0, 0))
                _draw_dashed(draw_canvas, (x_offset - off, y_offset + total_h_px + off, x_offset + total_w_px + off, y_offset + total_h_px + off), (0, 0, 0))
            _draw_dashed(draw_canvas, (x_offset - off, y_offset - off, x_offset - off, y_offset + total_h_px + off), (0, 0, 0))
            _draw_dashed(draw_canvas, (x_offset + total_w_px + off, y_offset - off, x_offset + total_w_px + off, y_offset + total_h_px + off), (0, 0, 0))

        info_text = (
            f"画布尺寸：{canvas_w_mm:.1f} × {canvas_h_mm:.1f} mm\n"
            f"封面展开图：{total_w_mm:.1f} × {total_h_mm:.1f} mm\n"
            f"封面宽: {cover_w_mm:.1f} mm\n"
            f"勒口宽: {flap_w_mm:.1f} mm\n"
            f"书脊宽: {spine_w_mm:.1f} mm"
        )

    else:
        left_w_px = (flap_w_px if show_flap else 0) + cover_w_px + spine_w_px
        left_img = Image.new("RGBA", (left_w_px, total_h_px), (255, 255, 255, 0))
        draw_left = ImageDraw.Draw(left_img)
        if show_flap:
            l_flap_x = 0
            l_cover_x = l_flap_x + flap_w_px
            l_spine_x = l_cover_x + cover_w_px
            draw_left.rectangle([l_flap_x, 0, l_flap_x + flap_w_px, total_h_px], fill="white")
        else:
            l_flap_x = 0
            l_cover_x = 0
            l_spine_x = l_cover_x + cover_w_px
        draw_left.rectangle([l_cover_x, 0, l_cover_x + cover_w_px, total_h_px], fill="white")
        draw_left.rectangle(
            [l_spine_x, 0, l_spine_x + spine_w_px, total_h_px],
            fill="white" if paths.get("spine") and os.path.isfile(paths["spine"]) else spine_color,
        )
        paste_region(left_img, "left_cover", (l_cover_x, 0), (cover_w_px, total_h_px))
        if show_flap:
            paste_region(left_img, "left_flap", (l_flap_x, 0), (flap_w_px, total_h_px))
        if spine_w_px > 0:
            paste_region(left_img, "spine", (l_spine_x, 0), (spine_w_px, total_h_px))

        right_w_px = spine_w_px + cover_w_px + (flap_w_px if show_flap else 0)
        right_img = Image.new("RGBA", (right_w_px, total_h_px), (255, 255, 255, 0))
        draw_right = ImageDraw.Draw(right_img)
        r_spine_x = 0
        r_cover_x = r_spine_x + spine_w_px
        r_flap_x = r_cover_x + cover_w_px
        draw_right.rectangle(
            [r_spine_x, 0, r_spine_x + spine_w_px, total_h_px],
            fill="white" if paths.get("spine") and os.path.isfile(paths["spine"]) else spine_color,
        )
        draw_right.rectangle([r_cover_x, 0, r_cover_x + cover_w_px, total_h_px], fill="white")
        if show_flap:
            draw_right.rectangle([r_flap_x, 0, r_flap_x + flap_w_px, total_h_px], fill="white")
        paste_region(right_img, "right_cover", (r_cover_x, 0), (cover_w_px, total_h_px))
        if show_flap:
            paste_region(right_img, "right_flap", (r_flap_x, 0), (flap_w_px, total_h_px))
        if spine_w_px > 0:
            paste_region(right_img, "spine", (r_spine_x, 0), (spine_w_px, total_h_px))

        cover = Image.new("RGBA", (max(left_w_px, right_w_px), total_h_px * 2), (255, 255, 255, 0))
        cover.paste(left_img, (0, 0))
        cover.paste(right_img, ((cover.width - right_w_px) // 2, total_h_px))

        if double_export:
            left_canvas = Image.new("RGB", (canvas_w_px, canvas_h_px), "white")
            lx = (canvas_w_px - left_w_px) // 2
            ly = (canvas_h_px - total_h_px) // 2
            left_flat = left_img.convert("RGB")
            _paste_canvas_window(left_canvas, left_flat, (lx, ly))
            left_flat.close()

            right_canvas = Image.new("RGB", (canvas_w_px, canvas_h_px), "white")
            rx = (canvas_w_px - right_w_px) // 2
            ry = (canvas_h_px - total_h_px) // 2
            right_flat = right_img.convert("RGB")
            _paste_canvas_window(right_canvas, right_flat, (rx, ry))
            right_flat.close()

            # The original draws crop marks on the two export canvases before composing preview.
            if show_crop_marks:
                draw_l = ImageDraw.Draw(left_canvas)
                draw_r = ImageDraw.Draw(right_canvas)
                off = 1
                if not hide_horizontal:
                    _draw_dashed(draw_l, (lx - off, ly - off, lx + left_w_px + off, ly - off), (0, 0, 0))
                    _draw_dashed(draw_l, (lx - off, ly + total_h_px + off, lx + left_w_px + off, ly + total_h_px + off), (0, 0, 0))
                    _draw_dashed(draw_r, (rx - off, ry - off, rx + right_w_px + off, ry - off), (0, 0, 0))
                    _draw_dashed(draw_r, (rx - off, ry + total_h_px + off, rx + right_w_px + off, ry + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_l, (lx - off, ly - off, lx - off, ly + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_l, (lx + left_w_px + off, ly - off, lx + left_w_px + off, ly + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_r, (rx - off, ry - off, rx - off, ry + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_r, (rx + right_w_px + off, ry - off, rx + right_w_px + off, ry + total_h_px + off), (0, 0, 0))

            full_canvas_left = left_canvas
            full_canvas_right = right_canvas
            pages = [left_canvas, right_canvas]
            gap = 20
            canvas = Image.new("RGB", (canvas_w_px, canvas_h_px * 2 + gap), "white")
            _paste_canvas_window(canvas, left_canvas, (0, 0))
            _paste_canvas_window(canvas, right_canvas, (0, canvas_h_px + gap))

            if show_guides:
                def add_guide_for_canvas(offset_x: int, offset_y: int, img_w: int, img_h: int, image_x: int, top_y: int) -> None:
                    if show_flap:
                        guide_lines.append((offset_x + image_x + flap_w_px, offset_y, offset_x + image_x + flap_w_px, offset_y + img_h))
                    guide_lines.append((
                        offset_x + image_x + (flap_w_px if show_flap else 0) + cover_w_px,
                        offset_y,
                        offset_x + image_x + (flap_w_px if show_flap else 0) + cover_w_px,
                        offset_y + img_h,
                    ))
                    guide_lines.append((offset_x, offset_y, offset_x, offset_y + img_h))
                    guide_lines.append((offset_x + img_w, offset_y, offset_x + img_w, offset_y + img_h))
                    guide_lines.append((offset_x, offset_y, offset_x + img_w, offset_y))
                    guide_lines.append((offset_x, offset_y + img_h, offset_x + img_w, offset_y + img_h))

                add_guide_for_canvas(0, 0, canvas_w_px, canvas_h_px, lx, ly)
                add_guide_for_canvas(0, canvas_h_px + gap, canvas_w_px, canvas_h_px, rx, ry)

            one_mm_px = mm_to_px(1)
            info_text = (
                f"双页导出模式\n画布尺寸：{canvas_w_mm:.1f} × {canvas_h_mm:.1f} mm\n"
                f"左图宽 {left_w_px / one_mm_px:.1f} mm，右图宽 {right_w_px / one_mm_px:.1f} mm\n"
                f"高度：{total_h_mm:.1f} mm\n"
                f"封面宽: {cover_w_mm:.1f} mm\n"
                f"勒口宽: {flap_w_mm:.1f} mm\n"
                f"书脊宽: {spine_w_mm:.1f} mm"
            )
        else:
            canvas = Image.new("RGB", (canvas_w_px, canvas_h_px), "white")
            left_offset_x = (canvas_w_px - left_w_px) // 2
            left_offset_y = 0
            right_offset_x = (canvas_w_px - right_w_px) // 2
            right_offset_y = canvas_h_px - total_h_px
            left_flat = left_img.convert("RGB")
            right_flat = right_img.convert("RGB")
            _paste_canvas_window(canvas, left_flat, (left_offset_x, left_offset_y))
            _paste_canvas_window(canvas, right_flat, (right_offset_x, right_offset_y))
            left_flat.close()
            right_flat.close()
            pages = [canvas]

            if show_guides:
                if show_flap:
                    x_l1 = left_offset_x + flap_w_px
                    guide_lines.append((x_l1, 0, x_l1, canvas_h_px))
                x_l2 = left_offset_x + (flap_w_px if show_flap else 0) + cover_w_px
                guide_lines.append((x_l2, 0, x_l2, canvas_h_px))
                guide_lines.append((left_offset_x, 0, left_offset_x, canvas_h_px))
                guide_lines.append((left_offset_x + left_w_px, 0, left_offset_x + left_w_px, canvas_h_px))
                if show_flap:
                    x_r1 = right_offset_x + spine_w_px + cover_w_px
                    guide_lines.append((x_r1, 0, x_r1, canvas_h_px))
                guide_lines.append((right_offset_x, 0, right_offset_x, canvas_h_px))
                guide_lines.append((right_offset_x + right_w_px, 0, right_offset_x + right_w_px, canvas_h_px))
                guide_lines.append((0, 0, canvas_w_px, 0))
                guide_lines.append((0, total_h_px, canvas_w_px, total_h_px))
                guide_lines.append((0, canvas_h_px - total_h_px, canvas_w_px, canvas_h_px - total_h_px))
                guide_lines.append((0, canvas_h_px, canvas_w_px, canvas_h_px))

            if show_crop_marks:
                draw_canvas = ImageDraw.Draw(canvas)
                off = 1
                if not hide_horizontal:
                    _draw_dashed(draw_canvas, (left_offset_x - off, left_offset_y - off, left_offset_x + left_w_px + off, left_offset_y - off), (0, 0, 0))
                    _draw_dashed(draw_canvas, (left_offset_x - off, left_offset_y + total_h_px + off, left_offset_x + left_w_px + off, left_offset_y + total_h_px + off), (0, 0, 0))
                    _draw_dashed(draw_canvas, (right_offset_x - off, right_offset_y - off, right_offset_x + right_w_px + off, right_offset_y - off), (0, 0, 0))
                    _draw_dashed(draw_canvas, (right_offset_x - off, right_offset_y + total_h_px + off, right_offset_x + right_w_px + off, right_offset_y + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_canvas, (left_offset_x - off, left_offset_y - off, left_offset_x - off, left_offset_y + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_canvas, (left_offset_x + left_w_px + off, left_offset_y - off, left_offset_x + left_w_px + off, left_offset_y + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_canvas, (right_offset_x - off, right_offset_y - off, right_offset_x - off, right_offset_y + total_h_px + off), (0, 0, 0))
                _draw_dashed(draw_canvas, (right_offset_x + right_w_px + off, right_offset_y - off, right_offset_x + right_w_px + off, right_offset_y + total_h_px + off), (0, 0, 0))

            one_mm_px = mm_to_px(1)
            info_text = (
                f"画布尺寸：{canvas_w_mm:.1f} × {canvas_h_mm:.1f} mm\n"
                f"拼贴模式：左图宽 {left_w_px / one_mm_px:.1f} mm，右图宽 {right_w_px / one_mm_px:.1f} mm\n"
                f"高度：{total_h_mm:.1f} mm\n"
                f"封面宽: {cover_w_mm:.1f} mm\n"
                f"勒口宽: {flap_w_mm:.1f} mm\n"
                f"书脊宽: {spine_w_mm:.1f} mm"
            )

        left_img.close()
        right_img.close()

    _check_cancel(cancel_event)
    progress(3, 4, "生成预览" if preview_dpi is not None else "整理导出画布")
    preview_image: Optional[Image.Image] = None
    if preview_dpi is not None:
        preview_image = canvas.copy()

    progress(4, 4, "封面生成完成")
    return {
        "preview_image": preview_image,
        "canvas": canvas,
        "pages": pages,
        "cover": cover,
        "sizes": sizes,
        "guide_lines": guide_lines,
        "info_text": info_text,
        "full_canvas_left": full_canvas_left,
        "full_canvas_right": full_canvas_right,
    }
