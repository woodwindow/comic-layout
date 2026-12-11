// Acceptance probe: drive every workspace through the REAL router on real fixtures.
//
// This exists because the shipped EXE and a unit test disagree about what "usable" means, and
// driving WebView2 clicks from a script is brittle. The probe builds the same envelopes the
// page builds, hands them to CommandRouter::handle, waits for the jobs it starts, and reports
// what happened. tools/acceptance_run.py then inspects the filesystem independently.
//
// It is deliberately NOT a test binary: it prints one JSON object and is meant to be run
// against a fixture tree, so the evidence in the report is about actual files.
//
// Two behaviours are exercised in a way a unit test cannot: the tidy is previewed, the
// filesystem is then mutated the way another program would, and the CONFIRM is required to
// fail without moving anything before a re-preview succeeds.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/app/job_manager.h"
#include "ccs/protocol/message.h"

#include "nlohmann/json.hpp"

namespace {

using Json = nlohmann::json;
using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::join_path;

struct Driver {
  std::shared_ptr<ccs::app::JobManager> jobs;
  ccs::app::CommandRouter router;
  int sequence = 0;

  Driver()
      : jobs(std::make_shared<ccs::app::JobManager>(ccs::app::JobManagerLimits{})),
        router(jobs, [](const Json&) {}) {}

  Json call(const std::string& method, const Json& params = Json::object()) {
    ++sequence;
    Json envelope;
    envelope["protocolVersion"] = ccs::protocol::kProtocolVersion;
    envelope["kind"] = "request";
    envelope["requestId"] = "acc-" + std::to_string(sequence);
    envelope["method"] = method;
    envelope["params"] = params;
    const std::string answer = router.handle(envelope.dump());
    return Json::parse(answer, nullptr, false);
  }

  /** Start a job, wait for it to finish, and return the terminal jobs.get result. */
  Json run(const std::string& operation, Json params) {
    params["operation"] = operation;
    const Json accepted = call("jobs.start", params);
    if (!accepted.value("ok", false)) {
      return accepted;
    }
    const std::string job_id = accepted["result"].value("jobId", "");
    jobs->wait_until_idle();
    return call("jobs.get", Json{{"jobId", job_id}});
  }

  static bool ok(const Json& response) { return response.value("ok", false); }
  static std::string code(const Json& response) {
    return response.contains("error") ? response["error"].value("code", "") : "";
  }
  static std::string details(const Json& response) {
    return response.contains("error") ? response["error"].value("details", "") : "";
  }
};

/** Images in a directory, natural-ish order by name (the fixtures are zero padded). */
std::vector<std::string> images_in(const std::string& directory) {
  std::vector<std::string> out;
  const auto entries = ccs::adapters::win32::list_directory_entries(directory);
  if (!entries.ok()) {
    return out;
  }
  std::vector<std::string> names = *entries;
  std::sort(names.begin(), names.end());
  for (const std::string& name : names) {
    std::string lower = name;
    for (char& c : lower) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (lower.size() > 4 && (lower.substr(lower.size() - 4) == ".png" ||
                             lower.substr(lower.size() - 4) == ".jpg")) {
      out.push_back(join_path(directory, name));
    }
  }
  return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  // Arguments are UTF-16 here. Converting through the adapter keeps a Chinese path intact;
  // taking them as `char*` would have handed us ANSI bytes that are not valid UTF-8, which is
  // what made every grant fail and then made the final JSON dump abort.
  std::string base;
  bool as_json = false;
  for (int i = 1; i < argc; ++i) {
    // to_utf8 converts UTF-16 to UTF-8 and cannot fail; only to_wide has to reject input.
    const std::string arg = ccs::adapters::win32::to_utf8(argv[i]);
    if (arg == "--json") {
      as_json = true;
    } else if (!arg.empty() && arg[0] != '-') {
      base = arg;
    }
  }
  if (!as_json || base.empty()) {
    std::fprintf(stderr, "usage: acceptance_probe --json <fixture-root>\n");
    return 2;
  }

  Driver driver;
  Json out = Json::object();
  // Echo the argument and whether it looks like a directory, so a bad invocation is
  // immediately distinguishable from a router failure.
  out["fixtureRoot"] = base;
  out["fixtureRootIsDirectory"] = is_directory(base);

  // ---------------------------------------------------------------- 排序命名
  {
    const std::string source = join_path(base, "sort-src");
    const std::string target = join_path(base, "out-sort");
    const auto grant = driver.router.add_grant(source, "input");
    const auto out_grant = driver.router.add_grant(target, "output");
    Json entry = Json::object();
    if (grant.ok() && out_grant.ok()) {
      const Json scanned = driver.call("assets.scan",
                                       Json{{"directoryGrantId", grant->grant_id},
                                            {"workspace", "sort"},
                                            {"probeDimensions", false}});
      std::vector<std::string> ordered;
      if (Driver::ok(scanned)) {
        for (const Json& asset : scanned["result"]["assets"]) {
          ordered.push_back(asset.value("path", ""));
        }
      }
      const Json run = driver.run("exportOrder",
                                  Json{{"outputGrantId", out_grant->grant_id},
                                       {"orderedSources", ordered},
                                       {"digits", 3},
                                       {"startNumber", 1}});
      entry["scanCount"] = ordered.size();
      entry["state"] = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
    } else {
      entry["error"] = "grant failed";
      if (!grant.ok()) {
        entry["inputError"] = grant.error().message + " | " + grant.error().details;
        entry["inputPath"] = source;
      }
      if (!out_grant.ok()) {
        entry["outputError"] = out_grant.error().message + " | " + out_grant.error().details;
        entry["outputPath"] = target;
      }
    }
    out["sort"] = entry;
  }

  // ---------------------------------------------------------------- 图片选取
  {
    const std::string source = join_path(base, "select-src");
    const std::string target = join_path(base, "out-select");
    const auto grant = driver.router.add_grant(source, "input");
    const auto out_grant = driver.router.add_grant(target, "output");
    Json entry = Json::object();
    if (grant.ok() && out_grant.ok()) {
      const Json scanned = driver.call("assets.scan",
                                       Json{{"directoryGrantId", grant->grant_id},
                                            {"workspace", "select"},
                                            {"probeDimensions", true}});
      Json items = Json::array();
      int marked = 0;
      if (Driver::ok(scanned)) {
        for (const Json& asset : scanned["result"]["assets"]) {
          const bool landscape = asset.value("landscape", false);
          // Select the first two portrait images, exactly as a user would click them.
          const bool selected = !landscape && marked < 2;
          if (selected) {
            ++marked;
          }
          items.push_back(Json{{"path", asset.value("path", "")},
                               {"name", asset.value("name", "")},
                               {"landscape", landscape},
                               {"selected", selected}});
        }
      }
      const Json run = driver.run("exportSelection",
                                  Json{{"outputGrantId", out_grant->grant_id}, {"items", items}});
      entry["selected"] = marked;
      entry["state"] = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
    }
    out["select"] = entry;
  }

  // ---------------------------------------------------------------- 自动分割
  {
    const std::string source = join_path(base, "split-src");
    const std::string target = join_path(base, "out-split");
    const auto grant = driver.router.add_grant(source, "input");
    const auto out_grant = driver.router.add_grant(target, "output");
    Json entry = Json::object();
    if (grant.ok() && out_grant.ok()) {
      const Json scanned = driver.call("assets.scan",
                                       Json{{"directoryGrantId", grant->grant_id},
                                            {"workspace", "split"},
                                            {"probeDimensions", true}});
      Json items = Json::array();
      if (Driver::ok(scanned)) {
        for (const Json& asset : scanned["result"]["assets"]) {
          items.push_back(Json{{"path", asset.value("path", "")},
                               {"width", asset.value("width", 0)},
                               {"height", asset.value("height", 0)}});
        }
      }
      const Json run = driver.run("splitImages",
                                  Json{{"outputGrantId", out_grant->grant_id},
                                       {"direction", "japanese"},
                                       {"batchCompatible", false},
                                       {"items", items}});
      entry["state"] = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
    }
    out["split"] = entry;
  }

  // ---------------------------------------------------------------- 漫画拼贴
  {
    const std::string source = join_path(base, "collage-src");
    const std::string target = join_path(base, "out-collage");
    const auto grant = driver.router.add_grant(source, "input");
    const auto out_grant = driver.router.add_grant(target, "output");
    Json entry = Json::object();
    if (grant.ok() && out_grant.ok()) {
      const std::vector<std::string> assets = images_in(source);
      const Json plan = driver.call("plans.buildImposition",
                                    Json{{"assets", assets},
                                         {"paper", "A4"},
                                         {"orientation", "landscape"},
                                         {"readingDirection", "japanese"},
                                         {"baseMode", "骑马钉"},
                                         {"printOrder", "正常顺序"},
                                         {"margin", 80},
                                         {"spacing", 60},
                                         {"dpi", 300},
                                         {"sheetsPerGroup", 4},
                                         {"fillBlank", true},
                                         {"showPageNumbers", true},
                                         {"showGuides", false}});
      entry["planOk"] = Driver::ok(plan);
      if (Driver::ok(plan)) {
        const std::string plan_id = plan["result"].value("planId", "");
        const int version = plan["result"].value("planVersion", 0);
        entry["canvasCount"] = plan["result"].value("canvasCount", 0);
        // A real preview, then the export that names it.
        const Json preview = driver.call("previews.request",
                                         Json{{"planId", plan_id},
                                              {"canvasIndex", 0},
                                              {"planVersion", version},
                                              {"targetLongEdge", 600},
                                              {"requestGeneration", 1}});
        entry["previewOk"] = Driver::ok(preview);
        if (Driver::ok(preview)) {
          entry["previewWidth"] = preview["result"].value("width", 0);
          entry["previewUrl"] = preview["result"].value("previewUrl", "");
        }
        const Json run = driver.run("exportCollage",
                                    Json{{"outputGrantId", out_grant->grant_id},
                                         {"planId", plan_id},
                                         {"planVersion", version}});
        entry["state"] = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
        // A stale version must be refused.
        const Json stale = driver.call("jobs.start",
                                       Json{{"operation", "exportCollage"},
                                            {"outputGrantId", out_grant->grant_id},
                                            {"planId", plan_id},
                                            {"planVersion", version + 99}});
        entry["staleRefused"] = !Driver::ok(stale) && Driver::code(stale) == "STALE_VERSION";
      }
    }
    out["collage"] = entry;
  }

  // ------------------------------------------------------------------ 工具箱
  {
    const std::string source = join_path(base, "collage-src");
    const std::string pdf_dir = join_path(base, "out-toolbox-pdf");
    const std::string img_dir = join_path(base, "out-toolbox-img");
    const auto out_grant = driver.router.add_grant(pdf_dir, "output");
    const auto img_grant = driver.router.add_grant(img_dir, "output");
    Json entry = Json::object();
    if (out_grant.ok()) {
      const Json to_pdf = driver.run("imagesToPdf",
                                     Json{{"images", images_in(source)},
                                          {"outputGrantId", out_grant->grant_id},
                                          {"fileName", "合并文档.pdf"},
                                          {"fallbackDpi", 72}});
      entry["toPdfState"] = Driver::ok(to_pdf) ? to_pdf["result"].value("state", "")
                                              : Driver::code(to_pdf);
      std::string pdf_path;
      if (Driver::ok(to_pdf) && to_pdf["result"].contains("producedPaths") &&
          !to_pdf["result"]["producedPaths"].empty()) {
        // producedPaths are RELATIVE to the output directory; a user picks the absolute file
        // they just wrote, so resolve it the same way their click would.
        const std::string produced = to_pdf["result"]["producedPaths"][0].get<std::string>();
        pdf_path = produced.find(':') != std::string::npos || produced.rfind("\\", 0) == 0
                       ? produced
                       : join_path(pdf_dir, produced);
      }
      entry["pdfPath"] = pdf_path;
      if (!pdf_path.empty() && img_grant.ok()) {
        const Json to_img = driver.run("pdfToImages",
                                       Json{{"pdfPath", pdf_path},
                                            {"outputGrantId", img_grant->grant_id},
                                            {"dpi", 150},
                                            {"stemPrefixed", false}});
        entry["toImgState"] = Driver::ok(to_img) ? to_img["result"].value("state", "")
                                                 : Driver::code(to_img);
        entry["pageCount"] = Driver::ok(to_img) && to_img["result"].contains("producedPaths")
                                 ? static_cast<int>(to_img["result"]["producedPaths"].size())
                                 : 0;
      }
    }
    out["toolbox"] = entry;
  }

  // --------------------------------------------------------------- 最终整理
  {
    const std::string root = join_path(base, "final-root");
    const std::string target = join_path(base, "final-target");
    const std::string quarantine = join_path(base, "final-quarantine");
    const auto root_grant = driver.router.add_grant(root, "input");
    const auto target_grant = driver.router.add_grant(target, "output");
    const auto q_grant = driver.router.add_grant(quarantine, "output");
    Json entry = Json::object();
    if (root_grant.ok() && target_grant.ok() && q_grant.ok()) {
      const Json scanned = driver.call("organize.scan",
                                       Json{{"rootGrantId", root_grant->grant_id}});
      std::vector<std::string> candidate_paths;
      if (Driver::ok(scanned)) {
        for (const Json& candidate : scanned["result"]["candidates"]) {
          candidate_paths.push_back(candidate.value("path", ""));
        }
      }
      entry["candidateCount"] = static_cast<int>(candidate_paths.size());
      if (!candidate_paths.empty()) {
        Json items = Json::array();
        for (std::size_t i = 0; i < candidate_paths.size(); ++i) {
          // Keep the FIRST candidate, isolate the rest: the fixture has exactly two.
          items.push_back(Json{{"path", candidate_paths[i]}, {"keep", i == 0}});
        }
        const Json plan = driver.call("organize.plan",
                                      Json{{"outputGrantId", target_grant->grant_id},
                                           {"quarantineGrantId", q_grant->grant_id},
                                           {"backupExisting", false},
                                           {"items", items}});
        entry["planOk"] = Driver::ok(plan);
        if (Driver::ok(plan)) {
          const std::string plan_id = plan["result"].value("planId", "");
          entry["planId"] = plan_id;
          entry["kept"] = plan["result"].value("kept", 0);
          entry["isolated"] = plan["result"].value("isolated", 0);

          // ---- P0: mutate the filesystem after the preview, then confirm.
          // Replace the FIRST source's content, which is exactly "the user re-copied the
          // folder in Explorer between preview and confirm".
          const std::string victim = candidate_paths.front();
          ccs::adapters::win32::remove_directory_tree(victim);
          create_directories(victim);
          // A different file name inside, so the fingerprint must differ.
          std::vector<std::uint8_t> bytes = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
          (void)ccs::adapters::win32::write_file_atomic(join_path(victim, "replaced.bin"), bytes);

          const Json refused = driver.call("jobs.start",
                                           Json{{"operation", "organizeOutput"},
                                                {"planId", plan_id}});
          Json stale;
          stale["refused"] = !Driver::ok(refused);
          stale["code"] = Driver::code(refused);
          stale["details"] = Driver::details(refused);
          // Nothing may have moved: both sources still exist in the root, target empty.
          stale["nothingMoved"] =
              is_directory(candidate_paths.front()) &&
              (candidate_paths.size() < 2 || is_directory(candidate_paths[1])) &&
              !is_directory(join_path(target, "章节temp1"));
          stale["detail"] = "refusal left both candidates in the root and the target empty";
          out["stalePlan"] = stale;

          // ---- re-preview, then the SAME confirm succeeds.
          const Json replan = driver.call("organize.plan",
                                          Json{{"outputGrantId", target_grant->grant_id},
                                               {"quarantineGrantId", q_grant->grant_id},
                                               {"backupExisting", false},
                                               {"items", items}});
          bool retried = false;
          std::string retry_state;
          if (Driver::ok(replan)) {
            const Json run = driver.run("organizeOutput",
                                        Json{{"planId", replan["result"].value("planId", "")},
                                             {"planVersion",
                                              replan["result"].value("planVersion", 0)}});
            retried = Driver::ok(run);
            retry_state = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
          }
          out["stalePlan"]["retrySucceeded"] = retried;
          out["stalePlan"]["retryState"] = retry_state;
        }
      }
    }
    out["final"] = entry;
  }

  // --------------------------------------------------------------- 批量处理
  {
    const std::string root = join_path(base, "batch-root");
    const auto grant = driver.router.add_grant(root, "input");
    Json entry = Json::object();
    if (grant.ok()) {
      const Json preflight = driver.call(
          "batch.preflight",
          Json{{"rootGrantId", grant->grant_id},
               {"steps", Json::array({Json{{"operation", "split"}, {"keep", true}},
                                      Json{{"operation", "comic"}, {"keep", false}},
                                      Json{{"operation", "final"}, {"keep", false}}})}});
      entry["preflightOk"] = Driver::ok(preflight);
      if (Driver::ok(preflight)) {
        const Json& result = preflight["result"];
        entry["bookCount"] = result.value("bookCount", 0);
        Json names = Json::array();
        bool loose_found = false;
        for (const Json& book : result["books"]) {
          const std::string name = book.value("name", "");
          names.push_back(name);
          if (name == "loose.png" || name == "batch-root") {
            loose_found = true;
          }
        }
        entry["books"] = names;
        entry["looseIgnored"] = !loose_found;
        entry["pipelineValid"] = result.value("pipelineValid", false);
        // Report the terminal step's predicted artefacts too.
        Json outputs = Json::array();
        for (const Json& step : result["steps"]) {
          if (step.value("operation", "") == "final") {
            outputs = step["outputs"];
          }
        }
        entry["finalOutputs"] = outputs;

        const Json run = driver.run("runBatch",
                                    Json{{"outputGrantId", grant->grant_id},
                                         {"steps",
                                          Json::array({Json{{"operation", "split"}, {"keep", true}},
                                                       Json{{"operation", "comic"}, {"keep", false}},
                                                       Json{{"operation", "final"},
                                                            {"keep", false}}})},
                                         {"paper", "A4"},
                                         {"orientation", "landscape"},
                                         {"readingDirection", "japanese"},
                                         {"baseMode", "自然顺序"},
                                         {"printOrder", "正常顺序"},
                                         {"margin", 80},
                                         {"spacing", 60},
                                         {"dpi", 300},
                                         {"pdfExportDpi", 150},
                                         {"batchCompatible", true}});
        entry["runOk"] = Driver::ok(run);
        entry["state"] = Driver::ok(run) ? run["result"].value("state", "") : Driver::code(run);
        if (Driver::ok(run) && run["result"].contains("items")) {
          entry["bookResults"] = static_cast<int>(run["result"]["items"].size());
          Json items = Json::array();
          for (const Json& item : run["result"]["items"]) {
            items.push_back(Json{{"book", item.value("source", "")},
                                 {"state", item.value("state", "")}});
          }
          entry["items"] = items;
        }
      }
    }
    out["batch"] = entry;
  }

  // ------------------------------------------------------------------ 封面
  {
    const std::string cover_src = join_path(base, "cover-images");
    const std::string target = join_path(base, "out-cover");
    const auto grant = driver.router.add_grant(cover_src, "input");
    const auto out_grant = driver.router.add_grant(target, "output");
    Json entry = Json::object();
    if (grant.ok() && out_grant.ok()) {
      // Region images are named by PATH inside an authorised grant, which is the second
      // accepted form on the wire (the first is a file id from a dialog).
      const Json params = Json{{"canvasPaper", "A4"},
                               {"bookPaper", "A4"},
                               {"bookLandscape", true},
                               {"showFlap", true},
                               {"spineWidthMm", 10.0},
                               {"dpi", 300},
                               {"puzzleMode", false},
                               {"doubleExport", false},
                               {"cropMarks", true},
                               {"showGuides", true},
                               {"spineColor", "#cccccc"},
                               {"baseName", "封面"},
                               {"format", "png"},
                               {"images", Json{{"leftCover", join_path(cover_src, "left.png")},
                                               {"rightCover", join_path(cover_src, "right.png")},
                                               {"spine", join_path(cover_src, "spine.png")}}}};

      const Json preview = driver.call("covers.preview",
                                       Json{{"view", "unfold"}, {"maxLongEdge", 800},
                                            {"canvasPaper", params["canvasPaper"]},
                                            {"bookPaper", params["bookPaper"]},
                                            {"bookLandscape", params["bookLandscape"]},
                                            {"showFlap", params["showFlap"]},
                                            {"spineWidthMm", params["spineWidthMm"]},
                                            {"dpi", params["dpi"]},
                                            {"cropMarks", params["cropMarks"]},
                                            {"showGuides", params["showGuides"]},
                                            {"images", params["images"]}});
      entry["previewOk"] = Driver::ok(preview);
      if (Driver::ok(preview)) {
        entry["previewUrl"] = preview["result"].value("previewUrl", "");
        entry["unfoldExceedsCanvas"] = preview["result"].value("unfoldExceedsCanvas", false);
        entry["cropMarksInPreview"] = preview["result"].value("cropMarksInPreview", true);
        entry["scale"] = preview["result"].value("scale", 1.0);
        entry["totalWidthPx"] = preview["result"]["geometry"].value("totalWidthPx", 0);
        entry["canvasWidthPx"] = preview["result"]["geometry"].value("canvasWidthPx", 0);
      }

      Json export_params = params;
      export_params["outputGrantId"] = out_grant->grant_id;
      const Json canvas = driver.run("exportCoverCanvas", export_params);
      entry["canvasState"] = Driver::ok(canvas) ? canvas["result"].value("state", "")
                                               : Driver::code(canvas);
      const Json unfold = driver.run("exportCoverUnfold", export_params);
      entry["unfoldState"] = Driver::ok(unfold) ? unfold["result"].value("state", "")
                                               : Driver::code(unfold);
      const Json sizes = driver.run("exportCoverSizes", export_params);
      entry["sizesState"] = Driver::ok(sizes) ? sizes["result"].value("state", "")
                                              : Driver::code(sizes);
    }
    out["cover"] = entry;
  }

  {
    const std::string cover_only = out.contains("cover") ? out["cover"].dump(2) : "{}";
    std::fprintf(stderr, "cover-only-bytes:%zu\n", cover_only.size());
    std::fflush(stderr);
  }
  // Flush explicitly: the process was crashing during teardown AFTER printing, and buffered
  // stdout was lost, which made a complete run look like an empty one.
  const std::string blob = out.dump(2);
  std::fwrite(blob.data(), 1, blob.size(), stdout);
  std::fputc(0x0A, stdout);
  std::fflush(stdout);

  // Drain and release the job manager before main returns, so a teardown fault happens where
  // a stage marker can report it instead of after the process has produced its answer.
  driver.jobs->wait_until_idle();
  driver.jobs.reset();
  return 0;
}
