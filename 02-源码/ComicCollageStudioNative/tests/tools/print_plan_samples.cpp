#include <cstdio>
#include <string>
#include <vector>

#include "ccs/app/print_plan.h"
#include "ccs/core/imposition.h"
#include "nlohmann/json.hpp"

int main() {
  using namespace ccs::core;
  using Json = nlohmann::json;
  Json result = Json::array();
  for (const bool landscape : {true, false}) {
    for (const auto direction : {ReadingMode::kChinese, ReadingMode::kJapanese}) {
      CollageRecipe recipe;
      recipe.imposition_version = ImpositionVersion::kCorrected;
      recipe.base_mode = BaseMode::kSaddleStitch;
      recipe.orientation = landscape ? Orientation::kLandscape : Orientation::kPortrait;
      recipe.reading_mode = direction;
      recipe.sheets_per_group = landscape ? 3 : 1;
      const int count = landscape ? 5 : 8;
      std::vector<std::string> assets;
      for (int i = 1; i <= count; ++i) {
        assets.push_back("source-" + std::to_string(i) + ".png");
      }
      const auto plan = build_imposition(assets, recipe);
      if (!plan.ok()) {
        std::fprintf(stderr, "%s\n", plan.error().message.c_str());
        return 1;
      }
      Json sample = ccs::app::print_plan_json(*plan, recipe, assets.size());
      sample["sample"] = std::string(orientation_name(recipe.orientation)) + "-" +
                         reading_mode_name(recipe.reading_mode);
      sample["versionComparison"] = ccs::app::compare_print_versions(assets, *plan, recipe, {});
      result.push_back(std::move(sample));
    }
  }
  std::puts(result.dump(2).c_str());
}
