// P0: 最终整理 execution must be bound to the confirmed plan.
//
// The defect this file exists to catch: the page used to send `path + keep` twice -- once
// for the preview, once for the run -- so nothing compared "what the user approved" with
// "what the host did". Two concrete failures were possible and neither was detectable:
//
//   1. a source directory replaced between preview and confirm, so a different directory
//      with the same name was moved under the approved name;
//   2. a same-named entry created in the target after the preview, so a planned move
//      became a silent skip while the page still described the previewed outcome.
//
// These tests drive the REAL router over a REAL isolated directory, mutate the filesystem
// exactly as a user's other program could, and assert that:
//
//   * an unknown / superseded / already-consumed plan id is refused;
//   * a changed source or a new target conflict is refused with SOURCE_CHANGED, and the
//     filesystem is left untouched by the refusal;
//   * a re-preview then executes normally;
//   * the honest terminal states (success, conflict, all-skipped, partial, cancelled) are
//     reported as such, with per-item states.
#include <string>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/app/cover_and_organize.h"
#include "ccs/app/job_manager.h"
#include "ccs/ports/image_encode.h"
#include "ccs/protocol/message.h"
#include "test.h"

using ccs::adapters::win32::create_directories;
using ccs::adapters::win32::is_directory;
using ccs::adapters::win32::is_file;
using ccs::adapters::win32::join_path;
using ccs::adapters::win32::remove_directory_tree;
using ccs::app::CommandRouter;
using ccs::app::JobManager;
using ccs::app::JobManagerLimits;
using ccs::app::JobState;

namespace {

using Json = nlohmann::json;

std::string test_root() { return std::string(CCS_REPO_ROOT) + "/work/organize_plan_test"; }

bool ensure_root() {
  static bool done = false;
  if (!done) {
    remove_directory_tree(test_root());
    create_directories(test_root());
    done = true;
  }
  return is_directory(test_root());
}

std::string make_dir(const std::string& name) {
  ensure_root();
  const std::string path = join_path(test_root(), name);
  remove_directory_tree(path);
  create_directories(path);
  return path;
}

void write_png(const std::string& dir, const std::string& name, int width, int height,
               std::uint8_t shade = 90) {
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
  const auto written = ccs::ports::write_image_file(join_path(dir, name), image, options);
  CHECK(written.ok());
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

  /** Start a job and wait for it, returning the final jobs.get result. */
  Json run_and_wait(const std::string& operation, const Json& params) {
    Json request = params;
    request["operation"] = operation;
    const Json accepted = call("jobs.start", request);
    if (!accepted.value("ok", false)) {
      return accepted;
    }
    const std::string job_id = accepted["result"].value("jobId", "");
    jobs->wait_until_idle();
    return call("jobs.get", Json{{"jobId", job_id}});
  }

  static bool ok(const Json& response) { return response.value("ok", false); }

  static std::string error_code(const Json& response) {
    if (!response.contains("error")) {
      return {};
    }
    return response["error"].value("code", "");
  }

  static std::string error_details(const Json& response) {
    if (!response.contains("error")) {
      return {};
    }
    return response["error"].value("details", "");
  }

  std::shared_ptr<JobManager> jobs;
  CommandRouter router{jobs, [](const Json&) {}};
  int sequence = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// Plan identity is enforced
// ---------------------------------------------------------------------------

TEST_CASE("organize.plan returns a host plan id and a version, not just a list") {
  ensure_root();
  const std::string root = make_dir("plan_id_root");
  const std::string target = make_dir("plan_id_target");
  const std::string keep = join_path(root, "keep temp");
  create_directories(keep);
  write_png(keep, "a.png", 20, 30);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok());
  CHECK(target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }

  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"items", Json::array({Json{{"path", keep}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    std::printf("  error: %s\n", planned.dump().c_str());
    return;
  }
  CHECK(!planned["result"].value("planId", "").empty());
  CHECK_EQ(planned["result"].value("planVersion", 0), 1);
  // The operation carries the fingerprint the host recorded, so the page can show that a
  // plan exists for THIS content rather than for a name.
  const Json& operations = planned["result"]["operations"];
  CHECK_EQ(operations.size(), std::size_t{1});
  if (!operations.empty()) {
    CHECK(!operations[0].value("fingerprint", "").empty());
  }
}

TEST_CASE("organizeOutput refuses an unknown plan id") {
  ensure_root();
  Harness harness;
  const Json refused = harness.call(
      "jobs.start", Json{{"operation", "organizeOutput"}, {"planId", "org-does-not-exist"}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("STALE_VERSION"));
}

TEST_CASE("organizeOutput refuses a superseded plan version") {
  ensure_root();
  const std::string root = make_dir("plan_version_root");
  const std::string target = make_dir("plan_version_target");
  const std::string keep = join_path(root, "keep temp");
  create_directories(keep);
  write_png(keep, "a.png", 20, 30);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"items", Json::array({Json{{"path", keep}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  const std::string plan_id = planned["result"].value("planId", "");
  const Json refused = harness.call("jobs.start",
                                    Json{{"operation", "organizeOutput"},
                                         {"planId", plan_id},
                                         {"planVersion", 99}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("STALE_VERSION"));
  // Nothing moved: a refusal must not be a partial run.
  CHECK(is_directory(keep));
}

// ---------------------------------------------------------------------------
// The two filesystem changes the docs call out
// ---------------------------------------------------------------------------

TEST_CASE("a source replaced after the preview stops the run instead of moving it") {
  ensure_root();
  const std::string root = make_dir("plan_replace_root");
  const std::string target = make_dir("plan_replace_target");
  const std::string source = join_path(root, "book temp");
  create_directories(source);
  write_png(source, "original.png", 24, 36);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"items", Json::array({Json{{"path", source}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    std::printf("  error: %s\n", planned.dump().c_str());
    return;
  }
  const std::string plan_id = planned["result"].value("planId", "");
  const int version = planned["result"].value("planVersion", 0);

  // The user (or another program) replaces the directory between preview and confirm.
  remove_directory_tree(source);
  create_directories(source);
  write_png(source, "something-else.png", 51, 77);

  const Json refused = harness.call("jobs.start",
                                    Json{{"operation", "organizeOutput"},
                                         {"planId", plan_id},
                                         {"planVersion", version}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("SOURCE_CHANGED"));
  // The refusal names the directory and what changed.
  CHECK(Harness::error_details(refused).find("内容") != std::string::npos);
  // Nothing was moved: the replacement is still in the root, and the target is empty.
  CHECK(is_directory(source));
  CHECK(is_file(join_path(source, "something-else.png")));
  CHECK(!is_directory(join_path(target, "book temp")));
}

TEST_CASE("a same-named target created after the preview stops the run") {
  ensure_root();
  const std::string root = make_dir("plan_conflict_root");
  const std::string target = make_dir("plan_conflict_target");
  const std::string source = join_path(root, "dup temp");
  create_directories(source);
  write_png(source, "mine.png", 22, 33);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"backupExisting", false},
           {"items", Json::array({Json{{"path", source}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  // The preview said "will move": the target was empty.
  CHECK_EQ(planned["result"]["operations"][0].value("state", ""),
           std::string("notAttempted"));
  const std::string plan_id = planned["result"].value("planId", "");

  // Another program writes a same-named directory into the target.
  const std::string intruder = join_path(target, "dup temp");
  create_directories(intruder);
  write_png(intruder, "theirs.png", 40, 40);

  const Json refused = harness.call(
      "jobs.start", Json{{"operation", "organizeOutput"}, {"planId", plan_id}});
  CHECK(!Harness::ok(refused));
  CHECK_EQ(Harness::error_code(refused), std::string("SOURCE_CHANGED"));
  // The pre-existing target content is untouched and the source is still in the root.
  CHECK(is_file(join_path(intruder, "theirs.png")));
  CHECK(is_file(join_path(source, "mine.png")));
  CHECK(!is_directory(join_path(target, "dup temp.bak-1")));
}

TEST_CASE("after re-previewing, the same tidy executes normally") {
  ensure_root();
  const std::string root = make_dir("plan_retry_root");
  const std::string target = make_dir("plan_retry_target");
  const std::string quarantine = make_dir("plan_retry_quarantine");
  const std::string keep = join_path(root, "keep temp");
  const std::string drop = join_path(root, "drop temp");
  create_directories(keep);
  create_directories(drop);
  write_png(keep, "k.png", 20, 30);
  write_png(drop, "d.png", 20, 30);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  const auto quarantine_grant = harness.router.add_grant(quarantine, "output");
  CHECK(root_grant.ok() && target_grant.ok() && quarantine_grant.ok());
  if (!root_grant.ok() || !target_grant.ok() || !quarantine_grant.ok()) {
    return;
  }
  auto items = Json::array({Json{{"path", keep}, {"keep", true}},
                            Json{{"path", drop}, {"keep", false}}});
  const Json first = harness.call("organize.plan",
                                  Json{{"outputGrantId", target_grant->grant_id},
                                       {"quarantineGrantId", quarantine_grant->grant_id},
                                       {"items", items}});
  CHECK(Harness::ok(first));
  if (!Harness::ok(first)) {
    return;
  }
  const std::string stale_id = first["result"].value("planId", "");

  // Change one source, then re-preview: the second plan is a different identity.
  remove_directory_tree(keep);
  create_directories(keep);
  write_png(keep, "k2.png", 20, 30);
  const Json second = harness.call("organize.plan",
                                   Json{{"outputGrantId", target_grant->grant_id},
                                        {"quarantineGrantId", quarantine_grant->grant_id},
                                        {"items", items}});
  CHECK(Harness::ok(second));
  if (!Harness::ok(second)) {
    return;
  }
  const std::string fresh_id = second["result"].value("planId", "");
  CHECK(fresh_id != stale_id);

  // The old id is refused even though a newer plan exists.
  const Json refused =
      harness.call("jobs.start", Json{{"operation", "organizeOutput"}, {"planId", stale_id}});
  CHECK(!Harness::ok(refused));

  const Json accepted = harness.call(
      "jobs.start",
      Json{{"operation", "organizeOutput"},
           {"planId", fresh_id},
           {"planVersion", second["result"].value("planVersion", 0)}});
  CHECK(Harness::ok(accepted));
  if (!Harness::ok(accepted)) {
    std::printf("  error: %s\n", accepted.dump().c_str());
    return;
  }
  harness.jobs->wait_until_idle();
  const Json info = harness.call("jobs.get", Json{{"jobId", accepted["result"].value("jobId", "")}});
  CHECK(Harness::ok(info));
  CHECK_EQ(info["result"].value("state", ""), std::string("succeeded"));

  // Real moves happened: kept into the target, unkept into quarantine, never deleted.
  CHECK(is_directory(join_path(target, "keep temp")));
  CHECK(is_directory(join_path(quarantine, "drop temp")));
  CHECK(is_file(join_path(join_path(quarantine, "drop temp"), "d.png")));
  CHECK(!is_directory(keep));
}

TEST_CASE("one plan cannot be executed twice") {
  ensure_root();
  const std::string root = make_dir("plan_twice_root");
  const std::string target = make_dir("plan_twice_target");
  const std::string source = join_path(root, "once temp");
  create_directories(source);
  write_png(source, "a.png", 20, 30);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"items", Json::array({Json{{"path", source}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  const std::string plan_id = planned["result"].value("planId", "");

  const Json first =
      harness.call("jobs.start", Json{{"operation", "organizeOutput"}, {"planId", plan_id}});
  CHECK(Harness::ok(first));
  harness.jobs->wait_until_idle();

  const Json again =
      harness.call("jobs.start", Json{{"operation", "organizeOutput"}, {"planId", plan_id}});
  CHECK(!Harness::ok(again));
  CHECK_EQ(Harness::error_code(again), std::string("STALE_VERSION"));
}

// ---------------------------------------------------------------------------
// Honest outcomes: success, conflict, all-skipped, partial, cancelled
// ---------------------------------------------------------------------------

TEST_CASE("a plan where every item conflicts is refused as not executable") {
  ensure_root();
  // The router maps "nothing can run" to a plan with executable=false, so the page can show
  // the per-item reasons instead of an empty success.
  const std::string root = make_dir("all_skip_root");
  const std::string target = make_dir("all_skip_target");
  const std::string a = join_path(root, "a temp");
  const std::string b = join_path(root, "b temp");
  create_directories(a);
  create_directories(b);
  create_directories(join_path(target, "a temp"));
  create_directories(join_path(target, "b temp"));

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"backupExisting", false},
           {"items", Json::array({Json{{"path", a}, {"keep", true}},
                                  Json{{"path", b}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  CHECK_EQ(planned["result"].value("executable", true), false);
  CHECK_EQ(planned["result"].value("skipped", 0), 2);
  CHECK(!planned["result"].contains("planId"));
  const auto& operations = planned["result"]["operations"];
  CHECK_EQ(operations.size(), std::size_t{2});
  for (const auto& item : operations) {
    CHECK_EQ(item.value("state", ""), std::string("skipped"));
    CHECK_EQ(item.value("reason", ""), std::string("目标位置已存在同名项目"));
    CHECK(!item.value("source", "").empty());
    CHECK(!item.value("destination", "").empty());
  }
}

TEST_CASE("backupExisting preserves the previous target entry, and the result says so") {
  ensure_root();
  const std::string root = make_dir("backup_root");
  const std::string target = make_dir("backup_target");
  const std::string source = join_path(root, "bk temp");
  create_directories(source);
  write_png(source, "new.png", 20, 30);
  const std::string existing = join_path(target, "bk temp");
  create_directories(existing);
  write_png(existing, "old.png", 20, 30);

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id},
           {"backupExisting", true},
           {"items", Json::array({Json{{"path", source}, {"keep", true}}})}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  const Json& operation = planned["result"]["operations"][0];
  CHECK_EQ(operation.value("state", ""), std::string("notAttempted"));
  // The plan already says where the previous entry will be preserved.
  CHECK(!operation.value("backupPath", "").empty());

  const Json accepted = harness.call(
      "jobs.start",
      Json{{"operation", "organizeOutput"}, {"planId", planned["result"].value("planId", "")}});
  CHECK(Harness::ok(accepted));
  harness.jobs->wait_until_idle();
  const Json info =
      harness.call("jobs.get", Json{{"jobId", accepted["result"].value("jobId", "")}});
  CHECK(Harness::ok(info));
  CHECK_EQ(info["result"].value("state", ""), std::string("succeeded"));
  // The old entry is still readable at a .bak-1 path; the new one is in place.
  CHECK(is_file(join_path(join_path(target, "bk temp"), "new.png")));
  CHECK(is_directory(join_path(target, "bk temp.bak-1")));
}

TEST_CASE("a cancelled run reports cancelled/partial and leaves a recovery trail") {
  ensure_root();
  const std::string root = make_dir("cancel_root");
  const std::string target = make_dir("cancel_target");
  std::vector<std::string> sources;
  for (int i = 0; i < 6; ++i) {
    const std::string dir = join_path(root, "c" + std::to_string(i) + " temp");
    create_directories(dir);
    write_png(dir, "p.png", 40, 60, static_cast<std::uint8_t>(30 * i));
    sources.push_back(dir);
  }

  Harness harness;
  const auto root_grant = harness.router.add_grant(root, "input");
  const auto target_grant = harness.router.add_grant(target, "output");
  CHECK(root_grant.ok() && target_grant.ok());
  if (!root_grant.ok() || !target_grant.ok()) {
    return;
  }
  Json items = Json::array();
  for (const std::string& source : sources) {
    items.push_back(Json{{"path", source}, {"keep", true}});
  }
  const Json planned = harness.call(
      "organize.plan",
      Json{{"outputGrantId", target_grant->grant_id}, {"items", items}});
  CHECK(Harness::ok(planned));
  if (!Harness::ok(planned)) {
    return;
  }
  const Json accepted = harness.call(
      "jobs.start",
      Json{{"operation", "organizeOutput"}, {"planId", planned["result"].value("planId", "")}});
  CHECK(Harness::ok(accepted));
  if (!Harness::ok(accepted)) {
    return;
  }
  const std::string job_id = accepted["result"].value("jobId", "");
  harness.call("jobs.cancel", Json{{"jobId", job_id}});
  harness.jobs->wait_until_idle();

  const Json info = harness.call("jobs.get", Json{{"jobId", job_id}});
  CHECK(Harness::ok(info));
  const std::string state = info["result"].value("state", "");
  // Whatever the timing, the state must never claim success: the moves are partial or the
  // run was cancelled outright.
  CHECK(state == "cancelled" || state == "partial");
  // Either way the per-item trail exists, so the user can see what happened.
  CHECK(info["result"].contains("items"));
}

TEST_CASE("directory_fingerprint changes when a file appears, and is stable when not") {
  ensure_root();
  const std::string dir = make_dir("fingerprint_dir");
  write_png(dir, "one.png", 16, 24);
  const auto first = ccs::app::directory_fingerprint(dir);
  CHECK(first.ok());
  if (!first.ok()) {
    return;
  }
  const auto again = ccs::app::directory_fingerprint(dir);
  CHECK(again.ok());
  if (again.ok()) {
    CHECK_EQ(*again, *first);
  }
  write_png(dir, "two.png", 16, 24);
  const auto changed = ccs::app::directory_fingerprint(dir);
  CHECK(changed.ok());
  if (changed.ok()) {
    CHECK(*changed != *first);
  }
  // A missing directory is an error, not an empty fingerprint that could look equal.
  CHECK(!ccs::app::directory_fingerprint(join_path(dir, "nope")).ok());
}

CCS_TEST_MAIN()

