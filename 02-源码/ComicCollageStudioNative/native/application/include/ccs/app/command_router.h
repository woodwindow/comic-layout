// Command router: maps protocol requests onto application services.
//
// This is the only place that knows both the wire format and the services, so it is where
// every request is validated before anything touches the filesystem.  The rules the docs
// require:
//
//   * only the defined business operations are reachable -- there is no reflection, no
//     command execution and no arbitrary path API;
//   * every path must come from a directory grant the host issued, never straight from the
//     page, so a compromised renderer cannot read or write anywhere it likes;
//   * long operations return a jobId immediately and report progress through events;
//     nothing blocks the UI thread.
#ifndef CCS_APP_COMMAND_ROUTER_H_
#define CCS_APP_COMMAND_ROUTER_H_

#include <map>
#include <memory>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "ccs/app/asset_services.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/file_output_service.h"
#include "ccs/app/export_services.h"
#include "ccs/app/job_manager.h"
#include "ccs/app/preview_store.h"
#include "ccs/core/asset_scan.h"
#include "ccs/core/imposition.h"
#include "ccs/core/paper.h"
#include "ccs/core/recipe.h"
#include "ccs/core/result.h"
#include "nlohmann/json.hpp"

namespace ccs::app {

using Json = nlohmann::json;

// A directory the user authorised through a native dialog.  Paths never travel from the
// page directly: it may only name a grant id.
struct Grant {
  std::string grant_id;
  std::string utf8_path;
  std::string purpose;  // "input" | "output"
};

// Emitted for every job state change; the host marshals this onto the UI thread.
using EventSink = std::function<void(const Json& event)>;

// Shows a native folder picker.  Supplied by the host, because only it owns the HWND and
// only it may block the UI thread on a modal dialog.  Returning an empty string means the
// user cancelled.
//
// This is a function pointer interface rather than something the router implements itself:
// the router must never show UI, and the host must never construct paths.
using FolderPicker = std::function<std::string(const std::string& purpose)>;

// Shows a native file picker. `save` selects the save dialog; empty means cancelled.
using FilePicker = std::function<std::string(const std::string& purpose, bool save)>;

// A dialog request that the host must answer later.
//
// WebView2's WebMessageReceived callback must return promptly and must not start a nested
// modal message loop: Microsoft's threading-model guidance is explicit that the controller
// lives on an STA thread with a message pump, and re-entering it from inside its own
// callback is how controllers get used after they are released. A folder or file dialog
// pumps messages, so calling one inline would do exactly that.
//
// So the request is split: begin_dialog() decides what to do without showing anything, and
// finish_dialog() completes it once the host has a path. The original requestId is carried
// through, so the page's pending promise resolves normally.
struct DeferredDialog {
  enum class Kind : std::uint8_t {
    kNone,
    kDirectory,
    kFile,
  };

  Kind kind = Kind::kNone;
  std::string request_id;
  std::string purpose;
  // File dialogs only: the save dialog asks for a name instead of an existing file.
  bool save = false;
  // Set when the request was answered immediately (validation error, no picker, cancel).
  std::string immediate_response;

  [[nodiscard]] bool deferred() const { return kind != Kind::kNone; }
};

// A file reference the page obtained from a native dialog. The page never names a path on
// its own; every file it uses (a PDF to convert, a cover region image, a project) arrives
// as one of these opaque ids.
struct FileGrant {
  std::string file_id;
  std::string utf8_path;
  std::string purpose;
};

class CommandRouter {
 public:
  // `picker` is optional: without it the router reports existing grants but cannot open a
  // dialog, which is what tests and a headless host need.
  CommandRouter(std::shared_ptr<JobManager> jobs, EventSink sink,
                FolderPicker picker = FolderPicker{}, FilePicker file_picker = FilePicker{});
  ~CommandRouter();

  CommandRouter(const CommandRouter&) = delete;
  CommandRouter& operator=(const CommandRouter&) = delete;

  // Hand dialogs to the host instead of calling a synchronous picker. The host sets this
  // and then drives begin/finish; tests leave it off and use the synchronous pickers.
  void set_defer_dialogs(bool defer) { defer_dialogs_ = defer; }

  void set_directory_opener(std::function<bool(const std::string&)> opener) {
    directory_opener_ = std::move(opener);
  }

  // Handle `dialogs.selectDirectory` / `dialogs.selectFiles` without showing UI.
  [[nodiscard]] DeferredDialog begin_dialog(const std::string& request_json);

  // Complete a deferred dialog request. `chosen_path` empty means the user cancelled.
  // Returns the response JSON to send to the page.
  [[nodiscard]] std::string finish_dialog(const DeferredDialog& dialog,
                                          const std::string& chosen_path);

  // Register a file the user picked through a native dialog, returning its opaque id.
  [[nodiscard]] core::Result<FileGrant> add_file_grant(const std::string& utf8_path,
                                                        const std::string& purpose);

  // Resolve a file id issued by add_file_grant, refusing unknown ids.
  //
  // Public because the host's resource handler and the tests both need to prove that a page
  // can only ever name a file the user authorised. The directory equivalent stays private
  // because no caller outside the router needs it.
  [[nodiscard]] core::Result<std::string> resolve_file_grant(const std::string& file_id) const;

  // Serve a preview the page asked for by URL. The host calls this from its resource
  // handler; the page never names a path, only an opaque id (03 §5 forbids directory
  // mapping and arbitrary URL proxying).
  [[nodiscard]] bool fetch_preview(const std::string& url_or_path,
                                   std::vector<std::uint8_t>& bytes,
                                   std::string& mime_type);

  // Release cached previews. Called when a project closes (02 §5: 关闭项目释放引用).
  void clear_previews();

  // Register a directory the user picked.  Returns the opaque id the page must use.
  [[nodiscard]] core::Result<Grant> add_grant(const std::string& utf8_path,
                                              const std::string& purpose);

  // Handle one parsed request.  Returns the JSON response body.  Must be fast: any work
  // that can take more than a few milliseconds becomes a job.
  [[nodiscard]] std::string handle(const std::string& request_json);

  // Methods the router implements, for the capability report and the UI's feature list.
  [[nodiscard]] static std::vector<std::string> supported_methods();

 private:
  [[nodiscard]] Json dispatch(const std::string& method, const Json& params);

  // --- individual methods
  [[nodiscard]] Json app_initialize(const Json& params);
  [[nodiscard]] Json dialogs_select_directory(const Json& params);
  [[nodiscard]] Json dialogs_select_files(const Json& params);
  // Read-only grant listing.  Separate from dialogs.selectDirectory because that one shows
  // a modal folder dialog when a picker is installed, so using it to merely enumerate
  // existing grants would pop a dialog from a button that says "load the authorised
  // directory" -- observed as a real UX defect.
  [[nodiscard]] Json grants_list(const Json& params);
  [[nodiscard]] Json shell_open_directory(const Json& params);
  [[nodiscard]] Json files_list(const Json& params);
  [[nodiscard]] Json assets_scan(const Json& params);
  // Directory listing for the final-tidy workspace: candidates are produced by the host,
  // never assembled by the page out of names it typed.
  [[nodiscard]] Json organize_scan(const Json& params);
  // Turn a set of keep/isolate intents into a HOST-OWNED plan the page can only confirm.
  //
  // The page used to send `path + keep` twice -- once for the preview, once for the run --
  // so the two could describe different directories, or a different conflict state. Here
  // the host records what it planned and hands back an opaque plan id; execution must name
  // that id and version, and re-verifies the filesystem against it first.
  [[nodiscard]] Json organize_plan(const Json& params);
  // Read-only preflight for the batch workspace: the book list the native runner will use,
  // the step order, the step contract problems, and each step's real output artefacts.
  [[nodiscard]] Json batch_preflight(const Json& params);
  // Read-only cover preview: the native plan's real geometry plus a real rendered image.
  //
  // The page used to recompute the cover size in TypeScript and show only per-region
  // thumbnails, so "this is the cover" was never shown and the numbers could disagree with
  // the exporter. This renders the SAME plan, downscaled for display, and returns the
  // unscaled pixel/millimetre geometry beside it.
  [[nodiscard]] Json covers_preview(const Json& params);
  // Cover settings from protocol params, shared by the preview and the three exports so the
  // two paths cannot drift.
  [[nodiscard]] core::Result<core::CoverSettings> cover_settings_from_params(const Json& params);
  // Resolve the five region image ids, refusing anything the user did not authorise.
  [[nodiscard]] core::Result<std::vector<CoverInputImage>> cover_images_from_params(
      const Json& params) const;
  [[nodiscard]] Json plans_build_imposition(const Json& params);
  [[nodiscard]] Json plans_build_canvas(const Json& params);
  [[nodiscard]] Json previews_request(const Json& params);
  [[nodiscard]] Json previews_thumbnail(const Json& params);
  [[nodiscard]] Json jobs_start(const Json& params);
  [[nodiscard]] Json jobs_get(const Json& params);
  [[nodiscard]] Json jobs_cancel(const Json& params);
  [[nodiscard]] Json jobs_list(const Json& params);
  [[nodiscard]] Json outputs_preflight(const Json& params);
  [[nodiscard]] Json outputs_recover(const Json& params);
  [[nodiscard]] Json projects_save(const Json& params);
  [[nodiscard]] Json projects_load(const Json& params);
  [[nodiscard]] Json settings_migrate_legacy(const Json& params);

  // Resolve a grant id to a path, refusing unknown ids.
  [[nodiscard]] core::Result<std::string> resolve_grant(const std::string& grant_id) const;

  std::shared_ptr<JobManager> jobs_;
  EventSink sink_;
  FolderPicker picker_;
  FilePicker file_picker_;
  std::function<bool(const std::string&)> directory_opener_;
  bool defer_dialogs_ = false;
  mutable std::mutex grants_mutex_;
  std::map<std::string, Grant> grants_;
  std::uint64_t next_grant_ = 0;
  // File grants, same rule as directory grants: the page names an id, never a path.
  mutable std::mutex files_mutex_;
  std::map<std::string, FileGrant> files_;
  std::uint64_t next_file_ = 0;

  // Cancellation tokens for running jobs, so jobs.cancel can reach them.
  mutable std::mutex cancel_mutex_;

  // Last imposition plan per job, for plans.getPage and previews.request.
  struct PlanCache {
    core::ImpositionResult imposition;
    core::CollageRecipe recipe;
    std::vector<std::string> asset_paths;
    std::vector<ImageSourceStamp> source_stamps;
    // Monotonic version so a stale preview cannot be mistaken for the current plan.
    std::int32_t plan_version = 1;
  };
  mutable std::mutex plan_mutex_;
  // Bounded preview cache. 02 §5 requires previews to travel as URLs rather
  // than Base64 inside JSON, and an unbounded cache would just be a slower leak.
  PreviewStore previews_;
  std::map<std::string, PlanCache> plans_;
  // Monotonic plan counter: two identical plans must NOT share an id, because the caller
  // uses the id to prove the export consumes the exact plan that was previewed.
  std::uint64_t next_plan_ = 0;

  // ---- final tidy: the host owns the confirmed plan ----------------------
  //
  // One entry per preview the user has been shown. Execution names (id, version) and is
  // refused when the entry is gone, the version differs, or the filesystem no longer
  // matches what was planned -- which is exactly the case the page could previously not
  // detect, because it re-sent its own list instead of naming the plan.
  struct OrganizePlanCache {
    OrganizeRequest request;
    OrganizeSummary summary;
    // The candidates and grants this plan was built against, so a different root or target
    // cannot be smuggled in under the same id.
    std::string root_path;
    std::int32_t version = 1;
    // Set once the plan has been consumed, so the same confirm cannot run twice.
    bool consumed = false;
  };
  mutable std::mutex organize_mutex_;
  std::map<std::string, OrganizePlanCache> organize_plans_;
  std::uint64_t next_organize_ = 0;
};

}  // namespace ccs::app

#endif  // CCS_APP_COMMAND_ROUTER_H_
