// Protocol robustness: malformed, hostile and boundary inputs at the C++ boundary.
//
// 03 §5 states the requirements plainly:
//   * "拒绝非有限数字、非法枚举、负尺寸、重复/未知资产 ID"
//   * "建立消息大小上限和单页大小；超限走分页/分块协议，不能直接截断 JSON"
//   * "ID、字符串、数组长度、总像素数量与乘法均防溢出"
//   * "TypeScript 类型不等于运行时校验。C++ 接收端必须验证"
//
// A TypeScript client is not a trust boundary: a bug, a stale build or a manually crafted
// message can send anything. These cases assert that the ROUTER rejects rather than
// propagating garbage into geometry, where a non-finite value would silently produce a
// nonsensical canvas size instead of an error.
#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

#include "ccs/app/command_router.h"
#include "ccs/app/job_manager.h"
#include "ccs/core/cover.h"
#include "ccs/protocol/message.h"
#include "nlohmann/json.hpp"
#include "test.h"

namespace {

using Json = nlohmann::json;

std::string envelope(const std::string& method, const Json& params,
                     const std::string& request_id = "req-1") {
  Json request;
  request["protocolVersion"] = 1;
  request["kind"] = "request";
  request["requestId"] = request_id;
  request["method"] = method;
  request["params"] = params;
  return request.dump();
}

bool ok(const Json& response) { return response.value("ok", false); }

bool failed_with(const Json& response, const std::string& code) {
  if (response.value("ok", true)) {
    return false;
  }
  return response["error"].value("code", "") == code;
}

}  // namespace

TEST_CASE("a request larger than the message limit is refused, not truncated") {
  // Truncating would produce invalid JSON; the spec demands an explicit refusal so the page
  // knows to paginate instead.
  Json params;
  params["blob"] = std::string(ccs::protocol::kMaxMessageBytes + 1024, 'x');
  const std::string request = envelope("app.initialize", params);

  const auto parsed = ccs::protocol::parse_request(request);
  CHECK(!parsed.ok());
  if (!parsed.ok()) {
    CHECK(parsed.error().code == ccs::core::ErrorCode::kInvalidArgument);
  }
}

TEST_CASE("malformed JSON is refused rather than half-read") {
  const std::vector<std::string> cases = {
      "",
      "{",
      "not json at all",
      R"({"protocolVersion": 1})",                    // missing everything else
      R"({"protocolVersion": "one", "kind": "request", "requestId": "a", "method": "m"})",
      R"({"protocolVersion": 1, "kind": "wrong", "requestId": "a", "method": "m"})",
  };
  for (const std::string& text : cases) {
    const auto parsed = ccs::protocol::parse_request(text);
    if (parsed.ok()) {
      std::printf("  parsed when it should have been refused: %s\n", text.c_str());
    }
    CHECK(!parsed.ok());
  }
}

TEST_CASE("an unsupported protocol version is refused with the documented code") {
  Json request;
  request["protocolVersion"] = 99;
  request["kind"] = "request";
  request["requestId"] = "req-1";
  request["method"] = "app.initialize";
  request["params"] = Json::object();

  const auto parsed = ccs::protocol::parse_request(request.dump());
  CHECK(!parsed.ok());
  if (!parsed.ok()) {
    CHECK(parsed.error().code == ccs::core::ErrorCode::kUnsupportedProtocol);
  }
}

TEST_CASE("a non-finite numeric parameter is rejected, never propagated into geometry") {
  // The dangerous case: a cover spine width of 1e400 parses to +infinity, which multiplied
  // by the DPI factor becomes an unbounded pixel size. The router must refuse it rather
  // than compute an absurd canvas.
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  // 1e400 exceeds double range; nlohmann parses it as infinity.
  const std::string request =
      R"({"protocolVersion":1,"kind":"request","requestId":"r","method":"exportCoverCanvas",
          "params":{"outputGrantId":"x","spineWidthMm":1e400}})";
  const std::string response_text = router.handle(request);
  const Json response = Json::parse(response_text, nullptr, false);
  CHECK(!response.is_discarded());
  if (response.is_discarded()) {
    return;
  }
  // Whatever the exact refusal is, it must be a failure and must NOT carry a success result
  // computed from an infinite value.
  CHECK(!ok(response));
  CHECK(!response.contains("result"));
}

TEST_CASE("a negative size parameter is refused") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  const Json params{{"assets", Json::array({"a.png"})},
                    {"paper", "A4"},
                    {"margin", -5000}};
  const Json response = Json::parse(router.handle(envelope("plans.buildImposition", params,
                                                           "r-neg")),
                                    nullptr, false);
  CHECK(!response.is_discarded());
  if (!response.is_discarded()) {
    // A negative margin must not be accepted silently: either it is refused, or it is
    // normalised and the response says so. Producing a negative canvas is the failure.
    if (ok(response)) {
      const Json& result = response["result"];
      if (result.contains("canvases") && result["canvases"].is_array() &&
          !result["canvases"].empty()) {
        const Json& canvas = result["canvases"][0];
        if (canvas.contains("width") && canvas["width"].is_number_integer()) {
          CHECK(canvas["width"].get<int>() > 0);
        }
      }
    }
  }
}

TEST_CASE("an unknown enumeration value is refused, not defaulted") {
  // Silently falling back to a default would print the wrong imposition without telling
  // the user, which is worse than refusing.
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  const std::vector<Json> cases = {
      Json{{"assets", Json::array({"a.png"})}, {"paper", "NotAPaper"}},
      Json{{"assets", Json::array({"a.png"})}, {"orientation", "diagonal"}},
      Json{{"assets", Json::array({"a.png"})}, {"readingDirection", "martian"}},
      Json{{"assets", Json::array({"a.png"})}, {"baseMode", "科幻装订"}},
      Json{{"assets", Json::array({"a.png"})}, {"printOrder", "随机顺序"}},
  };
  for (const Json& params : cases) {
    const Json response =
        Json::parse(router.handle(envelope("plans.buildImposition", params, "r-enum")),
                    nullptr, false);
    CHECK(!response.is_discarded());
    if (!response.is_discarded()) {
      if (ok(response)) {
        std::printf("  accepted an invalid enumeration: %s\n", params.dump().c_str());
      }
      CHECK(!ok(response));
    }
  }
}

TEST_CASE("a wrong-typed parameter is refused rather than silently ignored") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  // margin as a string, assets as a number, paper as an array.
  const std::vector<Json> cases = {
      Json{{"assets", Json::array({"a.png"})}, {"margin", "eighty"}},
      Json{{"assets", 42}, {"paper", "A4"}},
      Json{{"assets", Json::array({"a.png"})}, {"paper", Json::array({1, 2})}},
  };
  for (const Json& params : cases) {
    const Json response =
        Json::parse(router.handle(envelope("plans.buildImposition", params, "r-type")),
                    nullptr, false);
    CHECK(!response.is_discarded());
    if (!response.is_discarded()) {
      if (ok(response)) {
        std::printf("  accepted a wrong-typed parameter: %s\n", params.dump().c_str());
      }
      CHECK(!ok(response));
    }
  }
}

TEST_CASE("an unknown asset id is refused instead of rendering a gap") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  const Json params{{"assets", Json::array({"/definitely/not/here.png"})},
                    {"paper", "A4"},
                    {"orientation", "landscape"}};
  const Json response =
      Json::parse(router.handle(envelope("plans.buildImposition", params, "r-missing")),
                  nullptr, false);
  CHECK(!response.is_discarded());
  if (!response.is_discarded()) {
    // Either refused at planning, or planned and reported as a warning: the one thing that
    // must not happen is a silent successful plan containing a hole.
    if (ok(response)) {
      const Json& result = response["result"];
      bool warned = result.contains("warnings") && !result["warnings"].empty();
      CHECK(warned);
    }
  }
}

TEST_CASE("an unknown method is refused with a stable error, not a crash") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  const std::vector<std::string> methods = {
      "", "rm -rf /", "assets.scan'; DROP TABLE", "__proto__", "app.initialize\n",
      "plans.build",  // documented in 03 but not implemented under this name
  };
  for (const std::string& method : methods) {
    const Json response =
        Json::parse(router.handle(envelope(method, Json::object(), "r-method")),
                    nullptr, false);
    CHECK(!response.is_discarded());
    if (!response.is_discarded()) {
      if (ok(response)) {
        std::printf("  accepted unknown method: %s\n", method.c_str());
      }
      CHECK(!ok(response));
    }
  }
}

TEST_CASE("a request id that is too long is refused") {
  // Unbounded ids would let a client exhaust memory with a single message.
  Json request;
  request["protocolVersion"] = 1;
  request["kind"] = "request";
  request["requestId"] = std::string(ccs::protocol::kMaxRequestIdLength + 100, 'a');
  request["method"] = "app.initialize";
  request["params"] = Json::object();

  const auto parsed = ccs::protocol::parse_request(request.dump());
  CHECK(!parsed.ok());
}

TEST_CASE("a success response never carries an error and a failure never carries a result") {
  // 03 §2: "失败响应的 ok=false ... 不同时携带成功 result".
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  std::vector<Json> responses;
  responses.push_back(Json::parse(router.handle(envelope("app.initialize", Json::object(),
                                                        "r-1")), nullptr, false));
  responses.push_back(Json::parse(router.handle(envelope("no.such.method", Json::object(),
                                                        "r-2")), nullptr, false));
  responses.push_back(Json::parse(router.handle(envelope("jobs.get",
                                                        Json{{"jobId", "nope"}}, "r-3")),
                                 nullptr, false));

  for (const Json& response : responses) {
    if (response.is_discarded()) {
      CHECK(false);
      continue;
    }
    if (response.value("ok", false)) {
      CHECK(!response.contains("error"));
      CHECK(response.contains("result"));
      CHECK_EQ(response.value("kind", std::string()), std::string("response"));
      CHECK(response.contains("requestId"));
    } else {
      CHECK(response.contains("error"));
      CHECK(!response.contains("result"));
      // The documented error shape.
      const Json& error = response["error"];
      CHECK(error.contains("code"));
      CHECK(error.contains("message"));
    }
  }
}

TEST_CASE("every documented error code maps to a stable wire name") {
  // 03 §4 lists the codes; the UI switches on these strings, so a rename would silently
  // break error handling.
  const std::vector<std::pair<ccs::core::ErrorCode, const char*>> expected = {
      {ccs::core::ErrorCode::kInvalidArgument, "INVALID_ARGUMENT"},
      {ccs::core::ErrorCode::kUnsupportedProtocol, "UNSUPPORTED_PROTOCOL"},
      {ccs::core::ErrorCode::kStaleVersion, "STALE_VERSION"},
      {ccs::core::ErrorCode::kSourceChanged, "SOURCE_CHANGED"},
      {ccs::core::ErrorCode::kAssetMissing, "ASSET_MISSING"},
      {ccs::core::ErrorCode::kUnsupportedFormat, "UNSUPPORTED_FORMAT"},
      {ccs::core::ErrorCode::kOutputConflict, "OUTPUT_CONFLICT"},
      {ccs::core::ErrorCode::kUnsafePath, "UNSAFE_PATH"},
      {ccs::core::ErrorCode::kPermissionDenied, "PERMISSION_DENIED"},
      {ccs::core::ErrorCode::kDiskFull, "DISK_FULL"},
      {ccs::core::ErrorCode::kMemoryLimit, "MEMORY_LIMIT"},
      {ccs::core::ErrorCode::kPdfPasswordRequired, "PDF_PASSWORD_REQUIRED"},
      {ccs::core::ErrorCode::kPdfError, "PDF_ERROR"},
      {ccs::core::ErrorCode::kRuntimeUnavailable, "RUNTIME_UNAVAILABLE"},
      {ccs::core::ErrorCode::kInternalError, "INTERNAL_ERROR"},
  };
  for (const auto& [code, name] : expected) {
    const std::string actual = ccs::core::error_code_name(code);
    if (actual != name) {
      std::printf("  %s != %s\n", actual.c_str(), name);
    }
    CHECK_EQ(actual, std::string(name));
  }
  // Cancellation is a terminal state, not an internal error (03 §4).
  CHECK_EQ(std::string(ccs::core::error_code_name(ccs::core::ErrorCode::kCancelled)),
           std::string("CANCELLED"));
  CHECK(std::string(ccs::core::error_code_name(ccs::core::ErrorCode::kCancelled)) !=
        std::string("INTERNAL_ERROR"));
}

TEST_CASE("an enormous but FINITE spine width is refused instead of allocating forever") {
  // Regression for a real denial of service found while writing this suite:
  //
  //   spineWidthMm = 1e308 at dpi 600 passes isfinite(), makes total_width_mm
  //   astronomically large, and the renderer then asks for an allocation that can never
  //   succeed. jobs.start never returned; the process sat at 0% CPU having hung.
  //
  // The fix bounds the spine in compute_cover_geometry so the plan fails with a clear code.
  // This test asserts both that it is refused AND that the refusal is immediate.
  ccs::core::CoverSettings settings;
  settings.spine_width_mm = 1e308;
  settings.dpi = 600;
  settings.book_paper = "A4";
  settings.canvas_paper = "A4";

  const auto start = std::chrono::steady_clock::now();
  const auto plan = ccs::core::plan_cover(settings, {});
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - start).count();

  CHECK(!plan.ok());
  // "Immediate" meaning milliseconds, not the unbounded wait that was observed.
  if (elapsed > 5000) {
    std::printf("  refusing an absurd spine took %lldms\n", static_cast<long long>(elapsed));
  }
  CHECK(elapsed < 5000);

  // The geometry helpers must refuse it too, not merely the planner.
  CHECK(!ccs::core::compute_cover_geometry("A4", true, true, 1e308).has_value());
  CHECK(!ccs::core::compute_cover_pixels("A4", "A4", true, true, 1e308, 600).has_value());
  // A negative spine is also refused.
  CHECK(!ccs::core::compute_cover_geometry("A4", true, true, -1.0).has_value());
  // A realistic spine still works, so the bound is not so tight that real input breaks.
  CHECK(ccs::core::compute_cover_geometry("A4", true, true, 10.0).has_value());
  CHECK(ccs::core::compute_cover_geometry("A4", true, true, 10000.0).has_value());
}

TEST_CASE("submitting a job does not deadlock when a callback is installed") {
  // Regression for a real deadlock: JobManager::submit held a std::lock_guard, then called
  // mutex_.unlock() by hand before invoking the state callback and re-locked afterwards.
  // The lock_guard destructor then unlocked an ALREADY-UNLOCKED mutex, which is undefined
  // behaviour; in practice jobs.start never returned. Switched to std::unique_lock.
  //
  // A callback that calls back into the manager is the case that exposes it, so that is
  // what this test installs.
  auto jobs = std::make_shared<ccs::app::JobManager>();
  std::atomic<int> callback_count{0};
  std::atomic<int> list_calls{0};
  // The callback runs on the WORKER thread, so nothing here may touch the test harness:
  // CHECK would race on failure_count() and std::cerr, which is a data race rather than a
  // defect in the code under test. Record observations and assert after shutdown().
  jobs->set_callback([&](const ccs::app::JobSnapshot& snapshot) {
    ++callback_count;
    // Re-entering the manager from the callback is exactly what a host does when it
    // re-renders the job list.
    (void)jobs->list();
    ++list_calls;
    (void)snapshot;
  });

  ccs::app::JobRequest request;
  request.operation = "probe";
  request.body = [](ccs::app::JobProgress&, const ccs::app::CancelToken&) {
    ccs::app::JobOutcome outcome;
    outcome.state = ccs::app::JobState::kSucceeded;
    return outcome;
  };

  const auto submitted = jobs->submit(std::move(request));
  // If submit deadlocked, we would never reach this line at all.
  jobs->shutdown();

  // Now that every thread has joined, the assertions cannot race the harness.
  CHECK(submitted.ok());
  CHECK(callback_count.load() >= 1);
  // The callback re-entered the manager without deadlocking, which is the property the
  // unique_lock in submit() exists to provide.
  CHECK(list_calls.load() >= 1);
}

TEST_CASE("a job that fails returns an error rather than hanging") {
  auto jobs = std::make_shared<ccs::app::JobManager>();
  ccs::app::JobRequest request;
  request.operation = "probe";
  request.body = [](ccs::app::JobProgress&, const ccs::app::CancelToken&) {
    ccs::app::JobOutcome outcome;
    outcome.state = ccs::app::JobState::kFailed;
    outcome.error = ccs::core::Error::make(ccs::core::ErrorCode::kInvalidArgument, "probe");
    return outcome;
  };
  const auto submitted = jobs->submit(std::move(request));
  CHECK(submitted.ok());
  if (submitted.ok()) {
    jobs->wait_until_idle();
    const auto snapshot = jobs->get(*submitted);
    // get() returns std::optional, so absence is the failure signal.
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
      CHECK(snapshot->state == ccs::app::JobState::kFailed);
    }
  }
  jobs->shutdown();
}

CCS_TEST_MAIN()
