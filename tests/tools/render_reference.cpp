// Reference renderer CLI.
//
// A tiny command-line front end over the SAME code the application uses: scan the given
// assets, build the imposition plan, plan each canvas, render it with Direct2D, and write
// PNGs.  It exists so tools/measure_visual_diff.py can compare native output against the
// legacy engine without going through WebView2, and so a build engineer can produce a
// canvas outside the UI.
//
// This is a development/verification tool.  It is deliberately NOT shipped in the
// portable package.
//
// Usage:
//   ccs_render_reference --assets a.png b.png ... --request <json>
// The request JSON carries the recipe fields plus "outputDir".
#include <cstdio>
#include <string>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"

#include "nlohmann/json.hpp"

namespace {

using Json = nlohmann::json;

// Supplies decoded pixels to the renderer.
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

std::int32_t int_field(const Json& request, const char* key, std::int32_t fallback) {
  if (request.contains(key) && request[key].is_number_integer()) {
    return request[key].get<std::int32_t>();
  }
  return fallback;
}

}  // namespace

int main(int argc, char** argv) {
  std::string request_json;
  std::string request_file;
  bool request_from_stdin = false;
  std::vector<std::string> assets;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--assets") {
      while (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
        assets.emplace_back(argv[++i]);
      }
    } else if (argument == "--request" && i + 1 < argc) {
      request_json = argv[++i];
    } else if (argument == "--request-file" && i + 1 < argc) {
      // A path argument also arrives as ANSI on Windows, so a repository path containing
      // Chinese cannot be round-tripped this way; --request-stdin is preferred.
      request_file = argv[++i];
    } else if (argument == "--request-stdin") {
      request_from_stdin = true;
    }
  }

  if (request_from_stdin) {
    // Read the whole of stdin.  This is the reliable channel for UTF-8 on Windows: it is a
    // byte stream, so no code page is involved.
    std::string collected;
    char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
      collected.append(buffer, count);
    }
    request_json = std::move(collected);
  }

  if (!request_file.empty()) {
    const auto bytes = ccs::adapters::win32::read_file(request_file);
    if (!bytes.ok()) {
      std::fprintf(stderr, "error: cannot read request file: %s\n",
                   bytes.error().message.c_str());
      return 2;
    }
    request_json.assign(bytes->begin(), bytes->end());
    // Strip a UTF-8 BOM if the writer added one.
    if (request_json.size() >= 3 && static_cast<unsigned char>(request_json[0]) == 0xEF &&
        static_cast<unsigned char>(request_json[1]) == 0xBB &&
        static_cast<unsigned char>(request_json[2]) == 0xBF) {
      request_json.erase(0, 3);
    }
  }

  // Only the request is required here; assets may arrive inside it, which is the normal
  // path because a Chinese path cannot survive the ANSI command line.
  if (request_json.empty()) {
    std::fprintf(stderr,
                 "usage: %s [--assets <files...>] "
                 "(--request <json> | --request-file <path> | --request-stdin)\n",
                 argv[0]);
    return 2;
  }

  const Json request = Json::parse(request_json, nullptr, false);
  if (request.is_discarded()) {
    std::fprintf(stderr, "error: request is not valid JSON\n");
    return 2;
  }

  // Asset paths come from the request JSON rather than argv: a repository path containing
  // Chinese characters cannot survive the ANSI command line on Windows.
  if (request.contains("assets") && request["assets"].is_array()) {
    for (const Json& entry : request["assets"]) {
      if (entry.is_string()) {
        assets.push_back(entry.get<std::string>());
      }
    }
  }
  if (assets.empty()) {
    std::fprintf(stderr, "error: no assets supplied (send them in the request JSON)\n");
    return 2;
  }

  // Map the request onto the same recipe the UI produces.
  ccs::core::CollageRecipe recipe;
  recipe.paper = request.value("paper", std::string("A4"));
  if (!ccs::core::parse_orientation(request.value("orientation", std::string("landscape")),
                                    recipe.orientation)) {
    std::fprintf(stderr, "error: bad orientation\n");
    return 2;
  }
  if (!ccs::core::parse_reading_mode(request.value("readingDirection", std::string("japanese")),
                                     recipe.reading_mode)) {
    std::fprintf(stderr, "error: bad readingDirection\n");
    return 2;
  }
  if (!ccs::core::parse_base_mode(request.value("baseMode", std::string("自然顺序")),
                                  recipe.base_mode)) {
    std::fprintf(stderr, "error: bad baseMode\n");
    return 2;
  }
  if (!ccs::core::parse_print_order(request.value("printOrder", std::string("正常顺序")),
                                    recipe.print_order)) {
    std::fprintf(stderr, "error: bad printOrder\n");
    return 2;
  }
  recipe.margin = int_field(request, "margin", recipe.margin);
  recipe.spacing = int_field(request, "spacing", recipe.spacing);
  recipe.page_font_size = int_field(request, "pageFontSize", recipe.page_font_size);
  recipe.page_offset_x = int_field(request, "pageOffsetX", recipe.page_offset_x);
  recipe.page_offset_y = int_field(request, "pageOffsetY", recipe.page_offset_y);
  recipe.dpi = int_field(request, "dpi", 300);
  recipe.show_page_num = request.value("showPageNumbers", true);
  recipe.show_guides = false;  // guides are preview-only and must never reach an export

  const std::string output_dir = request.value("outputDir", std::string());
  if (output_dir.empty()) {
    std::fprintf(stderr, "error: outputDir is required\n");
    return 2;
  }
  const auto created = ccs::adapters::win32::create_directories(output_dir);
  if (!created.ok()) {
    std::fprintf(stderr, "error: cannot create output dir: %s\n",
                 created.error().message.c_str());
    return 1;
  }

  // 1. Plan the imposition exactly as the application does.
  const auto imposition = ccs::core::build_imposition(assets, recipe);
  if (!imposition.ok()) {
    std::fprintf(stderr, "error: imposition failed: %s\n",
                 imposition.error().message.c_str());
    return 1;
  }

  ccs::adapters::WicImageDecoder decoder;
  DecoderSource source(decoder);
  ccs::adapters::D2DRenderer renderer;

  // 2. Render each canvas.
  for (std::size_t index = 0; index < imposition->canvases.size(); ++index) {
    const ccs::core::CanvasEntry& canvas = imposition->canvases[index];

    std::vector<ccs::core::AssetSize> sizes;
    for (const ccs::core::LogicalPage& page : canvas.pages) {
      if (page.is_blank()) {
        continue;
      }
      const auto info = decoder.probe(page.asset_id);
      if (!info.ok()) {
        std::fprintf(stderr, "error: probe failed for %s: %s\n", page.asset_id.c_str(),
                     info.error().message.c_str());
        return 1;
      }
      ccs::core::AssetSize size;
      size.asset_id = page.asset_id;
      size.width = info->width;
      size.height = info->height;
      sizes.push_back(size);
    }

    const auto layout = ccs::core::plan_canvas(canvas, recipe, sizes);
    if (!layout.ok()) {
      std::fprintf(stderr, "error: layout failed: %s\n", layout.error().message.c_str());
      return 1;
    }

    ccs::ports::FontRequest font;
    font.path = recipe.font_path;
    font.size_px = layout->font_size_px;
    auto rendered = renderer.render_canvas(*layout, source, font);
    if (!rendered.ok()) {
      std::fprintf(stderr, "error: render failed: %s\n", rendered.error().message.c_str());
      return 1;
    }

    ccs::ports::EncodeOptions encode;
    encode.format = ccs::ports::ImageFormat::kPng;
    encode.dpi = recipe.dpi;
    char name[32];
    std::snprintf(name, sizeof(name), "%03zu.png", index + 1);
    const std::string path = ccs::adapters::win32::join_path(output_dir, name);
    const auto written = ccs::ports::write_image_file(path, rendered->image, encode);
    if (!written.ok()) {
      std::fprintf(stderr, "error: write failed: %s\n", written.error().message.c_str());
      return 1;
    }
    std::printf("%s\n", path.c_str());
  }

  std::printf("rendered %zu canvas(es)\n", imposition->canvases.size());
  return 0;
}
