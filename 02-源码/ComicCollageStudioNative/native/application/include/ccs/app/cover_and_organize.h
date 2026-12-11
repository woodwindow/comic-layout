// Cover export and output organisation.
//
// Both were the remaining unimplemented operations.  The cover work reuses the already
// verified CoverPlanner (288 golden cases), so it is mostly compositing; the organisation
// work is the "final tidy" step, which the docs require to move or isolate rather than
// permanently delete user data.
#ifndef CCS_APP_COVER_AND_ORGANIZE_H_
#define CCS_APP_COVER_AND_ORGANIZE_H_

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ccs/app/export_services.h"
#include "ccs/app/job_manager.h"
#include "ccs/core/cover.h"
#include "ccs/core/result.h"

namespace ccs::app {

// One supplied cover image.
struct CoverInputImage {
  core::CoverRegion region = core::CoverRegion::kLeftCover;
  std::string utf8_path;  // empty when the region has no image
};

// Which artefact to write.
enum class CoverOutput : std::uint8_t {
  // The canvas as the user sees it (window onto the unfold).
  kCanvas,
  // The full unfold image, at its natural size, never shrunk to fit.
  kUnfold,
  // The region size report as text.
  kSizes,
};

struct CoverExportRequest {
  core::CoverSettings settings;
  std::vector<CoverInputImage> images;
  std::string utf8_output_dir;
  CoverOutput output = CoverOutput::kCanvas;
  // Base name for the produced files, without extension.
  std::string base_name = "封面";
  // JPEG flattens onto white; PNG keeps alpha.
  bool jpeg = false;
};

struct CoverExportSummary {
  ExportSummary summary;
  // The size report text, also written to disk for kSizes.
  std::string sizes_text;
  std::int32_t page_count = 0;
};

[[nodiscard]] core::Result<CoverExportSummary> export_cover(const CoverExportRequest& request,
                                                           ProgressSink progress,
                                                           const CancelToken& cancel);

// A read-only cover preview: the real geometry plus a real (downscaled) render.
//
// The page used to show only per-region thumbnails and recompute the size numbers in
// TypeScript, so "this is what the cover looks like" was never actually shown and the
// numbers could disagree with the native planner. This renders the SAME plan the export
// uses -- same flap/spine arithmetic, same contain-fit placement, same canvas windowing --
// at a reduced scale for display, and returns the unscaled geometry alongside it.
//
// The preview never paints: reference guides are drawn only when `settings.show_guides`
// is set, and crop marks are never baked into a preview (they are an output artifact).
struct CoverPreview {
  // The exact pixels/mm the exported artifacts would have.
  core::CoverPixelGeometry geometry;
  // The preview image (PNG) and its size, which is scaled for display only.
  std::vector<std::uint8_t> png;
  std::int32_t width = 0;
  std::int32_t height = 0;
  // Scale applied to the composite for the preview, so the page can say so honestly.
  double scale = 1.0;
  // Whether the full unfold is wider than the canvas (the wrap case the docs stress).
  bool unfold_exceeds_canvas = false;
  std::int32_t page_count = 0;
  std::int32_t unfold_width = 0;
  std::int32_t unfold_height = 0;
  // Full-resolution coordinates inside the unfolded image.
  std::vector<std::pair<core::CoverRegion, core::PixelRect>> unfold_regions;
  std::vector<std::vector<core::PixelRect>> unfold_windows;
};

// Declared after CoverOutput: the preview can render either the unfold or the canvas window.
[[nodiscard]] core::Result<CoverPreview> render_cover_preview(
    const core::CoverSettings& settings, const std::vector<CoverInputImage>& images,
    CoverOutput which, std::int32_t max_long_edge, std::int32_t page_index = 0);

// ---- final tidy ----------------------------------------------------------

// How the user wants a candidate directory handled.
enum class OrganizeAction : std::uint8_t {
  // Keep it: move into the target directory under its own name.
  kKeep,
  // Do not keep it: move it into the quarantine directory instead of deleting.
  kIsolate,
};

// One candidate directory found by scanning the chosen root.
//
// The legacy program listed these itself (FinalPage.scan): every first-level directory
// whose name contains "temp", case-insensitively, in natural order. The id is what the page
// refers to afterwards, so the page never assembles a path from text it typed.
struct OrganizeCandidate {
  std::string candidate_id;
  std::string display_name;
  std::string utf8_path;
  // File/directory counts, so the user can see the size of what they are about to move.
  std::uint64_t file_count = 0;
  std::uint64_t directory_count = 0;
  std::uint64_t total_bytes = 0;
};

[[nodiscard]] core::Result<std::vector<OrganizeCandidate>> scan_organize_candidates(
    const std::string& utf8_root);

struct OrganizeItem {
  std::string utf8_path;
  OrganizeAction action = OrganizeAction::kKeep;
};

struct OrganizeRequest {
  std::vector<OrganizeItem> items;
  std::string utf8_target_dir;
  // Where non-kept items go.  They are MOVED here, never deleted: the docs forbid
  // permanently destroying user source data during tidy.
  std::string utf8_quarantine_dir;
  // Move into the target even when a same-named entry is already there, by backing the
  // existing entry up first. False means the item is reported as a conflict and skipped.
  bool backup_existing = false;
};

// Terminal state of one item.
enum class OrganizeState : std::uint8_t {
  // Moved successfully.
  kDone,
  // Skipped without touching the filesystem (conflict, missing source, unsafe nesting).
  kSkipped,
  // Attempted and failed; the source is still in place.
  kFailed,
  // Planned but never attempted because the run was cancelled first.
  kNotAttempted,
};

[[nodiscard]] const char* organize_state_name(OrganizeState state) noexcept;

struct OrganizeOperation {
  std::string source;
  std::string destination;
  std::string action;   // "keep" | "isolate"
  bool performed = false;
  // Kept for the existing callers: the reason an item failed or was skipped.
  std::string error;
  OrganizeState state = OrganizeState::kNotAttempted;
  // Relative-to-nothing absolute path under which the pre-existing target entry was
  // preserved, when a backup was made.
  std::string backup_path;
  // How the move was carried out: "rename" (same volume) or "copy+verify" (cross volume).
  std::string method;
  // Content fingerprint of the source directory AT PLAN TIME.
  //
  // This is what binds an executed tidy to the plan the user actually confirmed. The page
  // used to send `path + keep` twice -- once for the preview and once for the run -- so a
  // directory replaced between the two was moved according to the preview of a different
  // directory, and a target created in the meantime silently turned a planned move into a
  // skip. Recording the fingerprint makes "the plan is stale" a checkable fact rather than
  // an assumption.
  std::string source_fingerprint;
};

// Fingerprint of one directory tree: relative path, size and modification time of every
// entry, folded into a 64-bit FNV-1a hash and rendered as hex.
//
// Reparse points are not followed (they are refused by the planner anyway), so the value
// cannot be made to match by redirecting a link. Two trees that differ in any file name,
// size or timestamp produce different fingerprints.
[[nodiscard]] core::Result<std::string> directory_fingerprint(const std::string& utf8_path);

struct OrganizeSummary {
  std::vector<OrganizeOperation> operations;
  std::int32_t kept = 0;
  std::int32_t isolated = 0;
  std::int32_t done = 0;
  std::int32_t skipped = 0;
  std::int32_t failed = 0;
  std::int32_t not_attempted = 0;
  bool cancelled = false;
  std::vector<std::string> warnings;
};

// Plan the tidy without touching the filesystem, so the UI can show what would happen.
[[nodiscard]] core::Result<OrganizeSummary> plan_organize(const OrganizeRequest& request,
                                                          bool include_all_skipped = false);

// Re-derive the plan now and report every way it no longer matches `confirmed`.
//
// The caller (the router) stores the confirmed plan and refuses to execute when this
// returns changes, so a source that was replaced, or a target entry that appeared after
// the preview, stops the run instead of silently moving something else or silently
// skipping. Comparison is per source directory: fingerprint, destination, backup target
// and whether the item is still executable.
struct OrganizePlanDrift {
  bool ok = true;
  // One human-readable sentence per difference, naming the directory involved.
  std::vector<std::string> changes;
};

[[nodiscard]] OrganizePlanDrift verify_organize_plan(const OrganizeRequest& request,
                                                     const OrganizeSummary& confirmed);

// Execute the plan.  Each operation is recorded individually; a partial failure leaves the
// already-completed moves in place and reports exactly which ones happened.
//
// Never reports success for a run that had failures or was cancelled: the caller maps the
// summary to a job state (see job_state_for_organize).
[[nodiscard]] core::Result<OrganizeSummary> execute_organize(const OrganizeRequest& request,
                                                            ProgressSink progress,
                                                            const CancelToken& cancel);

// The job state a finished organise run actually deserves (succeeded/partial/cancelled/
// failed). Recorded as a function so the router and the tests agree on the rule.
[[nodiscard]] JobState job_state_for_organize(const OrganizeSummary& summary);

}  // namespace ccs::app

#endif  // CCS_APP_COVER_AND_ORGANIZE_H_
