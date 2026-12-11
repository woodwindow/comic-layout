// Resource probe: repeat render + encode + write and report our own handle and memory use.
//
// tools/measure_resources.py drives this.  Doing the loop in-process is what makes the
// measurement meaningful: a fresh process per iteration would hide any leak, because the
// process exit reclaims everything.
//
// Usage:
//   ccs_resource_probe --iterations N --sample-every K --output DIR --asset a.png [b.png ...]
//
// Emits one line per sample: "SAMPLE {json}" on stdout.
#include <windows.h>
#include <objbase.h>
#include <psapi.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "ccs/adapters/d2d_renderer.h"
#include "ccs/adapters/wic_image_decoder.h"
#include "ccs/adapters/win32_path.h"
#include "ccs/core/imposition.h"
#include "ccs/core/layout.h"
#include "ccs/core/recipe.h"
#include "ccs/ports/image_encode.h"

namespace {

struct Sample {
  int iteration = 0;
  DWORD handles = 0;
  double working_set_mb = 0.0;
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

Sample take_sample(int iteration) {
  Sample sample;
  sample.iteration = iteration;
  // Process handle count: the canonical leak indicator.
  DWORD handle_count = 0;
  if (GetProcessHandleCount(GetCurrentProcess(), &handle_count)) {
    sample.handles = handle_count;
  }
  PROCESS_MEMORY_COUNTERS_EX counters{};
  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                           sizeof(counters))) {
    sample.working_set_mb = static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
  }
  return sample;
}

void print_sample(const Sample& sample) {
  std::printf("SAMPLE {\"iteration\": %d, \"handles\": %lu, \"workingSetMb\": %.3f}\n",
              sample.iteration, static_cast<unsigned long>(sample.handles),
              sample.working_set_mb);
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
  int iterations = 10;
  int sample_every = 2;
  std::string output_dir;
  std::vector<std::string> assets;
  bool read_config_from_stdin = false;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--iterations" && i + 1 < argc) {
      iterations = std::atoi(argv[++i]);
    } else if (argument == "--sample-every" && i + 1 < argc) {
      sample_every = std::atoi(argv[++i]);
    } else if (argument == "--output" && i + 1 < argc) {
      output_dir = argv[++i];
    } else if (argument == "--asset" && i + 1 < argc) {
      while (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
        assets.emplace_back(argv[++i]);
      }
    } else if (argument == "--stdin-config") {
      read_config_from_stdin = true;
    }
  }

  // A repository path containing Chinese cannot survive the ANSI command line, so the
  // normal channel is stdin: a byte stream carries UTF-8 unchanged.  Format, one line each:
  //   iterations N
  //   sample-every K
  //   output <path>
  //   asset <path>
  if (read_config_from_stdin) {
    std::string line;
    int character = 0;
    while ((character = std::fgetc(stdin)) != EOF) {
      if (character == '\n') {
        if (!line.empty() && line.back() == '\r') {
          line.pop_back();
        }
        if (line.rfind("iterations ", 0) == 0) {
          iterations = std::atoi(line.c_str() + 11);
        } else if (line.rfind("sample-every ", 0) == 0) {
          sample_every = std::atoi(line.c_str() + 13);
        } else if (line.rfind("output ", 0) == 0) {
          output_dir = line.substr(7);
        } else if (line.rfind("asset ", 0) == 0) {
          assets.push_back(line.substr(6));
        }
        line.clear();
      } else {
        line.push_back(static_cast<char>(character));
      }
    }
    if (!line.empty()) {
      if (line.rfind("asset ", 0) == 0) {
        assets.push_back(line.substr(6));
      } else if (line.rfind("output ", 0) == 0) {
        output_dir = line.substr(7);
      }
    }
  }

  if (assets.empty() || output_dir.empty()) {
    std::fprintf(stderr,
                 "usage: %s [--iterations N] [--sample-every K] --output DIR "
                 "--asset a.png ...\n"
                 "   or: %s --stdin-config   (UTF-8 config lines on stdin)\n",
                 argv[0], argv[0]);
    return 2;
  }
  if (sample_every < 1) {
    sample_every = 1;
  }

  // COM once for the process; the adapters deliberately never uninitialise it.
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  ccs::core::CollageRecipe recipe;
  recipe.paper = "A4";
  recipe.orientation = ccs::core::Orientation::kLandscape;
  recipe.reading_mode = ccs::core::ReadingMode::kChinese;
  recipe.margin = 80;
  recipe.spacing = 60;
  recipe.show_page_num = true;

  ccs::adapters::WicImageDecoder decoder;
  DecoderSource source(decoder);
  ccs::adapters::D2DRenderer renderer;

  // Warm-up sample before any work, so the first delta is visible.
  print_sample(take_sample(0));

  for (int iteration = 1; iteration <= iterations; ++iteration) {
    // A fresh plan every iteration: this is what repeated parameter changes do, and it is
    // where a leaked plan or cached bitmap would show up.
    const auto imposition = ccs::core::build_imposition(assets, recipe);
    if (!imposition.ok()) {
      std::fprintf(stderr, "error: imposition failed: %s\n",
                   imposition.error().message.c_str());
      return 1;
    }

    for (std::size_t index = 0; index < imposition->canvases.size(); ++index) {
      const ccs::core::CanvasEntry& canvas = imposition->canvases[index];
      std::vector<ccs::core::AssetSize> sizes;
      for (const ccs::core::LogicalPage& page : canvas.pages) {
        if (page.is_blank()) {
          continue;
        }
        const auto info = decoder.probe(page.asset_id);
        if (!info.ok()) {
          std::fprintf(stderr, "error: probe failed: %s\n", info.error().message.c_str());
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
      font.size_px = layout->font_size_px;
      auto rendered = renderer.render_canvas(*layout, source, font);
      if (!rendered.ok()) {
        std::fprintf(stderr, "error: render failed: %s\n", rendered.error().message.c_str());
        return 1;
      }

      ccs::ports::EncodeOptions encode;
      encode.format = ccs::ports::ImageFormat::kPng;
      encode.dpi = recipe.dpi;
      char name[64];
      std::snprintf(name, sizeof(name), "iter%03d_canvas%03zu.png", iteration, index);
      const std::string path = ccs::adapters::win32::join_path(output_dir, name);
      const auto written = ccs::ports::write_image_file(path, rendered->image, encode);
      if (!written.ok()) {
        std::fprintf(stderr, "error: write failed: %s\n", written.error().message.c_str());
        return 1;
      }
      // Reclaim the previous output so the probe measures the engine, not an ever-growing
      // output directory.
      if (iteration > 1) {
        char previous[64];
        std::snprintf(previous, sizeof(previous), "iter%03d_canvas%03zu.png", iteration - 1,
                      index);
        (void)ccs::adapters::win32::remove_file(
            ccs::adapters::win32::join_path(output_dir, previous));
      }
    }

    if (iteration % sample_every == 0 || iteration == iterations) {
      print_sample(take_sample(iteration));
    }
  }

  // Clean the last iteration's output so repeated runs start clean.
  const auto entries = ccs::adapters::win32::list_directory_entries(output_dir);
  if (entries.ok()) {
    for (const std::string& name : *entries) {
      if (name.rfind("iter", 0) == 0) {
        (void)ccs::adapters::win32::remove_file(
            ccs::adapters::win32::join_path(output_dir, name));
      }
    }
  }

  std::printf("probe complete\n");
  return 0;
}
