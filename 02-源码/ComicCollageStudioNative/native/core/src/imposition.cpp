#include "ccs/core/imposition.h"

#include <algorithm>
#include <map>
#include <cstdio>
#include <numeric>
#include <limits>
#include <ranges>
#include <string>

namespace ccs::core {
namespace {

LogicalPage blank_page(BlankReason reason) {
  LogicalPage page;
  page.blank_reason = reason;
  return page;
}

void audit_sources(ImpositionResult& result, std::size_t count) {
  std::vector<std::int32_t> occurrences(count, 0);
  for (const CanvasEntry& canvas : result.canvases) {
    for (const LogicalPage& page : canvas.pages) {
      if (page.options.source_index > 0) {
        ++occurrences.at(static_cast<std::size_t>(page.options.source_index - 1));
      }
    }
  }
  for (std::size_t i = 0; i < count; ++i) {
    const auto source_index = static_cast<std::int32_t>(i + 1);
    if (occurrences[i] == 0) {
      result.missing_sources.push_back(source_index);
    } else if (occurrences[i] > 1) {
      result.duplicate_sources.push_back(source_index);
    }
  }
}

constexpr std::int32_t kChapterMarkerSequence = 2;  // page numbers are 1-based, chapter starts land on even pages

[[nodiscard]] bool has_chapter_marker(const std::string& asset_id) {
  // Legacy test: "_01" in os.path.basename(item).  It is a plain substring test on
  // the base name, not a suffix or extension test, so "page_012.png" matches too.
  // Reproduced verbatim (see COMPATIBILITY_DIFFS.md) rather than "fixed".
  const std::string::size_type slash = asset_id.find_last_of("/\\");
  const std::string base =
      slash == std::string::npos ? asset_id : asset_id.substr(slash + 1);
  return base.find("_01") != std::string::npos;
}

// The legacy _adjust_chapter_pages: a chapter start (a name containing "_01")
// must land on an even logical page, so a blank is inserted in front when it would
// otherwise fall on an odd one.  The blank counts toward the running length, which
// is why the rule is evaluated page by page rather than up front.
//
// Page numbers are the 1-based position in the *adjusted* list, not the original
// input index: build_page_entries does
//     work_list = [(adjusted_paths[k], k + 1) for k in range(len(adjusted_paths))]
// so a chapter blank shifts every following page number by one.  serial_number.json
// records these shifted numbers, which is why they must be reproduced rather than
// "fixed" to the input index.
std::vector<LogicalPage> adjust_chapter_pages(const std::vector<std::string>& asset_ids) {
  std::vector<LogicalPage> adjusted;
  adjusted.reserve(asset_ids.size() + asset_ids.size() / 4 + 1);
  for (std::size_t index = 0; index < asset_ids.size(); ++index) {
    const std::string& asset_id = asset_ids[index];
    const auto current_page = static_cast<std::int32_t>(adjusted.size()) + 1;
    const bool is_chapter_start = has_chapter_marker(asset_id);
    if (is_chapter_start && current_page % kChapterMarkerSequence == 1) {
      adjusted.push_back(blank_page(BlankReason::kChapter));
    }
    LogicalPage page{asset_id, 0};
    page.options.source_index = static_cast<std::int32_t>(index + 1);
    page.options.chapter_start = is_chapter_start;
    adjusted.push_back(std::move(page));
  }
  return adjusted;
}

// Assign 1-based page numbers by position, matching the legacy list comprehension.
// Called once after chapter padding and again after any blank padding, because the
// legacy code recomputes `k + 1` from the padded list.
void assign_positional_page_numbers(std::vector<LogicalPage>& pages) {
  for (std::size_t index = 0; index < pages.size(); ++index) {
    pages[index].page_number = static_cast<std::int32_t>(index) + 1;
  }
}

// Legacy _saddle_stitch_order: walk inward from both ends of each group, emitting
// right, left, left+1, right-1 and stepping in by two.  For 8 pages in a
// 4-sheet group this yields 8,1,2,7,6,3,4,5.
std::vector<std::int32_t> saddle_stitch_sequence(std::int32_t total_pages,
                                                std::int32_t sheets_per_group) {
  std::vector<std::int32_t> result;
  if (sheets_per_group < 2) {
    return result;
  }
  const std::int32_t group_pages = sheets_per_group * 2;
  for (std::int32_t start = 1; start <= total_pages; start += group_pages) {
    const std::int32_t end = start + group_pages - 1;
    std::int32_t left = start;
    std::int32_t right = end;
    while (left < right) {
      result.push_back(right);
      result.push_back(left);
      result.push_back(left + 1);
      result.push_back(right - 1);
      left += 2;
      right -= 2;
    }
  }
  return result;
}

// Legacy _generate_vertical_normal_order: pad to a multiple of 8, then re-index in
// four quarter segments.  Odd canvases take (j, y/4+j, y/2+j, 3y/4+j); even
// canvases swap the first two and the last two segments.
using SlotWithPage = LogicalPage;

std::vector<SlotWithPage> vertical_normal_order(const std::vector<LogicalPage>& pages_in,
                                               std::int32_t sheets_per_group,
                                               std::vector<PlanWarning>& warnings) {
  std::vector<LogicalPage> pages = pages_in;
  const auto total = static_cast<std::int32_t>(pages.size());
  std::vector<SlotWithPage> result;
  if (total == 0) {
    return result;
  }

  const std::int32_t remainder = total % 8;
  std::int32_t padded_total = total;
  if (remainder != 0) {
    const std::int32_t need = 8 - remainder;
    pages.insert(pages.end(), static_cast<std::size_t>(need), blank_page(BlankReason::kCanvas));
    padded_total = total + need;
    warnings.push_back(PlanWarning{
        "VERTICAL_ORDER_PADDED",
        "竖版单页装订需补齐到 8 的倍数，已自动补 " + std::to_string(need) + " 个空白页。",
        "原始页数=" + std::to_string(total) + "; 补齐后=" + std::to_string(padded_total)});
  }

  // Page numbers are the 1-based position in this padded list, matching the
  // legacy `a = j` style indexing into file_list.
  assign_positional_page_numbers(pages);

  // The `t` factor below is computed by the legacy code and then never used for
  // ordering, only for a discarded `_x`.  It is kept out of the implementation so
  // the dead variable does not look like a live rule.
  (void)sheets_per_group;

  const std::int32_t quarter = padded_total / 4;
  const std::int32_t half = padded_total / 2;
  const std::int32_t three_quarters = quarter * 3;
  const std::int32_t canvas_count = padded_total / 4;

  auto push_page = [&](std::int32_t one_based_page) {
    // The legacy code indexes directly and would raise IndexError past the end;
    // guard so a malformed configuration cannot read out of bounds.
    if (one_based_page < 1 || one_based_page > static_cast<std::int32_t>(pages.size())) {
      result.push_back(SlotWithPage{});
      return;
    }
    const LogicalPage& page = pages[static_cast<std::size_t>(one_based_page) - 1];
    result.push_back(page);
  };

  for (std::int32_t j = 1; j <= canvas_count; ++j) {
    std::int32_t a = 0;
    std::int32_t b = 0;
    std::int32_t c = 0;
    std::int32_t d = 0;
    if (j % 2 != 0) {
      a = j;
      b = quarter + j;
      c = half + j;
      d = three_quarters + j;
    } else {
      a = quarter + j;
      b = j;
      c = three_quarters + j;
      d = half + j;
    }
    push_page(a);
    push_page(b);
    push_page(c);
    push_page(d);
  }
  return result;
}

}  // namespace

std::vector<LogicalPage> apply_chapter_padding(const std::vector<std::string>& asset_ids) {
  return adjust_chapter_pages(asset_ids);
}

std::vector<std::int32_t> saddle_stitch_order(std::int32_t total_pages,
                                             std::int32_t sheets_per_group) {
  return saddle_stitch_sequence(total_pages, sheets_per_group);
}

std::vector<std::int32_t> single_page_canvas_order(std::int32_t canvas_count) {
  std::vector<std::int32_t> order;
  order.reserve(static_cast<std::size_t>(std::max(0, canvas_count)));
  for (std::int32_t index = 1; index <= canvas_count; ++index) {
    if (index % 2 == 0) {
      order.push_back(index);
    }
  }
  for (std::int32_t index = canvas_count; index >= 1; --index) {
    if (index % 2 != 0) {
      order.push_back(index);
    }
  }
  return order;
}

static Result<ImpositionResult> build_legacy_imposition(const std::vector<std::string>& asset_ids,
                                         const CollageRecipe& recipe_in,
                                         ImpositionOptions options) {
  ImpositionResult result;
  if (asset_ids.empty()) {
    return result;
  }

  const CollageRecipe recipe = normalise(recipe_in);
  const std::int32_t step = pages_per_canvas(recipe.orientation);

  // Step 1: chapter padding.
  std::vector<LogicalPage> work = adjust_chapter_pages(asset_ids);
  assign_positional_page_numbers(work);
  std::vector<SlotWithPage> slots;

  if (recipe.base_mode == BaseMode::kSaddleStitch) {
    // Step 3: saddle stitch.  The legacy code needs a multiple of the group size;
    // with fill_blank it pads, without it raises.  Batch mode always pads and
    // falls back to natural order on any failure instead of raising.
    const std::int32_t sheets = std::max<std::int32_t>(2, recipe.sheets_per_group);
    const std::int32_t group_pages = sheets * 2;
    const auto total_before = static_cast<std::int32_t>(work.size());
    const std::int32_t remainder = total_before % group_pages;

    bool saddle_usable = true;
    if (remainder != 0) {
      if (!recipe.fill_blank && !options.batch_compatible) {
        // Reproduce the legacy message so the UI does not invent different wording
        // for the same failure.
        const char* orientation_text =
            recipe.orientation == Orientation::kLandscape ? "横版" : "竖版";
        return Error::make(ErrorCode::kInvalidArgument,
                           std::string(orientation_text) + "骑马钉总页数需为 " +
                               std::to_string(group_pages) + " 的倍数，当前共 " +
                               std::to_string(total_before) + " 页，请勾选“自动补白”或调整页数。",
                           "pages=" + std::to_string(total_before) +
                               "; group_pages=" + std::to_string(group_pages));
      }
      if (!recipe.fill_blank && options.batch_compatible) {
        // Batch mode degrades rather than failing the whole book.
        saddle_usable = false;
        result.fell_back_to_natural = true;
        result.warnings.push_back(PlanWarning{
            "SADDLE_FELL_BACK_TO_NATURAL",
            "骑马钉总页数不是 " + std::to_string(group_pages) + " 的倍数，已回退自然顺序。",
            "pages=" + std::to_string(total_before)});
      } else {
        const std::int32_t need = group_pages - remainder;
        work.insert(work.end(), static_cast<std::size_t>(need), blank_page(BlankReason::kSignature));
        // The legacy code re-derives page numbers from the padded list, so a blank
        // added here still carries the position it now occupies.
        assign_positional_page_numbers(work);
        result.warnings.push_back(PlanWarning{
            "SADDLE_STITCH_PADDED",
            "已自动补 " + std::to_string(need) + " 个空白页以满足骑马钉分组。",
            "pages=" + std::to_string(total_before) + "; group_pages=" +
                std::to_string(group_pages)});
      }
    }

    if (saddle_usable) {
      const auto total_after = static_cast<std::int32_t>(work.size());
      const std::vector<std::int32_t> sequence = saddle_stitch_sequence(total_after, sheets);
      slots.reserve(sequence.size());
      for (const std::int32_t page_number : sequence) {
        if (page_number < 1 || page_number > total_after) {
          return Error::make(ErrorCode::kInternalError, "骑马钉页码超出范围。",
                             "page=" + std::to_string(page_number) +
                                 "; total=" + std::to_string(total_after));
        }
        const LogicalPage& page = work[static_cast<std::size_t>(page_number) - 1];
        slots.push_back(page);
      }
      // Step 4: portrait saddle stitch runs a second pass
      // (``_reorder_for_vertical_saddle``) that interleaves the two halves of a new
      // saddle sequence into four-up canvases.
      //
      // Two quirks of the original are reproduced deliberately, because the golden
      // corpus contains them:
      //   * the second sequence is computed over ``len(work_list)`` (the *already
      //     reordered* list) rather than the page count, so it can be longer;
      //   * pages from that sequence are looked up in a ``{page: path}`` dict, so
      //     any page number not present in the first pass is silently dropped and
      //     repeated page numbers emit the same slot again.
      // "Fixing" either one changes which images land on which canvas.
      if (recipe.orientation == Orientation::kPortrait) {
        std::vector<SlotWithPage> reordered;
        const auto slot_count = static_cast<std::int32_t>(slots.size());
        const std::vector<std::int32_t> sequence2 = saddle_stitch_sequence(slot_count, sheets);

        // {page -> slot}, keyed by page number, later entries winning like a dict.
        std::map<std::int32_t, SlotWithPage> page_to_slot;
        for (std::size_t index = 0; index < slots.size(); ++index) {
          const std::int32_t page = sequence[static_cast<std::int32_t>(index)];
          page_to_slot[page] = slots[index];
        }

        const std::size_t half = sequence2.size() / 2;
        std::vector<std::int32_t> new_sequence;
        for (std::size_t i = 0; i + 1 < half; i += 2) {
          const std::size_t j = half + i;
          if (j + 1 >= sequence2.size()) {
            break;
          }
          new_sequence.push_back(sequence2[i]);
          new_sequence.push_back(sequence2[i + 1]);
          new_sequence.push_back(sequence2[j]);
          new_sequence.push_back(sequence2[j + 1]);
        }
        for (const std::int32_t page : new_sequence) {
          const auto found = page_to_slot.find(page);
          if (found != page_to_slot.end()) {
            reordered.push_back(found->second);
          }
        }
        slots = std::move(reordered);
      }
    } else {
      // Saddle stitch fell back to natural order; pad to whole canvases.
      const std::int32_t step_local = step;
      if (static_cast<std::int32_t>(work.size()) % step_local != 0) {
        work.insert(work.end(),
                    static_cast<std::size_t>(step_local - static_cast<std::int32_t>(work.size()) % step_local),
                    blank_page(BlankReason::kCanvas));
        assign_positional_page_numbers(work);
      }
      for (const LogicalPage& page : work) {
        slots.push_back(page);
      }
    }
  } else if (recipe.base_mode == BaseMode::kVerticalSingle) {
    if (recipe.orientation == Orientation::kLandscape) {
      // The legacy program treats this combination exactly like natural landscape.
      if (static_cast<std::int32_t>(work.size()) % step != 0) {
        work.push_back(blank_page(BlankReason::kCanvas));
        assign_positional_page_numbers(work);
      }
      for (const LogicalPage& page : work) {
        slots.push_back(page);
      }
    } else {
      const std::int32_t sheets = options.batch_compatible
                                      ? 4
                                      : std::max<std::int32_t>(2, recipe.sheets_per_group);
      slots = vertical_normal_order(work, sheets, result.warnings);
    }
  } else {
    // Step 2: natural order, padded to a whole canvas.
    if (static_cast<std::int32_t>(work.size()) % step != 0) {
      const std::int32_t need = step - static_cast<std::int32_t>(work.size()) % step;
      work.insert(work.end(), static_cast<std::size_t>(need), blank_page(BlankReason::kCanvas));
      assign_positional_page_numbers(work);
    }
    for (const LogicalPage& page : work) {
      slots.push_back(page);
    }
  }

  result.logical_page_count = static_cast<std::int32_t>(slots.size());
  result.reading_pages = work;
  if (recipe.base_mode == BaseMode::kVerticalSingle && recipe.orientation == Orientation::kPortrait) {
    const auto index = (work.size() + 7) / 8 * 8;
    result.reading_pages.resize(index, blank_page(BlankReason::kCanvas));
    assign_positional_page_numbers(result.reading_pages);
  }

  // Step 6: double-sided printing reverses the whole logical work list and then
  // regroups.  It is NOT a reversal of the finished canvases -- the two differ as
  // soon as there is more than one canvas.
  if (recipe.print_order == PrintOrder::kDoublePage) {
    std::reverse(slots.begin(), slots.end());
  }

  // Batch compatibility pads the work list to a whole canvas at this point, after
  // any reordering.  The legacy code does this only in batch mode.
  if (options.batch_compatible && !slots.empty() && slots.size() % static_cast<std::size_t>(step) != 0) {
    const std::size_t need = static_cast<std::size_t>(step) - slots.size() % static_cast<std::size_t>(step);
    slots.insert(slots.end(), need, blank_page(BlankReason::kLegacyBatch));  // literal page number 0, as in the legacy batch padding
    result.warnings.push_back(PlanWarning{
        "BATCH_GROUP_PADDED",
        "批次模式补齐 " + std::to_string(need) + " 个空白页以确保分组完整。",
        "step=" + std::to_string(step)});
  }

  // Group into canvases.
  std::vector<CanvasEntry> canvases;
  for (std::size_t i = 0; i + static_cast<std::size_t>(step) <= slots.size(); i += static_cast<std::size_t>(step)) {
    CanvasEntry entry;
    entry.pages.reserve(static_cast<std::size_t>(step));
    for (std::int32_t k = 0; k < step; ++k) {
      const SlotWithPage& slot = slots[i + static_cast<std::size_t>(k)];
      entry.pages.push_back(slot);
    }
    canvases.push_back(std::move(entry));
  }

  // Step 7: single-page printing reorders the canvases themselves: evens ascending,
  // then odds descending.
  if (recipe.print_order == PrintOrder::kSinglePage) {
    const std::vector<std::int32_t> order =
        single_page_canvas_order(static_cast<std::int32_t>(canvases.size()));
    std::vector<CanvasEntry> reordered;
    reordered.reserve(canvases.size());
    for (const std::int32_t one_based : order) {
      const std::size_t index = static_cast<std::size_t>(one_based - 1);
      if (index < canvases.size()) {
        reordered.push_back(canvases[index]);
      }
    }
    canvases = std::move(reordered);
  }

  result.canvases = std::move(canvases);
  audit_sources(result, asset_ids.size());
  if (!result.duplicate_sources.empty() || !result.missing_sources.empty()) {
    result.warnings.push_back(PlanWarning{
        "LEGACY_PAGE_AUDIT_FAILED",
        "旧版兼容排页存在重页或漏页，请检查明细后再打印。",
        "duplicates=" + std::to_string(result.duplicate_sources.size()) +
            "; missing=" + std::to_string(result.missing_sources.size())});
  }
  return result;
}

const char* blank_reason_name(BlankReason value) noexcept {
  switch (value) {
    case BlankReason::kChapter: return "chapter";
    case BlankReason::kSignature: return "signature";
    case BlankReason::kCanvas: return "canvas";
    case BlankReason::kLegacyBatch: return "legacy_batch";
    case BlankReason::kNone: return "";
  }
  return "";
}

const char* sheet_side_name(SheetSide value) noexcept {
  switch (value) {
    case SheetSide::kFront: return "front";
    case SheetSide::kBack: return "back";
    case SheetSide::kUnspecified: return "";
  }
  return "";
}

std::int32_t visual_slot(std::int32_t logical_index, ReadingMode direction) noexcept {
  return direction == ReadingMode::kJapanese ? logical_index ^ 1 : logical_index;
}

namespace {

Result<std::vector<LogicalPage>> corrected_reading_pages(const std::vector<std::string>& assets,
                                                        const ImpositionOptions& options) {
  std::vector<PageOptions> metadata(assets.size());
  for (const PageOptions& option : options.page_options) {
    if (option.source_index <= 0 || static_cast<std::size_t>(option.source_index) > assets.size()) {
      return Error::make(ErrorCode::kInvalidArgument, "逐页标记超出原稿序列。",
                         "sourceIndex=" + std::to_string(option.source_index));
    }
    PageOptions& target = metadata[static_cast<std::size_t>(option.source_index) - 1];
    if (target.source_index != 0) {
      return Error::make(ErrorCode::kInvalidArgument, "同一原稿实例有重复的逐页标记。",
                         "sourceIndex=" + std::to_string(option.source_index));
    }
    target = option;
  }

  std::vector<LogicalPage> result;
  result.reserve(assets.size());
  for (std::size_t i = 0; i < assets.size(); ++i) {
    PageOptions& option = metadata[i];
    const auto source_index = static_cast<std::int32_t>(i + 1);
    option.source_index = source_index;
    // Page 1 stands alone. An even page is the first page of an inside spread:
    // left in a left-to-right book and right in a right-to-left book.
    if (option.chapter_start && result.size() % 2 == 0) {
      result.push_back(blank_page(BlankReason::kChapter));
    }

    LogicalPage page{assets[i], 0};
    page.options = option;
    if (!page.options.fit.has_value()) {
      page.options.fit = option.split_part == SplitPart::kNone ? PageFit::kFill : PageFit::kGutter;
    }
    result.push_back(std::move(page));
  }
  return result;
}

CanvasEntry print_side(std::int32_t signature, std::int32_t number,
                       std::int32_t in_signature, SheetSide side) {
  CanvasEntry result;
  result.signature_number = signature;
  result.sheet_number = number;
  result.sheet_in_signature = in_signature;
  result.side = side;
  return result;
}

void add_saddle_sheets(ImpositionResult& result, std::size_t group_pages, std::size_t slots) {
  auto& pages = result.reading_pages;
  const std::size_t leaves_per_sheet = slots / 2;
  for (std::size_t start = 0; start < pages.size(); start += group_pages) {
    ++result.signature_count;
    const std::size_t end = start + group_pages - 1;
    std::int32_t sheet_in_signature = 0;
    for (std::size_t leaf = 0; leaf < group_pages / 4; leaf += leaves_per_sheet) {
      ++result.sheet_count;
      ++sheet_in_signature;
      CanvasEntry front = print_side(result.signature_count, result.sheet_count,
                                     sheet_in_signature, SheetSide::kFront);
      CanvasEntry back = print_side(result.signature_count, result.sheet_count,
                                    sheet_in_signature, SheetSide::kBack);
      for (std::size_t row = 0; row < leaves_per_sheet; ++row) {
        const std::size_t inward = 2 * (leaf + row);
        front.pages.push_back(pages[end - inward]);
        front.pages.push_back(pages[start + inward]);
        back.pages.push_back(pages[start + inward + 1]);
        back.pages.push_back(pages[end - inward - 1]);
      }
      result.canvases.push_back(std::move(front));
      result.canvases.push_back(std::move(back));
    }
  }
}

void add_cut_stack_sheets(ImpositionResult& result) {
  const auto& pages = result.reading_pages;
  const std::size_t stack_pages = pages.size() / 4;
  for (std::size_t offset = 0; offset < stack_pages; offset += 2) {
    ++result.sheet_count;
    CanvasEntry front = print_side(0, result.sheet_count, 0, SheetSide::kFront);
    CanvasEntry back = print_side(0, result.sheet_count, 0, SheetSide::kBack);
    for (std::size_t slot = 0; slot < 4; ++slot) {
      front.pages.push_back(pages[slot * stack_pages + offset]);
      back.pages.push_back(pages[(slot ^ 1) * stack_pages + offset + 1]);
    }
    result.canvases.push_back(std::move(front));
    result.canvases.push_back(std::move(back));
  }
}

void add_natural_sheets(ImpositionResult& result, std::size_t slots, bool duplex) {
  const auto& pages = result.reading_pages;
  for (std::size_t start = 0; start < pages.size(); start += slots) {
    const bool back = duplex && (start / slots) % 2 != 0;
    if (!back) {
      ++result.sheet_count;
    }
    CanvasEntry canvas = print_side(0, result.sheet_count, 0, back ? SheetSide::kBack
                                                                  : SheetSide::kFront);
    const auto begin = pages.begin() + static_cast<std::ptrdiff_t>(start);
    canvas.pages.assign(begin, begin + static_cast<std::ptrdiff_t>(slots));
    result.canvases.push_back(std::move(canvas));
  }
}

bool validate_book_positions(const ImpositionResult& result) {
  std::vector<bool> seen(result.reading_pages.size(), false);
  for (const CanvasEntry& canvas : result.canvases) {
    for (const LogicalPage& page : canvas.pages) {
      const auto number = static_cast<std::size_t>(page.page_number);
      if (number == 0 || number > seen.size() || seen[number - 1] ||
          page != result.reading_pages[number - 1]) {
        return false;
      }
      seen[number - 1] = true;
    }
  }
  return std::ranges::all_of(seen, [](bool value) { return value; });
}

Result<ImpositionResult> build_corrected_imposition(const std::vector<std::string>& assets,
                                                     const CollageRecipe& recipe,
                                                     const ImpositionOptions& options) {
  ImpositionResult result;
  result.version = ImpositionVersion::kCorrected;
  const auto slots = static_cast<std::size_t>(pages_per_canvas(recipe.orientation));
  const bool saddle = recipe.base_mode == BaseMode::kSaddleStitch;
  const bool cut_stack = recipe.base_mode == BaseMode::kVerticalSingle &&
                         recipe.orientation == Orientation::kPortrait;
  const bool duplex = saddle || cut_stack || recipe.print_order != PrintOrder::kNormal;
  const std::size_t group_pages = saddle ? slots * 2 * recipe.sheets_per_group
                                         : slots * (duplex ? 2 : 1);
  auto reading = corrected_reading_pages(assets, options);
  if (!reading.ok()) {
    return reading.error();
  }
  result.reading_pages = std::move(*reading);
  const auto chapter_blanks = std::ranges::count_if(result.reading_pages, [](const LogicalPage& page) {
    return page.blank_reason == BlankReason::kChapter;
  });
  if (chapter_blanks != 0) {
    result.warnings.push_back(PlanWarning{"CHAPTER_PADDED",
        "已插入 " + std::to_string(chapter_blanks) + " 个章节占位空白，章节从内页跨页的首位开始。",
        "blanks=" + std::to_string(chapter_blanks)});
  }
  const std::size_t pages = result.reading_pages.size();
  const std::size_t needed = (group_pages - pages % group_pages) % group_pages;
  if (needed != 0) {
    const std::string detail = "pages=" + std::to_string(pages) +
        "; capacity=" + std::to_string(group_pages) + "; blanks=" + std::to_string(needed);
    if (!recipe.fill_blank) {
      const char* print_unit = saddle ? "骑马钉总页数需为每帖容量 " : "此打印方式的总页数需为 ";
      return Error::make(ErrorCode::kInvalidArgument,
                         std::string(print_unit) + std::to_string(group_pages) +
                             " 页的倍数，当前 " + std::to_string(pages) +
                             " 页，补足下一整组还差 " + std::to_string(needed) +
                             " 页。请开启自动补白或调整原稿页数。",
                         detail);
    }
    result.reading_pages.insert(result.reading_pages.end(), needed,
        blank_page(saddle ? BlankReason::kSignature : BlankReason::kCanvas));
    result.warnings.push_back(PlanWarning{
        saddle ? "SADDLE_STITCH_PADDED" : "PRINT_UNIT_PADDED",
        "已在成书末尾补 " + std::to_string(needed) + " 页空白。", detail});
  }
  assign_positional_page_numbers(result.reading_pages);
  result.logical_page_count = static_cast<std::int32_t>(result.reading_pages.size());

  if (saddle) {
    add_saddle_sheets(result, group_pages, slots);
  } else if (cut_stack) {
    add_cut_stack_sheets(result);
  } else {
    add_natural_sheets(result, slots, duplex);
  }
  if (recipe.print_order == PrintOrder::kSinglePage) {
    const auto backs = std::stable_partition(result.canvases.begin(), result.canvases.end(),
        [](const CanvasEntry& canvas) { return canvas.side == SheetSide::kFront; });
    std::reverse(backs, result.canvases.end());
  }
  audit_sources(result, assets.size());
  if (!result.duplicate_sources.empty() || !result.missing_sources.empty() ||
      !validate_book_positions(result)) {
    return Error::make(ErrorCode::kInternalError, "排页核验发现重页、漏页或补白错位。");
  }
  return result;
}

}  // namespace

Result<ImpositionResult> build_imposition(const std::vector<std::string>& asset_ids,
                                         const CollageRecipe& recipe,
                                         ImpositionOptions options) {
  if (asset_ids.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()) / 4) {
    return Error::make(ErrorCode::kInvalidArgument, "原稿页数超出支持范围。");
  }
  if (recipe.sheets_per_group > 10000) {
    return Error::make(ErrorCode::kInvalidArgument, "每帖纸张数超出支持范围。");
  }
  if (recipe.imposition_version == ImpositionVersion::kLegacy) {
    return build_legacy_imposition(asset_ids, recipe, std::move(options));
  }
  if (std::ranges::any_of(asset_ids, [](const std::string& path) { return path.empty(); })) {
    return Error::make(ErrorCode::kInvalidArgument, "原稿路径不能为空。");
  }
  return build_corrected_imposition(asset_ids, normalise(recipe), options);
}

std::string print_group_dir(const CollageRecipe& recipe, const CanvasEntry& canvas,
                            std::size_t canvas_index) {
  if (recipe.print_order != PrintOrder::kSinglePage || canvas.side == SheetSide::kUnspecified) {
    return single_page_group_dir(recipe, canvas_index);
  }
  return canvas.side == SheetSide::kFront ? "a组" : "b组";
}
SerialMapping build_serial_mapping(const std::vector<std::string>& asset_ids,
                                  const ImpositionResult& imposition,
                                  Orientation orientation) {
  // Legacy region keys: a,b for landscape; a,b,c,d for portrait.
  static const std::vector<std::string> kLandscapeKeys = {"a", "b"};
  static const std::vector<std::string> kPortraitKeys = {"a", "b", "c", "d"};
  const std::vector<std::string>& region_keys =
      orientation == Orientation::kLandscape ? kLandscapeKeys : kPortraitKeys;

  // The legacy code builds a normpath -> index map; later duplicates win because
  // dict assignment overwrites.  Reproduce that rather than rejecting duplicates,
  // and record the behaviour in the differences report.
  SerialMapping mapping;
  mapping.canvases.reserve(imposition.canvases.size());
  for (const CanvasEntry& canvas : imposition.canvases) {
    std::vector<SerialMappingEntry> row;
    row.reserve(canvas.pages.size());
    for (std::size_t slot = 0; slot < canvas.pages.size(); ++slot) {
      const LogicalPage& page = canvas.pages[slot];
      SerialMappingEntry entry;
      entry.region_key = slot < region_keys.size() ? region_keys[slot] : std::string();
      entry.input_index = 0;
      if (!page.is_blank()) {
        if (imposition.version == ImpositionVersion::kCorrected) {
          entry.input_index = page.options.source_index;
        } else if (page.page_number > 0) {
          entry.input_index = page.page_number;
        } else {
          for (std::size_t i = 0; i < asset_ids.size(); ++i) {
            if (asset_ids[i] == page.asset_id) {
              entry.input_index = static_cast<std::int32_t>(i + 1);
            }
          }
        }
      }
      row.push_back(std::move(entry));
    }
    mapping.canvases.push_back(std::move(row));
  }
  return mapping;
}

std::string SerialMapping::to_json() const {
  // The legacy file is json.dumps(..., ensure_ascii=False, indent=4), i.e. the
  // literal wrapper {"Serial number": {...}} with 4-space indentation and no
  // trailing spaces.  Building the text directly keeps byte ordering stable.
  std::string out = "{\n    \"Serial number\": {";
  if (canvases.empty()) {
    out += "}\n}";
    return out;
  }
  out += "\n";
  for (std::size_t i = 0; i < canvases.size(); ++i) {
    out += "        \"" + std::to_string(i + 1) + "\": {";
    const auto& row = canvases[i];
    for (std::size_t k = 0; k < row.size(); ++k) {
      if (k != 0) {
        out += ", ";
      }
      out += "\"" + row[k].region_key + "\": " + std::to_string(row[k].input_index);
    }
    out += "}";
    if (i + 1 != canvases.size()) {
      out += ",";
    }
    out += "\n";
  }
  out += "    }\n}";
  return out;
}

std::string export_file_name(const CollageRecipe& recipe, std::size_t canvas_index) {
  std::int32_t number = 1;
  std::int32_t digits = 3;
  if (recipe.base_mode == BaseMode::kSaddleStitch) {
    number = recipe.start_num + static_cast<std::int32_t>(canvas_index);
    digits = std::max<std::int32_t>(1, recipe.name_digits);
  } else {
    number = 1 + static_cast<std::int32_t>(canvas_index);
    digits = 3;
  }
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%0*d", static_cast<int>(digits),
                static_cast<int>(number));
  return std::string(buffer) + ".png";
}

std::string single_page_group_dir(const CollageRecipe& recipe, std::size_t canvas_index) {
  if (recipe.print_order != PrintOrder::kSinglePage) {
    return {};
  }
  // Legacy: page_num = int(filename.split(".")[0]) with the fallback of i+1, and
  // odd goes to b组, even to a组.
  std::int32_t number = 1;
  if (recipe.base_mode == BaseMode::kSaddleStitch) {
    number = recipe.start_num + static_cast<std::int32_t>(canvas_index);
  } else {
    number = 1 + static_cast<std::int32_t>(canvas_index);
  }
  return number % 2 == 1 ? "b组" : "a组";
}

}  // namespace ccs::core
