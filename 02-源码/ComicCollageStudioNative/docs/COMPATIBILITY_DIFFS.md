# COMPATIBILITY DIFFS

Every place where the native implementation deliberately differs from, or
deliberately preserves an oddity of, Comic Collage Studio 1.0.0.

Two categories:

* **KEEP** — the legacy behaviour looks like a bug but is reproduced on purpose,
  because users' existing output depends on it and the docs require page order,
  naming and mapping to be compatible.
* **CHANGE** — a reliability gap the development docs explicitly require fixing
  (directory inference, "failure reported as success", clearing the output
  directory, permanent deletion of source data, ...).

Anything here is backed by an executed test or by a measured output, not by
reading the code alone. Evidence column says which.

Last updated: 2026-11-17

---

## 1. Page order and imposition

### KEEP-1 · Portrait saddle stitch silently drops and duplicates pages

`_reorder_for_vertical_saddle` computes a *second* saddle sequence over
`len(work_list)` — the already reordered list — rather than over the page count.
It then looks pages up in a `{page: path}` dict. Consequences, all reproduced:

* page numbers not present in the first pass are silently dropped, so a book can
  lose pages;
* page numbers that repeat emit the same slot twice, so a book can print the same
  image on two canvases.

Golden example, `portrait|骑马钉|正常顺序|sheets=3|fill=1|pages=1`:

```
canvas 0: [None, page001, None, None]   pageNums [6, 1, 2, 5]
canvas 1: [None, None, None, None]      pageNums [4, 3, 4, 3]
```

A 1-page book therefore produces 2 canvases (8 slots), and page Nums 4 and 3 each
appear twice. **This is reproduced.** A "fixed" version would produce different
output for every portrait saddle-stitch book already printed.

Evidence: `ccs_test_imposition` matches all 630 produced-canvas golden cases
including every portrait saddle-stitch combination.

**Recommended follow-up (not done, needs a user decision):** surface a warning in
the UI when this branch is selected, since "your book may lose pages" is a real
consequence. The warning is not added yet because it changes the recipe contract
and needs to be agreed with the user first.

### KEEP-2 · Chapter marker is an unbounded substring test

The chapter rule is `"_01" in os.path.basename(item)` — a plain substring match,
not a suffix, not a word boundary, and not case-folded. So `cover_012.png`,
`a_010.png` and `x_01_backup.png` all count as chapter starts and get a blank page
inserted in front when they would land on an odd page.

Evidence: `chapter marker is a substring test on the base name, as in legacy` in
`ccs_test_imposition`.

### KEEP-3 · Page numbers are positional over the padded work list

`build_page_entries` assigns `page_nums` with `k + 1` over the *padded* list, so:

* a blank inserted by chapter padding shifts every following page number by one;
* a blank added to fill a canvas still receives a number (its position);
* only the batch pipeline's extra padding uses the literal `0`
  (`work_list.extend([(None, 0)] * need)`).

The renderer draws a page number only when the slot holds a real asset, so a blank
never *prints* its number — but `serial_number.json` does record it.

Evidence: golden corpus, all 630 cases; the `pages=1` landscape case records
`pageNums [1, 2]` for an image followed by a padded blank.

### KEEP-4 · `serial_number.json` follows slot order, not visual left/right

`serial_number_data` iterates `entry.items` in stored order and labels them
`a`, `b`, `c`, `d`. For a right-to-left (japanese) book the stored order is already
swapped by the planner, so `a` is the right-hand image. The mapping is built from
the entry item order, not from a reading-direction-aware position.

Evidence: implementation in `native/core/src/imposition.cpp` matches the legacy
`serial_number_data` line for line; covered by the golden page-order comparison
(which compares item order) plus `SerialMapping::to_json` shape tests.

### KEEP-5 · Duplicate input paths collapse in the serial map

The legacy code builds `{os.path.normpath(path): index}` — later duplicates win.
A book whose input list contains the same file twice therefore records only the
last index for both slots. Reproduced; the map is built with the same
"last write wins" rule.

**Recommended follow-up (not done):** reject duplicate inputs explicitly. Doing so
changes what the program accepts, so it needs a user decision; it is recorded here
rather than silently implemented.

---

## 2. Sizes, DPI and rounding

### KEEP-6 · Collage canvas ignores the DPI setting

The legacy program always uses the fixed 300-DPI paper table
(`round(mm * 300 / 25.4)`) and writes the selected DPI into the PNG metadata only.
Selecting 600 DPI does **not** double the pixel size. The native core encodes this
by giving `collage_canvas_px` no DPI parameter at all, so the mistake is
unrepresentable rather than merely avoided.

Contrast with covers, which *do* scale: `cover_canvas_px` takes the DPI and
reproduces the real pixel growth (A4 300 DPI = 3508×2480, 600 DPI = 7016×4962).

Evidence: `collage canvas cannot scale with the DPI setting` and
`cover canvas scales with DPI, unlike the collage canvas` in `ccs_test_paper`.

### KEEP-7 · Python numeric semantics, including negative floor division

Reproduced exactly: ties-to-even `round()`, truncating `int()`, flooring `//`,
and `%` taking the divisor's sign. This matters in practice: the cover canvas
centres a wider unfold image inside a smaller canvas, so
`(canvas_w - total_w) // 2` is negative and floor division gives `-747` where C++
truncation gives `-746`. That single pixel moves the crop window and every guide
line.

Evidence: `ccs_test_py_numeric`.

### KEEP-8 · Natural sort uses full Unicode case folding

`str.casefold()` folds `ß→ss`, `ﬁ→fi`, `ẞ→ss`, `Ω(Ohm)→ω` — it is not `lower()`.
Digit runs match all 76 Unicode `Nd` runs, not just ASCII, and compare as
unbounded integers (Python's `int()` has no width limit; the native side compares
significant-digit-count then digits).

Measured: `re.match(r"\d", c)` and `c.isdecimal()` agree on all 1,114,112 code
points; `c.isdigit()` is a 128-code-point superset that never forms a numeric run.

Evidence: `ccs_test_natural_sort`; tables generated by
`tools/gen_unicode_tables.py` (76 runs, 1,557 fold entries, Unicode 16.0.0).

### KEEP-9 · A disabled flap is 0 px, not 1 px

`render_cover` computes `flap_w_px = mm_to_px(flap_w_mm) if show_flap else 0`. Without
that guard `mm_to_px`'s `max(1, ...)` would make a 0 mm flap 1 px wide and shift the
whole unfold by one pixel. Reproduced.

Evidence: `cover pixels keep a disabled flap at zero, not at a rounded sliver`.

---

## 3. Saddle-stitch page-count failure

### KEEP-10 · Odd page counts fail loudly rather than being auto-fixed

With `fill_blank` off and no batch compatibility, a page count that is not a
multiple of `sheets_per_group * 2` raises. The native version returns
`INVALID_ARGUMENT` with the legacy wording preserved:

> 横版骑马钉总页数需为 8 的倍数，当前共 5 页，请勾选"自动补白"或调整页数。

All 234 error cases in the golden corpus reproduce this code and message shape.

Evidence: `ported imposition matches the legacy engine on all golden cases`
asserts `error_matched == error_expected` (234/234).

---

## 4. Library capability differences

### CHANGE-1 · PDFium build has V8 and XFA disabled

The pinned PDFium build (bblanchon `chromium/8165`) ships with:

```
pdf_enable_v8 = false
pdf_enable_xfa = false
```

Therefore **PDF JavaScript actions do not execute and XFA forms are not
supported.** Consequences that must be disclosed:

* a PDF whose page content is generated by JavaScript (rare, but real for some
  form-driven generators) will render blank or partial;
* XFA form PDFs will not render their form layout.

This is a genuine capability reduction versus PyMuPDF in the legacy program, not a
bug. It must appear in the capability report and the user documentation.

Evidence: `third_party/pdfium/args.gn`, recorded with the dependency's SHA256 in
`third_party/manifest.json`.

**Status: capability recorded AND the render path is implemented.** The PDF
JavaScript/XFA restriction is disclosed in `app.initialize`'s capability report
and as a badge in the UI. Everything else about PDF rendering (page order, page
count, physical size, image-to-PDF, PDF-to-PNG) is measured — see the evidence
table below.

## Image equivalence — measured, not deferred

This section previously read "No image has been decoded, rendered or encoded by
the native side yet", which was true at M1 and has been false for many
milestones. The measurements now exist and each names its report:

| 项目 | 状态 | 证据 |
| --- | --- | --- |
| Pillow vs Direct2D resampling equivalence | measured | `VISUAL_DIFF.md` — 24 pages, 7 layout combinations |
| Human visual check of page order | done | `VISUAL_REVIEW.md` — 3 ordering-sensitive cases inspected page by page |
| Equivalence on comic-like content (linework, hatching, screentone) | measured, with a convergence test | `COMIC_CONTENT_DIFF.md` — outliers fall to 0 as the comparison coarsens, proving the residual is interpolation rather than spatial error |
| DirectWrite text metrics vs Pillow `textbbox` | measured | `VISUAL_DIFF.md` — the residual is exactly the glyph-edge pixels; mean absolute error 0.04 while max channel error is 255 |
| PNG/JPEG/BMP/WebP/TIFF decoder output | measured per format | `ccs_test_format_matrix` — 15 cases against committed fixtures with SHA-256 records |
| GIF first-frame semantics | measured | same suite — a 2-frame fixture where the wrong frame is unmistakable |
| PDF page image equivalence | measured | `ccs_test_format_matrix` (render), `BENCHMARK.md` (per-page memory and timing) |

### What is still not established

* **No publisher-supplied page has been measured.** The comic-like fixtures are
  synthetic (generated in-process, no third-party page copied), so colour
  screentone, gradients and spot colours are uncovered, and print appearance is
  not assessed.
* **No absolute pixel threshold is claimed for real pages.** 05 §3 requires a
  threshold with a stated reason; the threshold in `COMIC_CONTENT_DIFF.md`
  applies to the synthetic set it was measured on, and widening it to real pages
  without measuring them would be inventing a guarantee.
* **PDF is compared structurally, not byte-wise.** 05 §3 explicitly excludes
  comparing compressed bytes; page count, order, physical size and rendered
  appearance are what is checked.
