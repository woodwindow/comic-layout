#ifndef CCS_APP_PRINT_PLAN_H_
#define CCS_APP_PRINT_PLAN_H_

#include <cstddef>
#include <vector>

#include "ccs/core/imposition.h"
#include "nlohmann/json.hpp"

namespace ccs::app {

[[nodiscard]] core::Result<std::vector<core::PageOptions>> parse_page_options(
    const nlohmann::json& value);
[[nodiscard]] nlohmann::json page_options_json(const std::vector<core::PageOptions>& options);
[[nodiscard]] nlohmann::json print_plan_json(const core::ImpositionResult& plan,
                                            const core::CollageRecipe& recipe,
                                            std::size_t source_count);
[[nodiscard]] nlohmann::json compare_print_versions(
    const std::vector<std::string>& asset_ids, const core::ImpositionResult& current,
    const core::CollageRecipe& recipe, const core::ImpositionOptions& options);

}  // namespace ccs::app
#endif  // CCS_APP_PRINT_PLAN_H_
