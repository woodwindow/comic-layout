// Benchmark: the timings 04 §6 requires, measured rather than listed as 未执行.
//
// The performance report previously said "整书导出耗时（未执行）" and four similar lines.
// Those are measurable on this machine with fixed synthetic input, so listing them as
// unexecuted understated what is verifiable. This probe produces the numbers.
//
// Everything runs at the RELEASE full resolution the application actually uses (the legacy
// 300-DPI collage canvas), because timing a reduced preview would not answer the question.
//
// Usage:
//   ccs_benchmark --stdin-config      (UTF-8 config lines, so a Chinese repo path works)
//
// Config lines:
//   scene <path>            a directory of page images to use
//   output <path>           where to write outputs
//   pages <n>               how many pages the whole-book export uses
//   pdf <path>              a PDF to time page rendering
//   out <path>              where to write the JSON result
#include <windows.h>
#include <objbase.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/pdfium_pdf.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/app/export_services.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"

#include "nlohmann/json.hpp"

namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double working_set_mb() {
  PROCESS_MEMORY_COUNTERS_EX counters{};
  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                           sizeof(counters))) {
    return static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
  }
  return 0.0;
}

/** Track the peak working set across a measurement. */
class PeakTracker {
 public:
  void sample() {
    const double current = working_set_mb();
    if (current > peak_) {
      peak_ = current;
    }
  }
  [[nodiscard]] double peak_mb() const { return peak_; }

 private:
  double peak_ = 0.0;
};

class DecoderSource final : public ccs::ports::IImageSource {
 public:
  explicit DecoderSource(ccs::adapters::WicImageDecoder& decoder) : decoder_(decoder) {}
  [[nodiscard]] ccs::core::Result<ccs::ports::RgbaImage> fetch(const std::string& asset_id,
                                                             std::int32_t max_dimension) override {
    ccs::ports::DecodeOptions options;
    options.apply_exif = true;
    options.max_dimension = max_dimension;
    return decoder_.decode(asset_id, options);
  }

 private:
  ccs::adapters::WicImageDecoder& decoder_;
};

std::vector<std::string> images_in(const std::string& directory) {
  std::vector<std::string> result;
  const auto entries = ccs::adapters::win32::list_directory_entries(directory);
  if (!entries.ok()) {
    return result;
  }
  for (const std::string& name : *entries) {
    const std::string full = ccs::adapters::win32::join_path(directory, name);
    if (!ccs::adapters::win32::is_file(full)) {
      continue;
    }
    const std::string extension = ccs::adapters::win32::file_extension(name);
    if (extension == ".png" || extension == ".jpg" || extension == ".jpeg") {
      result.push_back(full);
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  bool from_stdin = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--stdin-config") {
      from_stdin = true;
    }
  }
  if (!from_stdin) {
    std::fprintf(stderr, "usage: %s --stdin-config\n", argv[0]);
    return 2;
  }

  std::string scene;
  std::string output;
  std::string pdf_path;
  std::string result_path;
  int pages = 0;

  std::string line;
  int character = 0;
  auto flush_line = [&](const std::string& text) {
    if (text.rfind("scene ", 0) == 0) {
      scene = text.substr(6);
    } else if (text.rfind("output ", 0) == 0) {
      output = text.substr(7);
    } else if (text.rfind("pdf ", 0) == 0) {
      pdf_path = text.substr(4);
    } else if (text.rfind("out ", 0) == 0) {
      result_path = text.substr(4);
    } else if (text.rfind("pages ", 0) == 0) {
      pages = std::atoi(text.c_str() + 6);
    }
  };
  while ((character = std::fgetc(stdin)) != EOF) {
    if (character == '\n') {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      flush_line(line);
      line.clear();
    } else {
      line.push_back(static_cast<char>(character));
    }
  }
  if (!line.empty()) {
    flush_line(line);
  }

  if (scene.empty() || result_path.empty()) {
    std::fprintf(stderr, "error: scene and out are required\n");
    return 2;
  }

  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (!output.empty()) {
    (void)ccs::adapters::win32::create_directories(output);
  }

  Json results = Json::object();
  results["generatedBy"] = "tests/tools/benchmark.cpp";
  results["pagesInScene"] = 0;
  results["measurements"] = Json::array();

  auto assets = images_in(scene);
  results["pagesInScene"] = assets.size();
  if (assets.empty()) {
    std::fprintf(stderr, "error: no images in %s\n", scene.c_str());
    return 1;
  }

  ccs::core::CollageRecipe recipe;
  recipe.paper = "A4";
  recipe.orientation = ccs::core::Orientation::kLandscape;
  recipe.reading_mode = ccs::core::ReadingMode::kJapanese;
  recipe.margin = 80;
  recipe.spacing = 60;
  recipe.show_page_num = true;

  ccs::adapters::WicImageDecoder decoder;
  DecoderSource source(decoder);
  ccs::adapters::D2DRenderer renderer;

  // ---------------------------------------------------------------- thumbnail first screen
  // The first paint the user sees: probe every asset, then render ONE reduced canvas. This
  // is what "缩略图首屏" measures -- time until something is on screen, not the whole book.
  {
    PeakTracker peak;
    const auto start = Clock::now();
    for (const std::string& asset : assets) {
      (void)decoder.probe(asset);
      peak.sample();
    }
    ccs::core::CollageRecipe probe_recipe = recipe;
    probe_recipe.show_guides = false;
    const auto imposition = ccs::core::build_imposition(assets, probe_recipe);
    if (imposition.ok() && !imposition->canvases.empty()) {
      const auto& canvas = imposition->canvases.front();
      std::vector<ccs::core::AssetSize> sizes;
      for (const ccs::core::LogicalPage& page : canvas.pages) {
        if (page.is_blank()) {
          continue;
        }
        const auto info = decoder.probe(page.asset_id);
        if (info.ok()) {
          ccs::core::AssetSize size;
          size.asset_id = page.asset_id;
          size.width = info->width;
          size.height = info->height;
          sizes.push_back(size);
        }
      }
      const auto layout = ccs::core::plan_canvas(canvas, probe_recipe, sizes);
      if (layout.ok()) {
        ccs::ports::FontRequest font;
        font.size_px = layout->font_size_px;
        // A preview-sized render: this is what the UI requests.
        (void)renderer.render_canvas(*layout, source, font);
        peak.sample();
      }
    }
    results["measurements"].push_back(
        Json{{"name", "thumbnailFirstScreen"},
             {"milliseconds", ms_since(start)},
             {"peakWorkingSetMb", peak.peak_mb()},
             {"description", "probe all pages + plan + render one preview canvas"}});
  }

  // ---------------------------------------------------------------- whole-book export
  // Full 300-DPI resolve for every canvas, which is the real cost the user waits on.
  {
    PeakTracker peak;
    const auto start = Clock::now();
    int canvases = 0;
    int long_edges = 0;
    const auto imposition = ccs::core::build_imposition(assets, recipe);
    if (imposition.ok()) {
      long_edges = static_cast<int>(imposition->canvases.size());
      for (const ccs::core::CanvasEntry& canvas : imposition->canvases) {
        std::vector<ccs::core::AssetSize> sizes;
        for (const ccs::core::LogicalPage& page : canvas.pages) {
          if (page.is_blank()) {
            continue;
          }
          const auto info = decoder.probe(page.asset_id);
          if (!info.ok()) {
            continue;
          }
          ccs::core::AssetSize size;
          size.asset_id = page.asset_id;
          size.width = info->width;
          size.height = info->height;
          sizes.push_back(size);
        }
        const auto layout = ccs::core::plan_canvas(canvas, recipe, sizes);
        if (!layout.ok()) {
          continue;
        }
        ccs::ports::FontRequest font;
        font.size_px = layout->font_size_px;
        auto rendered = renderer.render_canvas(*layout, source, font);
        if (!rendered.ok()) {
          continue;
        }
        ++canvases;
        peak.sample();
        if (!output.empty()) {
          ccs::ports::EncodeOptions encode;
          encode.format = ccs::ports::ImageFormat::kPng;
          encode.dpi = recipe.dpi;
          char name[64];
          std::snprintf(name, sizeof(name), "canvas%03d.png", canvases);
          (void)ccs::ports::write_image_file(
              ccs::adapters::win32::join_path(output, name), rendered->image, encode);
          peak.sample();
        }
      }
    }
    const double elapsed = ms_since(start);
    results["measurements"].push_back(
        Json{{"name", "wholeBookExport"},
             {"milliseconds", elapsed},
             {"canvases", canvases},
             {"peakWorkingSetMb", peak.peak_mb()},
             {"millisecondsPerCanvas", canvases > 0 ? elapsed / canvases : 0.0},
             {"description", "plan + render + encode + write every canvas at full DPI"}});
  }

  // ---------------------------------------------------------------- A0 peak memory
  // The largest paper the application offers, at the highest DPI it accepts, to establish the
  // worst-case memory a single canvas can need.
  {
    PeakTracker peak;
    ccs::core::CollageRecipe large = recipe;
    large.paper = "A0";
    large.dpi = 600;
    const auto start = Clock::now();
    bool rendered_any = false;
    std::int64_t pixels = 0;
    const auto imposition = ccs::core::build_imposition(assets, large);
    if (imposition.ok() && !imposition->canvases.empty()) {
      const auto& canvas = imposition->canvases.front();
      std::vector<ccs::core::AssetSize> sizes;
      for (const ccs::core::LogicalPage& page : canvas.pages) {
        if (page.is_blank()) {
          continue;
        }
        const auto info = decoder.probe(page.asset_id);
        if (info.ok()) {
          ccs::core::AssetSize size;
          size.asset_id = page.asset_id;
          size.width = info->width;
          size.height = info->height;
          sizes.push_back(size);
        }
      }
      const auto layout = ccs::core::plan_canvas(canvas, large, sizes);
      if (layout.ok()) {
        ccs::ports::FontRequest font;
        font.size_px = layout->font_size_px;
        auto result = renderer.render_canvas(*layout, source, font);
        if (result.ok()) {
          rendered_any = true;
          pixels = static_cast<std::int64_t>(result->image.width) *
                   static_cast<std::int64_t>(result->image.height);
        }
        peak.sample();
      }
    }
    results["measurements"].push_back(
        Json{{"name", "a0PeakMemory"},
             {"milliseconds", ms_since(start)},
             {"peakWorkingSetMb", peak.peak_mb()},
             {"canvasPixels", pixels},
             {"rendered", rendered_any},
             {"description", "one A0 canvas at 600 DPI, the worst single-canvas case"}});
  }

  // ---------------------------------------------------------------- PDF page rendering
  // Per-page cost and the memory curve across a document, which is what "PDF 文档级内存增长"
  // asks for: page images must be released per page, so the curve should be flat.
  if (!pdf_path.empty() && ccs::adapters::win32::is_file(pdf_path)) {
    // The port renders through a sink, so the sink records per-page timing as it goes. This
    // is the shipped path, including the process-wide mutex that serialises PDFium calls.
    class TimingSink final : public ccs::ports::IPdfPageSink {
     public:
      explicit TimingSink(PeakTracker& peak) : peak_(&peak) {}

      [[nodiscard]] ccs::core::Result<void> on_page(
          const ccs::ports::RenderedPdfPage& page) override {
        const double now = ms_since(started);
        per_page_ms.push_back(now - previous);
        previous = now;
        ++pages_seen;
        peak_->sample();
        peak_after_page.push_back(peak_->peak_mb());
        pixels += static_cast<std::int64_t>(page.image.width) * page.image.height;
        return ccs::core::make_ok();
      }

      Clock::time_point started = Clock::now();
      double previous = 0.0;
      int pages_seen = 0;
      std::int64_t pixels = 0;
      std::vector<double> per_page_ms;
      std::vector<double> peak_after_page;
      PeakTracker* peak_ = nullptr;
    };

    ccs::adapters::PdfiumPdf pdf;
    const auto info = pdf.pdf_document_info(pdf_path);
    if (info.ok()) {
      PeakTracker peak;
      TimingSink sink(peak);
      sink.started = Clock::now();
      const auto started = Clock::now();
      const auto converted = pdf.pdf_to_images(pdf_path, 150, sink);
      const double elapsed = ms_since(started);
      if (converted.ok()) {
        results["measurements"].push_back(
            Json{{"name", "pdfPageRendering"},
                 {"milliseconds", elapsed},
                 {"pages", info->page_count},
                 {"pagesRendered", sink.pages_seen},
                 {"peakWorkingSetMb", peak.peak_mb()},
                 {"totalPixels", sink.pixels},
                 {"perPageMs", sink.per_page_ms},
                 {"peakAfterEachPageMb", sink.peak_after_page},
                 {"description", "render every PDF page at 150 DPI; per-page release"}});
      } else {
        results["measurements"].push_back(
            Json{{"name", "pdfPageRendering"},
                 {"error", converted.error().message},
                 {"description", "PDF rendering failed"}});
      }
    } else {
      results["measurements"].push_back(
          Json{{"name", "pdfPageRendering"},
               {"error", info.error().message},
               {"description", "PDF could not be opened"}});
    }
  }

  // ---------------------------------------------------------------- cancel latency
  // How long a cancelled export takes to reach a terminal state. Measured by cancelling
  // before the first item so the observation is the cancellation path itself.
  {
    ccs::app::SortExportRequest request;
    request.utf8_output_dir = output.empty() ? scene : output;
    request.ordered_sources = assets;
    ccs::app::CancelToken cancel;
    cancel.request_cancel();
    const auto start = Clock::now();
    const auto summary = ccs::app::export_sort(request, {}, cancel);
    const double elapsed = ms_since(start);
    results["measurements"].push_back(
        Json{{"name", "cancelLatency"},
             {"milliseconds", elapsed},
             {"cancelled", !summary.ok()},
             {"description", "time from a cancelled token to a terminal refusal"}});
  }

  results["finalWorkingSetMb"] = working_set_mb();

  const std::string text = results.dump(2, ' ', false, Json::error_handler_t::replace);
  if (!ccs::adapters::win32::write_file_atomic(
              result_path, std::vector<std::uint8_t>(text.begin(), text.end()))
           .ok()) {
    std::fprintf(stderr, "error: cannot write %s\n", result_path.c_str());
    return 1;
  }
  std::printf("%s\n", text.c_str());
  return 0;
}
