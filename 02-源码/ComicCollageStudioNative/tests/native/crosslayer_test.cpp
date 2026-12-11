// Cross-layer behaviour that the review found missing (06 §3 R1/R2/R3).
//
// These are the checks that would have caught the four P0 blockers, written to fail if the
// wiring regresses:
//
//   * the deferred dialog protocol: begin_dialog must answer WITHOUT opening anything, and
//     finish_dialog must produce the response for the ORIGINAL requestId. This is the
//     contract that lets the host avoid a nested modal loop inside WebMessageReceived.
//   * plan identity: two plans over the same assets and recipe must NOT share an id, and an
//     export must refuse a stale plan version.
//   * file grants: the page can only name a file id the host issued.
//   * tidy: scan -> plan -> execute, with per-item states and honest job states.
//   * preview fetching by the URL the host itself produced.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/job_manager.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"
#include "test.h"
#include "test_fs.h"

using ccs::app::CommandRouter;
using ccs::app::DeferredDialog;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;
using ccs::app::JobState;
using ccs::app::OrganizeAction;
using ccs::app::OrganizeItem;
using ccs::app::OrganizeRequest;
using ccs::app::OrganizeState;
using ccs::app::job_state_for_organize;
using ccs::app::plan_organize;
using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;

namespace {

using Json = nlohmann::json;

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/crosslayer_test"; }

bool ensure_root() {
  static bool done = false;
  if (!done) {
    remove_directory_tree(test_root());
    create_directories(test_root());
    done = true;
  }
  return is_directory(test_root());
}

/** Write a tiny valid PNG of the requested size, through the real encoder. */
void write_png(const std::string& dir, const std::string& name, int width, int height,
               std::uint8_t shade = 90) {
  const std::string path = join_path(dir, name);
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.resize(image.byte_size(), shade);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  const auto written = ccs::ports::write_image_file(path, image, options);
  CHECK(written.ok());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

struct Harness {
  Harness() : jobs(std::make_shared<JobManager>(JobManagerLimits{})) {}

  Json call(const std::string& method, const Json& params = Json::object()) {
    ++sequence;
    Json request;
    request["protocolVersion"] = ccs::protocol::kProtocolVersion;
    request["kind"] = "request";
    request["requestId"] = "req-" + std::to_string(sequence);
    request["method"] = method;
    request["params"] = params;
    const std::string answer = router.handle(request.dump());
    return Json::parse(answer, nullptr, false);
  }

  std::string raw(const std::string& method, const Json& params = Json::object()) {
    ++sequence;
    Json request;
    request["protocolVersion"] = ccs::protocol::kProtocolVersion;
    request["kind"] = "request";
    request["requestId"] = "req-" + std::to_string(sequence);
    request["method"] = method;
    request["params"] = params;
    return router.handle(request.dump());
  }

  static bool ok(const Json& response) { return response.value("ok", false); }

  static std::string error_code(const Json& response) {
    if (!response.contains("error")) {
      return {};
    }
    return response["error"].value("code", "");
  }

  std::shared_ptr<JobManager> jobs;
  CommandRouter router{jobs, [](const Json&) {}};
  int sequence = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// Deferred dialogs
// ---------------------------------------------------------------------------

TEST_CASE("begin_dialog defers a directory request without opening anything") {
  ensure_root();
  const std::string dir = make_dir("deferred_dir");
  Harness harness;
  // The router is given a picker that would count a call; begin_dialog must not use it.
  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  int picker_calls = 0;
  CommandRouter router(jobs, [](const Json&) {},
                       [&picker_calls, dir](const std::string&) -> std::string {
                         ++picker_calls;
                         return dir;
                       });
  router.set_defer_dialogs(true);

  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-dialog-1"},
               {"method", "dialogs.selectDirectory"},
               {"params", Json{{"purpose", "output"}}}};
  const DeferredDialog dialog = router.begin_dialog(request.dump());

  // The whole point: decided, not shown.
  CHECK(dialog.deferred());
  CHECK(dialog.kind == DeferredDialog::Kind::kDirectory);
  CHECK_EQ(picker_calls, 0);
  CHECK_EQ(dialog.request_id, std::string("req-dialog-1"));
  CHECK_EQ(dialog.purpose, std::string("output"));
  CHECK(dialog.immediate_response.empty());

  // Finishing produces a response for the SAME requestId -- that is what keeps the page's
  // pending promise resolvable after the dialog closes.
  const std::string answer = router.finish_dialog(dialog, dir);
  const Json parsed = Json::parse(answer, nullptr, false);
  CHECK(parsed.value("ok", false));
  CHECK_EQ(parsed.value("requestId", ""), std::string("req-dialog-1"));
  CHECK_EQ(parsed["result"].value("cancelled", true), false);
  CHECK(parsed["result"].contains("grant"));
  CHECK_EQ(parsed["result"]["grant"].value("purpose", ""), std::string("output"));
  // Still no picker call: the host supplied the path, not the router.
  CHECK_EQ(picker_calls, 0);
}

TEST_CASE("finishing a cancelled dialog answers without granting anything") {
  Harness harness;
  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-cancel"},
               {"method", "dialogs.selectDirectory"},
               {"params", Json{{"purpose", "input"}}}};
  const DeferredDialog dialog = harness.router.begin_dialog(request.dump());
  CHECK(dialog.deferred());
  const Json parsed = Json::parse(harness.router.finish_dialog(dialog, ""), nullptr, false);
  CHECK(parsed.value("ok", false));
  CHECK_EQ(parsed.value("requestId", ""), std::string("req-cancel"));
  CHECK_EQ(parsed["result"].value("cancelled", false), true);
  CHECK(!parsed["result"].contains("grant"));
}

TEST_CASE("begin_dialog answers an invalid purpose immediately, without a dialog") {
  Harness harness;
  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-bad"},
               {"method", "dialogs.selectDirectory"},
               {"params", Json{{"purpose", "wat"}}}};
  const DeferredDialog dialog = harness.router.begin_dialog(request.dump());
  CHECK(!dialog.deferred());
  const Json parsed = Json::parse(dialog.immediate_response, nullptr, false);
  CHECK(!parsed.value("ok", true));
  CHECK_EQ(parsed["error"].value("code", ""), std::string("INVALID_ARGUMENT"));
}

TEST_CASE("a non-dialog request is answered inline by begin_dialog") {
  Harness harness;
  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-init"},
               {"method", "app.initialize"},
               {"params", Json::object()}};
  const DeferredDialog dialog = harness.router.begin_dialog(request.dump());
  CHECK(!dialog.deferred());
  const Json parsed = Json::parse(dialog.immediate_response, nullptr, false);
  CHECK(parsed.value("ok", false));
  CHECK(parsed["result"].contains("appVersion"));
}

TEST_CASE("a deferred host refuses to run a synchronous dialog") {
  // If the request reaches dispatch (because the host bypassed begin_dialog), the router
  // must refuse rather than opening a modal loop from inside WebMessageReceived.
  Harness harness;
  harness.router.set_defer_dialogs(true);
  const Json response = harness.call("dialogs.selectDirectory", Json{{"purpose", "input"}});
  CHECK(!Harness::ok(response));
  CHECK_EQ(Harness::error_code(response), std::string("INTERNAL_ERROR"));
}

TEST_CASE("selectFiles defers a file request and returns a file grant") {
  ensure_root();
  const std::string dir = make_dir("file_grant");
  const std::string pdf = join_path(dir, "book.pdf");
  const std::vector<std::uint8_t> bytes = {'%', 'P', 'D', 'F', '-', '1', '.', '7'};
  CHECK(ccs::adapters::win32::write_file_atomic(pdf, bytes).ok());

  auto jobs = std::make_shared<JobManager>(JobManagerLimits{});
  CommandRouter router(jobs, [](const Json&) {}, ccs::app::FolderPicker{},
                       [](const std::string&, bool) { return std::string(); });
  router.set_defer_dialogs(true);

  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-file"},
               {"method", "dialogs.selectFiles"},
               {"params", Json{{"purpose", "pdf"}, {"save", false}}}};
  const DeferredDialog dialog = router.begin_dialog(request.dump());
  CHECK(dialog.deferred());
  CHECK(dialog.kind == DeferredDialog::Kind::kFile);
  CHECK_EQ(dialog.purpose, std::string("pdf"));

  const Json parsed = Json::parse(router.finish_dialog(dialog, pdf), nullptr, false);
  CHECK(parsed.value("ok", false));
  CHECK(parsed["result"].contains("file"));
  const std::string file_id = parsed["result"]["file"].value("fileId", "");
  CHECK(!file_id.empty());

  // The file id resolves to the path, and an unknown id is refused. Both are canonicalised,
  // so compare through the same helper rather than assuming a separator.
  const auto resolved = router.resolve_file_grant(file_id);
  CHECK(resolved.ok());
  if (resolved.ok()) {
    const auto expected = ccs::adapters::win32::absolute_path(pdf, false);
    CHECK(expected.ok());
    if (expected.ok()) {
      CHECK_EQ(*resolved, *expected);
    }
  }
  CHECK(!router.resolve_file_grant("file-999").ok());
}

TEST_CASE("an unknown file purpose is refused instead of opening a dialog") {
  Harness harness;
  harness.router.set_defer_dialogs(true);
  Json request{{"protocolVersion", ccs::protocol::kProtocolVersion},
               {"kind", "request"},
               {"requestId", "req-badfile"},
               {"method", "dialogs.selectFiles"},
               {"params", Json{{"purpose", "spreadsheet"}}}};
  const DeferredDialog dialog = harness.router.begin_dialog(request.dump());
  CHECK(!dialog.deferred());
  const Json parsed = Json::parse(dialog.immediate_response, nullptr, false);
  CHECK_EQ(parsed["error"].value("code", ""), std::string("INVALID_ARGUMENT"));
}

// ---------------------------------------------------------------------------
// Plan identity
// ---------------------------------------------------------------------------

TEST_CASE("two plans over the same inputs get distinct ids and versions") {
  // Hashing the id from (canvasCount, assetCount) meant two different recipes produced the
  // same id, so an export could consume a plan the user never previewed.
  ensure_root();
  const std::string dir = make_dir("plan_identity");
  std::vector<std::string> assets;
  for (int i = 1; i <= 4; ++i) {
    const std::string name = "p" + std::to_string(i) + ".png";
    write_png(dir, name, 400, 600);
    assets.push_back(join_path(dir, name));
  }

  Harness harness;
  const Json first = harness.call("plans.buildImposition",
                                  Json{{"assets", assets}, {"paper", "A4"},
                                       {"orientation", "landscape"}, {"margin", 80}});
  const Json second = harness.call("plans.buildImposition",
                                   Json{{"assets", assets}, {"paper", "A4"},
                                        {"orientation", "landscape"}, {"margin", 140}});
  CHECK(Harness::ok(first));
  CHECK(Harness::ok(second));
  if (!Harness::ok(first) || !Harness::ok(second)) {
    return;
  }
  CHECK_NE(first["result"].value("planId", ""), second["result"].value("planId", ""));
  CHECK_EQ(first["result"].value("planVersion", 0), 1);
  CHECK_EQ(second["result"].value("planVersion", 0), 1);
}

TEST_CASE("a preview request for a stale plan version is refused") {
  ensure_root();
  const std::string dir = make_dir("preview_version");
  std::vector<std::string> assets;
  for (int i = 1; i <= 2; ++i) {
    const std::string name = "v" + std::to_string(i) + ".png";
    write_png(dir, name, 800, 1200);
    assets.push_back(join_path(dir, name));
  }
  Harness harness;
  const Json plan = harness.call("plans.buildImposition",
                                 Json{{"assets", assets}, {"paper", "A4"},
                                      {"orientation", "landscape"}});
  CHECK(Harness::ok(plan));
  if (!Harness::ok(plan)) {
    return;
  }
  const std::string plan_id = plan["result"].value("planId", "");

  const Json current = harness.call("previews.request",
                                    Json{{"planId", plan_id}, {"canvasIndex", 0},
                                         {"planVersion", 1}, {"targetLongEdge", 300}});
  CHECK(Harness::ok(current));

  const Json stale = harness.call("previews.request",
                                  Json{{"planId", plan_id}, {"canvasIndex", 0},
                                       {"planVersion", 99}, {"targetLongEdge", 300}});
  CHECK(!Harness::ok(stale));
  CHECK_EQ(Harness::error_code(stale), std::string("STALE_VERSION"));
}

TEST_CASE("the preview response echoes the plan and the request generation") {
  ensure_root();
  const std::string dir = make_dir("preview_echo");
  std::vector<std::string> assets;
  for (int i = 1; i <= 2; ++i) {
    const std::string name = "g" + std::to_string(i) + ".png";
    write_png(dir, name, 600, 900);
    assets.push_back(join_path(dir, name));
  }
  Harness harness;
  const Json plan = harness.call("plans.buildImposition",
                                 Json{{"assets", assets}, {"paper", "A4"},
                                      {"orientation", "landscape"}});
  CHECK(Harness::ok(plan));
  if (!Harness::ok(plan)) {
    return;
  }
  const std::string plan_id = plan["result"].value("planId", "");
  const Json preview = harness.call("previews.request",
                                    Json{{"planId", plan_id}, {"canvasIndex", 0},
                                         {"planVersion", 1}, {"requestGeneration", 42},
                                         {"targetLongEdge", 300}});
  CHECK(Harness::ok(preview));
  if (!Harness::ok(preview)) {
    return;
  }
  const Json& result = preview["result"];
  // The page compares these against its own current values and drops a superseded answer.
  CHECK_EQ(result.value("planId", ""), plan_id);
  CHECK_EQ(result.value("planVersion", 0), 1);
  CHECK_EQ(result.value("canvasIndex", -1), 0);
  CHECK_EQ(result.value("requestGeneration", 0), 42);
  // And the bytes are reachable through the URL this response produced.
  std::vector<std::uint8_t> bytes;
  std::string mime;
  CHECK(harness.router.fetch_preview(result.value("previewUrl", ""), bytes, mime));
  CHECK_EQ(mime, std::string("image/png"));
}

TEST_CASE("exportCollage refuses an unknown plan id") {
  ensure_root();
  Harness harness;
  const std::string out = make_dir("collage_out_unknown");
  const auto grant = harness.router.add_grant(out, "output");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json rejected = harness.call("jobs.start",
                                     Json{{"operation", "exportCollage"},
                                          {"outputGrantId", grant->grant_id},
                                          {"planId", "plan-does-not-exist"},
                                          {"planVersion", 1}});
  CHECK(!Harness::ok(rejected));
  CHECK_EQ(Harness::error_code(rejected), std::string("STALE_VERSION"));
}

TEST_CASE("exportCollage without a plan id is refused") {
  // The old contract accepted a fresh recipe plus an asset list, which meant preview and
  // export were only assumed to agree. Now the plan reference is mandatory.
  ensure_root();
  Harness harness;
  const std::string out = make_dir("collage_out_noplan");
  const auto grant = harness.router.add_grant(out, "output");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json rejected = harness.call("jobs.start",
                                     Json{{"operation", "exportCollage"},
                                          {"outputGrantId", grant->grant_id},
                                          {"paper", "A4"},
                                          {"orientation", "landscape"}});
  CHECK(!Harness::ok(rejected));
  CHECK_EQ(Harness::error_code(rejected), std::string("INVALID_ARGUMENT"));
}

// ---------------------------------------------------------------------------
// Thumbnails
// ---------------------------------------------------------------------------

TEST_CASE("previews.thumbnail refuses an image outside the authorised directories") {
  ensure_root();
  const std::string inside = make_dir("thumb_inside");
  const std::string outside = make_dir("thumb_outside");
  write_png(inside, "ok.png", 300, 400);
  write_png(outside, "secret.png", 300, 400);

  Harness harness;
  const auto grant = harness.router.add_grant(inside, "input");
  CHECK(grant.ok());

  const Json allowed = harness.call("previews.thumbnail",
                                    Json{{"assetId", join_path(inside, "ok.png")},
                                         {"targetLongEdge", 120}});
  CHECK(Harness::ok(allowed));
  if (Harness::ok(allowed)) {
    CHECK(allowed["result"].contains("thumbnailUrl"));
    std::vector<std::uint8_t> bytes;
    std::string mime;
    CHECK(harness.router.fetch_preview(allowed["result"].value("thumbnailUrl", ""), bytes, mime));
    CHECK(bytes.size() > 8);
    CHECK_EQ(bytes[0], std::uint8_t{0x89});
  }

  // The same request for a file outside every grant must leak nothing.
  const Json refused = harness.call("previews.thumbnail",
                                    Json{{"assetId", join_path(outside, "secret.png")},
                                         {"targetLongEdge", 120}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("PERMISSION_DENIED"));
}

TEST_CASE("previews.thumbnail rejects an out-of-range size") {
  ensure_root();
  const std::string dir = make_dir("thumb_size");
  write_png(dir, "a.png", 100, 100);
  Harness harness;
  CHECK(harness.router.add_grant(dir, "input").ok());
  const Json refused = harness.call("previews.thumbnail",
                                    Json{{"assetId", join_path(dir, "a.png")},
                                         {"targetLongEdge", 99999}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("INVALID_ARGUMENT"));
}

// ---------------------------------------------------------------------------
// Final tidy: scan, plan, results
// ---------------------------------------------------------------------------

TEST_CASE("organize.scan finds only first-level directories containing temp, in natural order") {
  ensure_root();
  const std::string root = make_dir("tidy_scan");
  // Matches, out of natural order and in mixed case.
  for (const std::string& name : {std::string("拼贴temp"), std::string("Temp 10"),
                                  std::string("temp 2"), std::string("aTEMP"), std::string("temp")}) {
    create_directories(join_path(root, name));
  }
  // Does not match: no "temp", and a file that merely contains it.
  create_directories(join_path(root, "分割结果"));
  create_directories(join_path(root, "temp"));  // already counted above
  const std::vector<std::uint8_t> bytes = {'x'};
  CHECK(ccs::adapters::win32::write_file_atomic(join_path(root, "tempfile.txt"), bytes).ok());

  Harness harness;
  const auto grant = harness.router.add_grant(root, "input");
  CHECK(grant.ok());
  if (!grant.ok()) {
    return;
  }
  const Json scanned = harness.call("organize.scan", Json{{"rootGrantId", grant->grant_id}});
  CHECK(Harness::ok(scanned));
  if (!Harness::ok(scanned)) {
    std::printf("  error: %s\n", scanned.dump().c_str());
    return;
  }
  const Json& candidates = scanned["result"]["candidates"];
  CHECK_EQ(candidates.size(), std::size_t{5});
  // Every entry carries an opaque id and a path built by the HOST. The host canonicalises
  // separators, so the comparison is on the canonical form the router would hand back.
  auto canonical = [](const std::string& path) -> std::string {
    const auto absolute = ccs::adapters::win32::absolute_path(path, true);
    return absolute.ok() ? *absolute : path;
  };
  for (const Json& candidate : candidates) {
    CHECK(candidate.contains("candidateId"));
    CHECK(!candidate.value("candidateId", "").empty());
    CHECK_EQ(candidate.value("path", ""),
             canonical(join_path(root, candidate.value("name", ""))));
  }
  // Natural order over the case-folded names: "aTEMP", "temp", "Temp 10", "temp 2", "拼贴temp"
  std::vector<std::string> names;
  for (const Json& candidate : candidates) {
    names.push_back(candidate.value("name", ""));
  }
  CHECK_EQ(names.size(), std::size_t{5});
  // "temp 2" must sort before "Temp 10" -- the numeric-run rule, not byte order.
  auto index_of = [&names](const std::string& wanted) -> int {
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (names[i] == wanted) {
        return static_cast<int>(i);
      }
    }
    return -1;
  };
  CHECK(index_of("temp 2") < index_of("Temp 10"));
}

TEST_CASE("organize.scan refuses an unauthorised root") {
  Harness harness;
  const Json refused = harness.call("organize.scan", Json{{"rootGrantId", "grant-nope"}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("PERMISSION_DENIED"));
}

TEST_CASE("organize.plan previews without touching the filesystem") {
  ensure_root();
  const std::string root = make_dir("tidy_plan_root");
  const std::string target = make_dir("tidy_plan_target");
  const std::string quarantine = make_dir("tidy_plan_quarantine");
  const std::string keep = join_path(root, "keep temp");
  const std::string drop = join_path(root, "drop temp");
  create_directories(keep);
  create_directories(drop);
  write_png(keep, "a.png", 40, 60);
  write_png(drop, "b.png", 40, 60);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  const auto quarantine_grant = harness.router.add_grant(quarantine, "output");
  CHECK(root_grant.ok());
  CHECK(target_grant.ok());
  CHECK(quarantine_grant.ok());
  if (!root_grant.ok() || !target_grant.ok() || !quarantine_grant.ok()) {
    return;
  }

  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"quarantineGrantId", quarantine_grant->grant_id},
           {"items", Json::array({Json{{"path", keep}, {"keep", true}},
                                  Json{{"path", drop}, {"keep", false}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    std::printf("  error: %s\n", planned.dump().c_str());
    return;
  }
  CHECK_EQ(planned["result"].value("kept", 0), 1);
  CHECK_EQ(planned["result"].value("isolated", 0), 1);
  CHECK_EQ(planned["result"]["operations"].size(), std::size_t{2});
  // A preview must not move anything.
  CHECK(is_directory(keep));
  CHECK(is_directory(drop));
  CHECK(is_directory(target));
  CHECK(!is_directory(join_path(target, "keep temp")));
}

TEST_CASE("organize reports a conflict instead of overwriting an existing target entry") {
  ensure_root();
  const std::string root = make_dir("tidy_conflict_root");
  const std::string target = make_dir("tidy_conflict_target");
  const std::string source = join_path(root, "dup temp");
  create_directories(source);
  write_png(source, "one.png", 30, 40);
  // A same-named directory is already in the target with different content.
  const std::string existing = join_path(target, "dup temp");
  create_directories(existing);
  write_png(existing, "other.png", 50, 70);

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = join_path(test_root(), "tidy_conflict_q");
  request.backup_existing = false;
  request.items = {{source, OrganizeAction::kKeep}};

  const auto planned = plan_organize(request);
  // Every candidate was skipped, so there is nothing to execute. That is reported as a
  // conflict rather than a success, and the reason names the existing entry.
  CHECK(!planned.ok());
  if (!planned.ok()) {
    CHECK(planned.error().code == ccs::core::ErrorCode::kOutputConflict);
  }
  // The existing directory was not touched, and the source is intact.
  CHECK(is_file(join_path(existing, "other.png")));
  CHECK(is_file(join_path(source, "one.png")));
}

TEST_CASE("backup_existing preserves the previous target entry instead of destroying it") {
  ensure_root();
  const std::string root = make_dir("tidy_backup_root");
  const std::string target = make_dir("tidy_backup_target");
  const std::string source = join_path(root, "dup temp");
  create_directories(source);
  write_png(source, "new.png", 30, 40);
  const std::string existing = join_path(target, "dup temp");
  create_directories(existing);
  write_png(existing, "old.png", 50, 70);

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = join_path(test_root(), "tidy_backup_q");
  request.backup_existing = true;
  request.items = {{source, OrganizeAction::kKeep}};

  const auto planned = plan_organize(request);
  CHECK(planned.ok());
  if (!planned.ok()) {
    return;
  }
  CHECK_EQ(planned->operations.size(), std::size_t{1});
  if (planned->operations.empty()) {
    return;
  }
  // A backup path was assigned at plan time, so the preview can show it before the move.
  CHECK(!planned->operations[0].backup_path.empty());

  ccs::app::CancelToken cancel;
  const auto executed = ccs::app::execute_organize(request, {}, cancel);
  CHECK(executed.ok());
  if (!executed.ok()) {
    return;
  }
  CHECK_EQ(executed->done, 1);
  CHECK(job_state_for_organize(*executed) == JobState::kSucceeded);
  // New content in place, old content preserved under the backup name.
  CHECK(is_file(join_path(join_path(target, "dup temp"), "new.png")));
  const std::string backup = planned->operations[0].backup_path;
  CHECK(is_file(join_path(backup, "old.png")));
}

TEST_CASE("a run where every move fails is not reported as success") {
  // The old router assigned kSucceeded for any returned summary, so this exact situation
  // told the user "整理完成" while nothing had moved.
  ensure_root();
  const std::string root = make_dir("tidy_allfail_root");
  const std::string source = join_path(root, "gone temp");
  create_directories(source);

  OrganizeRequest request;
  request.utf8_target_dir = join_path(test_root(), "tidy_allfail_target");
  request.utf8_quarantine_dir = join_path(test_root(), "tidy_allfail_q");
  request.items = {{join_path(root, "never-existed"), OrganizeAction::kKeep}};

  const auto planned = plan_organize(request);
  // Nothing plannable at all is an up-front refusal, which is also honest.
  if (planned.ok()) {
    CHECK_EQ(planned->kept, 0);
    CHECK(job_state_for_organize(*planned) != JobState::kSucceeded);
  } else {
    CHECK(planned.error().code == ccs::core::ErrorCode::kOutputConflict);
  }
}

TEST_CASE("job_state_for_organize distinguishes every honest outcome") {
  ccs::app::OrganizeSummary summary;
  summary.done = 1;
  CHECK(job_state_for_organize(summary) == JobState::kSucceeded);

  summary.failed = 1;
  CHECK(job_state_for_organize(summary) == JobState::kPartial);

  summary.done = 0;
  CHECK(job_state_for_organize(summary) == JobState::kFailed);

  summary.failed = 0;
  summary.done = 2;
  summary.cancelled = true;
  summary.not_attempted = 1;
  CHECK(job_state_for_organize(summary) == JobState::kPartial);

  summary.done = 0;
  CHECK(job_state_for_organize(summary) == JobState::kCancelled);

  // A run that attempted nothing and failed nothing is still not a success.
  ccs::app::OrganizeSummary empty;
  CHECK(job_state_for_organize(empty) == JobState::kFailed);
}

TEST_CASE("tidy isolates into quarantine rather than deleting, and reports per item") {
  ensure_root();
  const std::string root = make_dir("tidy_isolate_root");
  const std::string target = make_dir("tidy_isolate_target");
  const std::string quarantine = make_dir("tidy_isolate_q");
  const std::string keep = join_path(root, "keep temp");
  const std::string drop = join_path(root, "drop temp");
  create_directories(keep);
  create_directories(drop);
  write_png(keep, "k.png", 40, 60);
  write_png(drop, "d.png", 40, 60);

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = quarantine;
  request.items = {{keep, OrganizeAction::kKeep}, {drop, OrganizeAction::kIsolate}};

  ccs::app::CancelToken cancel;
  const auto executed = ccs::app::execute_organize(request, {}, cancel);
  CHECK(executed.ok());
  if (!executed.ok()) {
    return;
  }
  CHECK_EQ(executed->done, 2);
  CHECK_EQ(executed->failed, 0);
  CHECK_EQ(executed->not_attempted, 0);
  CHECK(job_state_for_organize(*executed) == JobState::kSucceeded);
  // Every item carries a state, so the UI can list success/skip/failure individually.
  for (const ccs::app::OrganizeOperation& operation : executed->operations) {
    CHECK(operation.state == OrganizeState::kDone);
    CHECK(operation.performed);
  }
  CHECK(is_file(join_path(join_path(target, "keep temp"), "k.png")));
  // The dropped one is in quarantine, not deleted.
  CHECK(is_file(join_path(join_path(quarantine, "drop temp"), "d.png")));
  CHECK(!is_directory(drop));
}

TEST_CASE("a cancelled tidy marks the unstarted items instead of claiming they ran") {
  ensure_root();
  const std::string root = make_dir("tidy_cancel_root");
  const std::string target = make_dir("tidy_cancel_target");
  const std::string quarantine = make_dir("tidy_cancel_q");
  std::vector<OrganizeItem> items;
  for (int i = 0; i < 4; ++i) {
    const std::string dir = join_path(root, "c" + std::to_string(i) + " temp");
    create_directories(dir);
    write_png(dir, "p.png", 20, 30);
    items.push_back({dir, OrganizeAction::kKeep});
  }

  OrganizeRequest request;
  request.utf8_target_dir = target;
  request.utf8_quarantine_dir = quarantine;
  request.items = items;

  // Cancel before the run: nothing may move, and the state must be cancelled/partial.
  ccs::app::CancelToken cancel;
  cancel.request_cancel();
  const auto executed = ccs::app::execute_organize(request, {}, cancel);
  CHECK(executed.ok());
  if (!executed.ok()) {
    return;
  }
  CHECK(executed->cancelled);
  CHECK_EQ(executed->done, 0);
  CHECK_EQ(executed->not_attempted, 4);
  const JobState state = job_state_for_organize(*executed);
  CHECK(state != JobState::kSucceeded);
  // Every source is still where it was.
  for (const OrganizeItem& item : items) {
    CHECK(is_directory(item.utf8_path));
  }
}

CCS_TEST_MAIN()
