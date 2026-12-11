// Batch pipeline: typed steps, explicit artifacts, dependency blocking.
//
// This replaces the legacy pipeline's core reliability gap.  The legacy runner picked each
// step's input by scanning the project folder for "the highest numbered two-digit
// directory", so a stale directory from an earlier run silently fed a later step, and a
// failed step did not stop the steps depending on it.
//
// The design here:
//
//   * every step declares its required INPUT TYPE and produced OUTPUT TYPE;
//   * a step receives an ArtifactSet, never a guessed path;
//   * type checking happens BEFORE any work starts, so an impossible pipeline is rejected
//     up front rather than failing halfway;
//   * a failed step blocks its dependents but other books continue (the docs' requirement);
//   * `final` is terminal: it consumes artifacts and produces no further set.
#ifndef CCS_APP_BATCH_PIPELINE_H_
#define CCS_APP_BATCH_PIPELINE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ccs/app/export_services.h"
#include "ccs/app/job_manager.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"

namespace ccs::app {

// The artifact kinds that can flow between steps.  A step that needs an `imageSet` cannot
// be fed a `pdfSet`, and saying so before running is the whole point.
enum class ArtifactType : std::uint8_t {
  kImageSet,       // an ordered list of image files
  kGroupedImageSet,// images split into the legacy a组/b组 subgroups
  kPdfSet,         // one or more PDF files
  kOrganizedSet,   // a terminal, organised result
};

[[nodiscard]] const char* artifact_type_name(ArtifactType type) noexcept;

// The operations the batch pipeline supports, matching the legacy task ids.
enum class BatchOperation : std::uint8_t {
  kSplit,     // "split"
  kComic,     // "comic"
  kPdf,       // "pdf"
  kFinal,     // "final"
  kPdfToImg,  // "pdf_to_img"
};

[[nodiscard]] const char* batch_operation_id(BatchOperation operation) noexcept;
[[nodiscard]] const char* batch_operation_label(BatchOperation operation) noexcept;
[[nodiscard]] bool parse_batch_operation(const std::string& id, BatchOperation& out) noexcept;

// One step definition with its type contract.
struct StepContract {
  BatchOperation operation = BatchOperation::kSplit;
  std::vector<ArtifactType> accepts;
  ArtifactType produces = ArtifactType::kImageSet;
  bool terminal = false;
};

[[nodiscard]] const StepContract& step_contract(BatchOperation operation);

// A concrete step in a user's pipeline.
struct PipelineStep {
  BatchOperation operation = BatchOperation::kSplit;
  // Whether this step's output survives the final tidy.
  bool keep_output = false;
};

// Validation result: the problems found, so the UI can point at the offending step.
struct PipelineValidation {
  bool ok = false;
  std::vector<std::string> problems;
  // True when an intermediary type mismatch requires an explicit cast; currently unused
  // but recorded so the UI can explain a rejection precisely.
  bool type_mismatch = false;
};

// Validate a step list before running: at least one step, `final` only last, and each
// step's accepted type matching what the previous step produced.
[[nodiscard]] PipelineValidation validate_pipeline(
    const std::vector<PipelineStep>& steps,
    core::PrintOrder collage_order = core::PrintOrder::kSinglePage);
[[nodiscard]] ArtifactType pipeline_output_type(BatchOperation operation,
                                                core::PrintOrder collage_order);

// What one step produced.
struct StepResult {
  BatchOperation operation = BatchOperation::kSplit;
  std::string artifact_set_id;
  ArtifactType type = ArtifactType::kImageSet;
  std::vector<std::string> paths;
  bool succeeded = false;
  bool blocked = false;   // skipped because a dependency failed
  std::string error;
  std::vector<std::string> warnings;
};

// The per-book outcome.  A book that failed partway still reports which steps ran.
struct BookResult {
  std::string book_name;
  std::string book_directory;
  std::vector<StepResult> steps;
  bool succeeded = false;
  std::string failure_reason;
};

struct PipelineOptions {
  // Collage recipe for the `comic` step.
  core::CollageRecipe collage;
  // DPI for the `pdf_to_img` step.
  std::int32_t pdf_export_dpi = 300;
  // Batch compatibility: the legacy pipeline padded groups and fell back to natural
  // order instead of failing a book.
  bool batch_compatible = false;
  std::vector<core::PageOptions> page_options;
  // Absent means every book. Each path must name a book in the authorised root.
  std::optional<std::vector<std::string>> book_paths;
};

struct PipelineSummary {
  std::vector<BookResult> books;
  std::int32_t succeeded_books = 0;
  std::int32_t failed_books = 0;
  bool cancelled = false;
  // Books skipped entirely because the batch root was malformed.
  std::vector<std::string> warnings;
};

struct PrintStageCheck {
  std::size_t step_index = 0;
  std::size_t source_count = 0;
  std::optional<core::ImpositionResult> plan;
  core::Error error;
};

struct BookPreflight {
  std::string path;
  std::size_t image_count = 0;
  std::vector<PrintStageCheck> print_stages;
};

[[nodiscard]] core::Result<std::vector<BookPreflight>> preflight_books(
    const std::string& root, const std::vector<PipelineStep>& steps, const PipelineOptions& options);

// Run the pipeline over every book directory under `utf8_batch_root`.
//
// Each book is `${root}/${book}/原文件`, matching the legacy layout.  A book whose
// `原文件` is missing is reported and skipped rather than silently processed.
[[nodiscard]] core::Result<PipelineSummary> run_pipeline(const std::string& utf8_batch_root,
                                                        const std::vector<PipelineStep>& steps,
                                                        const PipelineOptions& options,
                                                        ProgressSink progress,
                                                        const CancelToken& cancel);

// List the book directories under a batch root, for the UI preview.
[[nodiscard]] core::Result<std::vector<std::string>> list_batch_books(
    const std::string& utf8_batch_root);

}  // namespace ccs::app

#endif  // CCS_APP_BATCH_PIPELINE_H_
