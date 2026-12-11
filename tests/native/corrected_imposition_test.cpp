#include <algorithm>
#include <cstdint>
#include <cmath>
#include <iterator>
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/app/batch_pipeline.h"
#include "ccs/app/command_router.h"
#include "ccs/app/export_services.h"
#include "ccs/app/job_manager.h"
#include "ccs/app/print_plan.h"
#include "ccs/app/project_store.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"
#include "test.h"
#include "test_fs.h"

namespace {

using namespace ccs::core;
using namespace ccs::app;
using namespace ccs::adapters::win32;
using Json = nlohmann::json;

std::vector<std::string> source_pages(std::size_t count) {
  std::vector<std::string> paths;
  for (std::size_t i = 0; i < count; ++i) {
    paths.push_back(std::to_string(i + 1) + ".png");
  }
  return paths;
}

CollageRecipe saddle(int sheets, Orientation orientation = Orientation::kLandscape,
                    ReadingMode direction = ReadingMode::kChinese) {
  CollageRecipe recipe;
  recipe.imposition_version = ImpositionVersion::kCorrected;
  recipe.base_mode = BaseMode::kSaddleStitch;
  recipe.orientation = orientation;
  recipe.reading_mode = direction;
  recipe.sheets_per_group = sheets;
  return recipe;
}

std::vector<int> visual_numbers(const CanvasEntry& canvas, ReadingMode direction) {
  std::vector<int> numbers(canvas.pages.size());
  for (std::size_t i = 0; i < numbers.size(); ++i) {
    const auto slot = visual_slot(static_cast<std::int32_t>(i), direction);
    numbers[static_cast<std::size_t>(slot)] = canvas.pages[i].page_number;
  }
  return numbers;
}

void check_print_instances(const ImpositionResult& plan, std::size_t source_count) {
  std::vector<int> originals(source_count + 1);
  std::vector<int> book_pages(plan.reading_pages.size() + 1);
  for (const CanvasEntry& canvas : plan.canvases) {
    for (const LogicalPage& page : canvas.pages) {
      CHECK(page.page_number > 0);
      CHECK(static_cast<std::size_t>(page.page_number) < book_pages.size());
      ++book_pages.at(static_cast<std::size_t>(page.page_number));
      if (page.is_blank()) {
        CHECK(page.options.source_index == 0);
        CHECK(page.blank_reason != BlankReason::kNone);
      } else {
        CHECK(page.options.source_index > 0);
        ++originals.at(static_cast<std::size_t>(page.options.source_index));
      }
    }
  }
  CHECK(std::all_of(originals.begin() + 1, originals.end(), [](int seen) { return seen == 1; }));
  CHECK(std::all_of(book_pages.begin() + 1, book_pages.end(), [](int seen) { return seen == 1; }));
  CHECK(plan.missing_sources.empty());
  CHECK(plan.duplicate_sources.empty());
}

class RouterFixture {
 public:
  Json request(const std::string& method, const Json& params) {
    Json request{{"protocolVersion", ccs::protocol::kProtocolVersion}, {"kind", "request"},
                 {"requestId", std::to_string(++sequence)}, {"method", method}, {"params", params}};
    return Json::parse(router.handle(request.dump()));
  }

  std::shared_ptr<JobManager> jobs = std::make_shared<JobManager>(JobManagerLimits{});
  CommandRouter router{jobs, [](const Json&) {}};
  std::uint32_t sequence = 0;
};

std::vector<std::string> write_book(const std::string& path, int count, bool landscape = false) {
  CHECK(create_directories(path).ok());
  ccs::ports::RgbaImage image;
  image.width = landscape ? 91 : 60;
  image.height = landscape ? 60 : 91;
  image.pixels.assign(image.byte_size(), 255);
  std::vector<std::string> result;
  for (const auto& name : source_pages(static_cast<std::size_t>(count))) {
    result.push_back(join_path(path, name));
    CHECK(ccs::ports::write_image_file(result.back(), image, {}).ok());
  }
  return result;
}

}  // namespace

TEST_CASE("five-page legacy reproducer is preserved and corrected uses three real sheets") {
  const auto inputs = source_pages(5);
  auto recipe = saddle(3);
  recipe.imposition_version = ImpositionVersion::kLegacy;
  const auto old = build_imposition(inputs, recipe);
  CHECK(old.ok());
  if (!old.ok()) return;
  CHECK((old->duplicate_sources == std::vector<std::int32_t>{3, 4}));
  CHECK_EQ(old->canvases.size(), std::size_t{4});

  recipe.imposition_version = ImpositionVersion::kCorrected;
  const auto fixed = build_imposition(inputs, recipe);
  CHECK(fixed.ok());
  if (!fixed.ok()) return;
  CHECK_EQ(fixed->sheet_count, 3);
  CHECK_EQ(fixed->signature_count, 1);
  CHECK_EQ(fixed->canvases.size(), std::size_t{6});
  CHECK_EQ(fixed->logical_page_count, 12);
  CHECK((visual_numbers(fixed->canvases[0], recipe.reading_mode) == std::vector<int>{12, 1}));
  CHECK((visual_numbers(fixed->canvases[1], recipe.reading_mode) == std::vector<int>{2, 11}));
  CHECK((visual_numbers(fixed->canvases[4], recipe.reading_mode) == std::vector<int>{8, 5}));
  CHECK((visual_numbers(fixed->canvases[5], recipe.reading_mode) == std::vector<int>{6, 7}));
  check_print_instances(*fixed, inputs.size());
}

TEST_CASE("physical sheet matrix preserves every occurrence in both directions") {
  for (const int sheets : {1, 2, 3, 4}) {
    for (const auto orientation : {Orientation::kLandscape, Orientation::kPortrait}) {
      for (const auto direction : {ReadingMode::kChinese, ReadingMode::kJapanese}) {
        auto recipe = saddle(sheets, orientation, direction);
        for (const int count : {1, 5, 6, 8, 12}) {
          for (const auto order : {PrintOrder::kNormal, PrintOrder::kDoublePage, PrintOrder::kSinglePage}) {
            recipe.print_order = order;
            const auto inputs = source_pages(static_cast<std::size_t>(count));
            const int slots = pages_per_canvas(orientation);
            const int group = sheets * slots * 2;
            const int signatures = (count + group - 1) / group;
            recipe.fill_blank = false;
            CHECK_EQ(build_imposition(inputs, recipe).ok(), count % group == 0);
            recipe.fill_blank = true;
            const auto plan = build_imposition(inputs, recipe);
            CHECK(plan.ok());
            if (!plan.ok()) continue;
            check_print_instances(*plan, inputs.size());
            CHECK_EQ(plan->signature_count, signatures);
            CHECK_EQ(plan->sheet_count, signatures * sheets);
            CHECK_EQ(plan->canvases.size(), static_cast<std::size_t>(signatures * sheets * 2));

            std::vector<const CanvasEntry*> fronts(static_cast<std::size_t>(plan->sheet_count));
            std::vector<const CanvasEntry*> backs(fronts.size());
            for (const CanvasEntry& side : plan->canvases) {
              auto& sequence = side.side == SheetSide::kFront ? fronts : backs;
              sequence.at(static_cast<std::size_t>(side.sheet_number - 1)) = &side;
              CHECK_EQ(side.signature_number, (side.sheet_number - 1) / sheets + 1);
              CHECK_EQ(side.sheet_in_signature, (side.sheet_number - 1) % sheets + 1);
              CHECK_EQ(side.pages.size(), static_cast<std::size_t>(slots));
            }
            for (std::size_t i = 0; i < fronts.size(); ++i) {
              CHECK(fronts[i] && backs[i]);
              if (!fronts[i] || !backs[i]) continue;
              const auto front = visual_numbers(*fronts[i], direction);
              const auto back = visual_numbers(*backs[i], direction);
              for (std::size_t row = 0; row < front.size(); row += 2) {
                const auto first = row + (direction == ReadingMode::kChinese ? 1 : 0);
                const auto last = first ^ 1;
                CHECK_EQ(front[first] + 1, back[last]);
                CHECK_EQ(front[last] - 1, back[first]);
                CHECK_EQ(front[first] + front[last],
                         (fronts[i]->signature_number * 2 - 1) * group + 1);
              }
            }
          }
        }
      }
    }
  }
}

TEST_CASE("chapter occupancy is independent of end padding and exact original index is serialized") {
  auto recipe = saddle(1);
  recipe.fill_blank = false;
  const std::vector<std::string> paths{"a_012.png", "shared.png", "shared.png"};
  ImpositionOptions options;
  options.page_options = {{1, true, SplitPart::kNone, PageFit::kFill},
                           {2, false, SplitPart::kLeft, std::nullopt},
                           {3, false, SplitPart::kNone, PageFit::kContain}};
  const auto plan = build_imposition(paths, recipe, options);
  CHECK(plan.ok());
  if (!plan.ok()) return;
  check_print_instances(*plan, paths.size());
  CHECK(plan->reading_pages[0].blank_reason == BlankReason::kChapter);
  CHECK_EQ(plan->reading_pages[1].page_number, 2);
  CHECK_EQ(plan->reading_pages[1].options.source_index, 1);
  CHECK(plan->reading_pages[2].options.fit == PageFit::kGutter);
  CHECK(plan->reading_pages[3].options.fit == PageFit::kContain);
  const auto mapping = build_serial_mapping(paths, *plan, recipe.orientation);
  CHECK_EQ(mapping.canvases[1][0].input_index, 1);
  CHECK_EQ(mapping.canvases[1][1].input_index, 2);
  const auto summary = print_plan_json(*plan, recipe, paths.size());
  CHECK_EQ(summary["audit"]["blankCount"].get<int>(), 1);
  CHECK_EQ(summary["readingPages"][0]["locations"].size(), std::size_t{1});

  recipe.fill_blank = true;
  const auto no_name_inference = build_imposition(paths, recipe);
  CHECK(no_name_inference.ok());
  if (no_name_inference.ok()) {
    CHECK(!no_name_inference->reading_pages[0].is_blank());
    CHECK(no_name_inference->reading_pages.back().blank_reason == BlankReason::kSignature);
  }
}

TEST_CASE("portrait cut and stack links each front with its mirrored backside") {
  auto recipe = saddle(2, Orientation::kPortrait, ReadingMode::kJapanese);
  recipe.base_mode = BaseMode::kVerticalSingle;
  const auto plan = build_imposition(source_pages(12), recipe);
  CHECK(plan.ok());
  if (!plan.ok()) return;
  check_print_instances(*plan, 12);
  CHECK((visual_numbers(plan->canvases[0], recipe.reading_mode) == std::vector<int>{5, 1, 13, 9}));
  CHECK((visual_numbers(plan->canvases[1], recipe.reading_mode) == std::vector<int>{2, 6, 10, 14}));
}

TEST_CASE("corrected geometry crops or preserves and aligns each source independently") {
  auto recipe = saddle(1);
  recipe.dpi = 144;
  ImpositionOptions options;
  options.page_options = {{1, false, SplitPart::kNone, PageFit::kContain},
                           {4, false, SplitPart::kRight, PageFit::kGutter}};
  const auto inputs = source_pages(4);
  const auto plan = build_imposition(inputs, recipe, options);
  CHECK(plan.ok());
  if (!plan.ok()) return;
  const std::vector<AssetSize> dimensions{{"4.png", 100, 600}, {"1.png", 100, 600}};
  const auto layout = plan_canvas(plan->canvases[0], recipe, dimensions);
  CHECK(layout.ok());
  if (!layout.ok()) return;
  CHECK_EQ(layout->canvas_width, mm_to_px(297, 300));
  CHECK_EQ(layout->canvas_height, mm_to_px(210, 300));
  CHECK_EQ(layout->placements[0].destination.right(), layout->tiles[0].right());
  const auto pad_left = layout->placements[1].destination.x - layout->tiles[1].x;
  const auto pad_right = layout->tiles[1].right() - layout->placements[1].destination.right();
  CHECK(std::abs(pad_left - pad_right) <= 1);
  CHECK_EQ(layout->texts.size(), std::size_t{2});
}

TEST_CASE("150 and 300 DPI change collage PNG metadata only in both versions") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/dpi";
  const auto sources = write_book(join_path(root, "原文件"), 2);
  for (const auto version : {ImpositionVersion::kLegacy, ImpositionVersion::kCorrected}) {
    CollageExportRequest request;
    request.asset_paths = sources;
    request.recipe.paper = "A8";
    request.recipe.imposition_version = version;
    std::vector<std::string> outputs;
    for (const int dpi : {150, 300}) {
      request.recipe.dpi = dpi;
      request.utf8_output_dir = join_path(root, std::string(imposition_version_name(version)) +
                                               "-" + std::to_string(dpi));
      const auto exported = export_collage(request, {}, CancelToken{});
      CHECK(exported.ok());
      if (!exported.ok()) return;
      outputs.push_back(join_path(request.utf8_output_dir, "001.png"));
    }

    ccs::adapters::WicImageDecoder decoder;
    const auto metadata_150 = decoder.probe(outputs[0]);
    const auto metadata_300 = decoder.probe(outputs[1]);
    CHECK(metadata_150.ok() && metadata_300.ok());
    if (!metadata_150.ok() || !metadata_300.ok()) return;
    CHECK_EQ(metadata_150->width, mm_to_px(74, 300));
    CHECK_EQ(metadata_150->height, mm_to_px(52, 300));
    CHECK_EQ(metadata_150->width, metadata_300->width);
    CHECK_EQ(metadata_150->height, metadata_300->height);
    CHECK(metadata_150->has_dpi && std::abs(metadata_150->dpi_x - 150.0) < 0.1);
    CHECK(metadata_300->has_dpi && std::abs(metadata_300->dpi_x - 300.0) < 0.1);
    const auto lower = decoder.decode(outputs[0], {});
    const auto higher = decoder.decode(outputs[1], {});
    CHECK(lower.ok() && higher.ok());
    if (lower.ok() && higher.ok()) CHECK(lower->pixels == higher->pixels);
  }
}

TEST_CASE("old projects default to legacy and new projects preserve explicit page options") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/projects";
  CHECK(create_directories(root).ok());
  const auto old_file = join_path(root, "old.ccsproject.json");
  const std::string old = R"({"schemaVersion":"1","recipes":{"collage":{"sheetsPerGroup":3}}})";
  const std::vector<std::uint8_t> bytes(old.begin(), old.end());
  CHECK(write_file_atomic(old_file, bytes).ok());
  const auto opened = load_project(old_file);
  CHECK(opened.ok());
  if (opened.ok()) CHECK(opened->project.recipes.collage.imposition_version == ImpositionVersion::kLegacy);

  RouterFixture api;
  const auto path = join_path(root, "new.ccsproject.json");
  const auto originals = write_book(join_path(root, "原文件"), 1);
  const Json annotations = Json::array({Json{{"sourceIndex", 1}, {"chapterStart", true},
                                             {"fit", "contain"}, {"splitPart", "left"}}});
  const Json asset{{"path", originals[0]}, {"assetId", "one"}, {"width", 60}, {"height", 91}};
  CHECK(api.request("projects.save", Json{{"path", path}, {"pageOptions", annotations},
                                        {"assets", Json::array({asset})}}).value("ok", false));
  const Json loaded = api.request("projects.load", Json{{"path", path}});
  CHECK(loaded.value("ok", false));
  if (loaded.value("ok", false)) {
    const Json& recipe = loaded["result"]["recipes"]["collage"];
    CHECK(recipe["impositionVersion"] == "corrected");
    CHECK(recipe["pageOptions"] == annotations);
    const Json& linked = loaded["result"]["assets"][0];
    CHECK(linked["relativePath"] == "原文件\\1.png");
    CHECK(linked["linkState"] == "linked");
    CHECK(linked["fileId"].is_string());
    CHECK(linked["sizeBytes"].get<int>() > 0);
    const auto preview = api.request("previews.thumbnail",
        Json{{"assetId", linked["path"]}, {"fileId", linked["fileId"]}});
    CHECK(preview.value("ok", false));
  }
}

TEST_CASE("batch preflight, selected re-run, and single export produce the same corrected plan") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/batch";
  const std::string book = join_path(root, "five");
  const std::string other = join_path(root, "four");
  const auto inputs = write_book(join_path(book, "原文件"), 5);
  const auto other_inputs = write_book(join_path(other, "原文件"), 4);
  (void)other_inputs;
  RouterFixture api;
  const auto grant = api.router.add_grant(root, "output");
  CHECK(grant.ok());
  if (!grant.ok()) return;
  Json request{{"recipe", Json{{"impositionVersion", "corrected"}, {"sheetsPerGroup", 3},
                  {"baseMode", "骑马钉"}, {"readingDirection", "chinese"}, {"dpi", 72},
                  {"paper", "A6"}}}};
  request["assets"] = inputs;
  request["compareVersions"] = true;
  auto single = api.request("plans.buildImposition", request);
  CHECK(single.value("ok", false));
  if (!single.value("ok", false)) return;
  single = single["result"].get<Json>();
  CHECK(single["versionComparison"]["alternateAudit"]["duplicateSources"] == Json({3, 4}));
  const Json& change = single["versionComparison"]["changes"][0];
  CHECK(change["canvasIndex"] == 0 && change["visualSlot"] == 0);
  CHECK(change["from"]["pageNumber"] == 12 && change["to"]["pageNumber"] == 6);
  CHECK(change["from"]["blankReason"] == "signature" && change["to"]["blank"]);
  CHECK(change["fromSide"] == "front" && change["toSide"].is_null());

  request["rootGrantId"] = grant->grant_id;
  request["steps"] = Json::array({Json{{"operation", "comic"}}});
  request["bookPaths"] = Json::array({book});
  const auto trial = api.request("batch.preflight", request);
  CHECK(trial.value("ok", false));
  if (!trial.value("ok", false)) return;
  const Json& batch = trial["result"]["books"][0]["printPlan"];
  CHECK(single["canvases"] == batch["canvases"]);
  CHECK(single["readingPages"] == batch["readingPages"]);

  const std::string single_output = join_path(parent_path(root), "single-output");
  CHECK(create_directories(single_output).ok());
  const auto output_grant = api.router.add_grant(single_output, "output");
  CHECK(output_grant.ok());
  if (!output_grant.ok()) return;
  const Json plan_ref{{"planId", single["planId"]}, {"planVersion", single["planVersion"]}};
  Json preview_args = plan_ref;
  preview_args["canvasIndex"] = 0;
  preview_args["targetLongEdge"] = 0;
  const auto preview = api.request("previews.request", preview_args);
  CHECK(preview.value("ok", false));
  std::vector<std::uint8_t> preview_pixels;
  std::string mime;
  if (preview.value("ok", false)) {
    CHECK(api.router.fetch_preview(preview["result"].value("previewUrl", ""), preview_pixels, mime));
  }

  Json export_args = plan_ref;
  export_args["operation"] = "exportCollage";
  export_args["outputGrantId"] = output_grant->grant_id;
  // A competing export parameter cannot override the cached plan.
  export_args["sheetsPerGroup"] = 1;
  const auto accepted = api.request("jobs.start", export_args);
  CHECK(accepted.value("ok", false));
  if (!accepted.value("ok", false)) return;
  api.jobs->wait_until_idle();
  const auto exported = api.jobs->get(accepted["result"].value("jobId", ""));
  CHECK(exported.has_value() && exported->state == JobState::kSucceeded);
  auto single_plan_file = ccs::test::open_utf8_ifstream(join_path(single_output, "print_plan.json"));
  CHECK(single_plan_file.good());
  if (single_plan_file.good()) {
    auto single_export_plan = Json::parse(single_plan_file);
    CHECK(single_export_plan["planId"] == plan_ref["planId"]);
    single_export_plan.erase("planId");
    single_export_plan.erase("planVersion");
    CHECK(single_export_plan == batch);
  }

  auto first_png = ccs::test::open_utf8_ifstream(join_path(single_output, "001.png"), std::ios::binary);
  const auto first = std::istreambuf_iterator<char>(first_png);
  const std::vector<std::uint8_t> first_png_bytes(first, std::istreambuf_iterator<char>{});
  CHECK(!preview_pixels.empty());
  CHECK(preview_pixels == first_png_bytes);

  PipelineOptions options;
  options.collage = saddle(3);
  options.collage.dpi = 72;
  options.collage.paper = "A6";
  options.book_paths = std::vector<std::string>{book};
  const auto run = run_pipeline(root, {{BatchOperation::kComic, false}}, options, {}, CancelToken{});
  CHECK(run.ok());
  if (!run.ok()) return;
  CHECK_EQ(run->books.size(), std::size_t{1});
  CHECK_EQ(run->succeeded_books, 1);
  CHECK(!is_directory(join_path(other, "00")));
  auto plan_file = ccs::test::open_utf8_ifstream(join_path(join_path(book, "00"), "print_plan.json"));
  CHECK(plan_file.good());
  if (plan_file.good()) {
    CHECK(Json::parse(plan_file) == batch);
  }

  options.collage.fill_blank = false;
  const auto rejected = preflight_books(root, {{BatchOperation::kComic, false}}, options);
  CHECK(rejected.ok());
  if (!rejected.ok()) return;
  CHECK((*rejected)[0].print_stages[0].error.code == ErrorCode::kInvalidArgument);
  options.collage.imposition_version = ImpositionVersion::kLegacy;
  options.batch_compatible = true;
  const auto fallback = preflight_books(root, {{BatchOperation::kComic, false}}, options);
  CHECK(fallback.ok());
  if (fallback.ok()) {
    const auto& plan = (*fallback)[0].print_stages[0].plan;
    CHECK(plan.has_value() && plan->fell_back_to_natural);
  }
}

TEST_CASE("preview rejects changed sources and export cannot replace an original folder") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/source-guard";
  const auto sources = write_book(join_path(root, "原文件"), 2);
  RouterFixture api;
  const auto plan = api.request("plans.buildImposition", Json{{"assets", sources}});
  CHECK(plan.value("ok", false));
  if (!plan.value("ok", false)) return;
  CollageExportRequest request;
  request.recipe = saddle(1);
  request.asset_paths = sources;
  request.utf8_output_dir = root;
  const auto rejected = export_collage(request, {}, CancelToken{});
  CHECK(!rejected.ok());
  if (!rejected.ok()) CHECK(rejected.error().code == ErrorCode::kUnsafePath);
  CHECK(is_file(sources.front()));

  CHECK(write_file_atomic(sources.front(), {1, 2, 3, 4, 5}).ok());
  const auto stale = api.request("previews.request", Json{{"planId", plan["result"]["planId"]},
                                                         {"canvasIndex", 0}});
  CHECK(!stale.value("ok", false));
  if (!stale.value("ok", false)) CHECK(stale["error"]["code"] == "STALE_VERSION");
}

TEST_CASE("batch split prediction uses physical split marks and same order as actual export") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/split";
  const std::string book = join_path(root, "spread");
  const auto inputs = write_book(join_path(book, "原文件"), 1, true);
  (void)inputs;
  PipelineOptions options;
  options.collage.imposition_version = ImpositionVersion::kCorrected;
  options.collage.reading_mode = ReadingMode::kChinese;
  options.collage.dpi = 72;
  options.collage.paper = "A6";
  const std::vector<PipelineStep> steps{{BatchOperation::kSplit, false}, {BatchOperation::kComic, false}};
  const auto trial = preflight_books(root, steps, options);
  CHECK(trial.ok());
  if (!trial.ok()) return;
  const auto& plan = (*trial)[0].print_stages[0].plan;
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  CHECK(plan->reading_pages[0].options.split_part == SplitPart::kRight);
  CHECK(plan->reading_pages[1].options.split_part == SplitPart::kLeft);
  const auto batch = run_pipeline(root, steps, options, {}, CancelToken{});
  CHECK(batch.ok());
  if (!batch.ok()) return;
  CHECK_EQ(batch->succeeded_books, 1);
  auto output = ccs::test::open_utf8_ifstream(join_path(join_path(book, "01"), "print_plan.json"));
  CHECK(output.good());
  if (output.good()) CHECK(Json::parse(output) == print_plan_json(*plan, options.collage, 2));
}

TEST_CASE("grouped batch PDF and PDF conversion preserve both sides and only finalize this run") {
  const std::string root = std::string(CCS_REPO_ROOT) + "/work/round1-print-fixture/grouped-batch";
  const std::string book = join_path(root, "four");
  const auto sources = write_book(join_path(book, "原文件"), 4);
  const std::string stale = join_path(book, "08");
  CHECK(create_directories(stale).ok());

  PipelineOptions options;
  options.collage = saddle(1);
  options.collage.paper = "A8";
  options.collage.print_order = PrintOrder::kSinglePage;
  options.pdf_export_dpi = 72;
  const auto result = run_pipeline(root, {{BatchOperation::kComic, true},
      {BatchOperation::kPdf, true}, {BatchOperation::kPdfToImg, true},
      {BatchOperation::kFinal, false}}, options, {}, CancelToken{});
  CHECK(result.ok());
  if (!result.ok()) return;
  CHECK_EQ(result->succeeded_books, 1);
  CHECK(is_directory(stale));
  CHECK(is_file(sources.front()));
  CHECK(!is_directory(join_path(book, "01")));
  const std::string kept = join_path(book, "整理结果");
  const std::string pdfs = join_path(kept, "01");
  const std::string images = join_path(kept, "02");
  ccs::adapters::PdfiumPdf pdf;
  for (const std::string group : {"a组", "b组"}) {
    const auto info = pdf.pdf_document_info(join_path(pdfs, group + ".pdf"));
    CHECK(info.ok() && info->page_count == 1);
    CHECK(is_file(join_path(images, group + "_001.png")));
  }

  // If a selected book's rerun fails, put its previous numbered output back.
  const std::string previous = join_path(book, "00");
  CHECK(create_directories(previous).ok());
  CHECK(write_file_atomic(join_path(previous, "retained.txt"), {42}).ok());
  options.collage.sheets_per_group = 3;
  options.collage.fill_blank = false;
  options.book_paths = std::vector<std::string>{book};
  const auto failed = run_pipeline(root, {{BatchOperation::kComic, false}}, options, {}, CancelToken{});
  CHECK(failed.ok());
  if (failed.ok()) CHECK_EQ(failed->failed_books, 1);
  CHECK(is_file(join_path(previous, "retained.txt")));
  CHECK(is_directory(stale));
}

CCS_TEST_MAIN()
