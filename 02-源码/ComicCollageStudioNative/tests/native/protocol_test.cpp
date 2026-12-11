// Protocol envelope conformance.
//
// 03-数据模型与通信协议.md §2 and §4 define the wire shape and the error codes.  These
// tests pin the parts that are easy to get subtly wrong and expensive to debug later:
// a success response must never carry an error, a failure must never carry a result,
// and an unknown protocol version must be rejected by name rather than misinterpreted.
#include <string>

#include "ccs/protocol/message.h"
#include "test.h"

using ccs::protocol::Event;
using ccs::protocol::kProtocolVersion;
using ccs::protocol::make_failure;
using ccs::protocol::make_success;
using ccs::protocol::parse_request;
using ccs::protocol::Request;
using ccs::protocol::Response;
using ccs::protocol::to_json_string;
using Json = ccs::protocol::Json;

namespace {

std::string request_json(const std::string& request_id, const std::string& method,
                         const std::string& params = "{}", int version = kProtocolVersion) {
  return "{\"protocolVersion\":" + std::to_string(version) +
         ",\"kind\":\"request\",\"requestId\":\"" + request_id + "\",\"method\":\"" + method +
         "\",\"params\":" + params + "}";
}

}  // namespace

TEST_CASE("a well-formed request parses") {
  const auto parsed = parse_request(request_json(
      "req-17", "plans.build",
      R"({"projectId":"project-1","expectedProjectVersion":7,"recipeId":"recipe-1"})"));
  CHECK(parsed.ok());
  if (!parsed.ok()) {
    std::printf("  %s\n", parsed.error().message.c_str());
    return;
  }
  CHECK_EQ(parsed->request_id, std::string("req-17"));
  CHECK_EQ(parsed->method, std::string("plans.build"));
  CHECK_EQ(parsed->protocol_version, kProtocolVersion);
  CHECK_EQ(parsed->params.at("expectedProjectVersion").get<int>(), 7);
}

TEST_CASE("a wrong protocol version is rejected as UNSUPPORTED_PROTOCOL") {
  const auto parsed = parse_request(request_json("req-1", "app.initialize", "{}", 99));
  CHECK(!parsed.ok());
  if (!parsed.ok()) {
    CHECK(parsed.error().code == ccs::core::ErrorCode::kUnsupportedProtocol);
    // The error names both the expected and the received version so a mismatch is
    // diagnosable without a debugger.
    CHECK(parsed.error().details.find("expected=1") != std::string::npos);
    CHECK(parsed.error().details.find("received=99") != std::string::npos);
  }
}

TEST_CASE("non-request kinds are refused on the request entry point") {
  for (const char* kind : {"response", "event", "bogus"}) {
    const std::string json = std::string("{\"protocolVersion\":1,\"kind\":\"") + kind +
                             "\",\"requestId\":\"r\",\"method\":\"m\",\"params\":{}}";
    const auto parsed = parse_request(json);
    CHECK(!parsed.ok());
    if (!parsed.ok()) {
      CHECK(parsed.error().code == ccs::core::ErrorCode::kInvalidArgument);
    }
  }
}

TEST_CASE("malformed input is rejected rather than guessed at") {
  CHECK(!parse_request("").ok());
  CHECK(!parse_request("not json").ok());
  CHECK(!parse_request("[]").ok());
  CHECK(!parse_request("null").ok());
  // Missing required fields.
  CHECK(!parse_request(R"({"kind":"request"})").ok());
  CHECK(!parse_request(R"({"protocolVersion":1,"kind":"request"})").ok());
  CHECK(!parse_request(R"({"protocolVersion":1,"kind":"request","requestId":"r"})").ok());
  // params must be an object.
  CHECK(!parse_request(request_json("r", "m", "[]")).ok());
  CHECK(!parse_request(request_json("r", "m", "\"str\"")).ok());
}

TEST_CASE("oversized identifiers are rejected") {
  const std::string long_id(300, 'x');
  CHECK(!parse_request(request_json(long_id, "app.initialize")).ok());
  const std::string long_method(200, 'm');
  CHECK(!parse_request(request_json("r", long_method)).ok());
  CHECK(!parse_request(request_json("", "app.initialize")).ok());
}

TEST_CASE("a success response carries result and never an error") {
  Response response = make_success("req-17", Json{{"planId", "plan-4"}, {"planVersion", 1}});
  const std::string json = to_json_string(response);
  const Json document = Json::parse(json);
  CHECK_EQ(document.at("protocolVersion").get<int>(), kProtocolVersion);
  CHECK_EQ(document.at("kind").get<std::string>(), std::string("response"));
  CHECK_EQ(document.at("requestId").get<std::string>(), std::string("req-17"));
  CHECK(document.at("ok").get<bool>());
  CHECK(document.contains("result"));
  CHECK(!document.contains("error"));
  CHECK_EQ(document.at("result").at("planId").get<std::string>(), std::string("plan-4"));
}

TEST_CASE("a failure response carries error and never a result") {
  const auto error = ccs::core::Error::make(ccs::core::ErrorCode::kStaleVersion,
                                            "计划版本已过期。", "expected=7; actual=5", true);
  Response response = make_failure("req-18", error);
  const std::string json = to_json_string(response);
  const Json document = Json::parse(json);
  CHECK_EQ(document.at("ok").get<bool>(), false);
  CHECK(document.contains("error"));
  CHECK(!document.contains("result"));
  CHECK_EQ(document.at("error").at("code").get<std::string>(), std::string("STALE_VERSION"));
  CHECK_EQ(document.at("error").at("retryable").get<bool>(), true);
}

TEST_CASE("error codes serialise with their documented wire names") {
  using ccs::core::ErrorCode;
  const std::vector<std::pair<ErrorCode, const char*>> expected = {
      {ErrorCode::kInvalidArgument, "INVALID_ARGUMENT"},
      {ErrorCode::kUnsupportedProtocol, "UNSUPPORTED_PROTOCOL"},
      {ErrorCode::kStaleVersion, "STALE_VERSION"},
      {ErrorCode::kSourceChanged, "SOURCE_CHANGED"},
      {ErrorCode::kAssetMissing, "ASSET_MISSING"},
      {ErrorCode::kUnsupportedFormat, "UNSUPPORTED_FORMAT"},
      {ErrorCode::kOutputConflict, "OUTPUT_CONFLICT"},
      {ErrorCode::kUnsafePath, "UNSAFE_PATH"},
      {ErrorCode::kPermissionDenied, "PERMISSION_DENIED"},
      {ErrorCode::kDiskFull, "DISK_FULL"},
      {ErrorCode::kMemoryLimit, "MEMORY_LIMIT"},
      {ErrorCode::kPdfPasswordRequired, "PDF_PASSWORD_REQUIRED"},
      {ErrorCode::kPdfError, "PDF_ERROR"},
      {ErrorCode::kRuntimeUnavailable, "RUNTIME_UNAVAILABLE"},
      {ErrorCode::kInternalError, "INTERNAL_ERROR"},
      {ErrorCode::kCancelled, "CANCELLED"},
  };
  for (const auto& [code, name] : expected) {
    Response response = make_failure("r", ccs::core::Error::make(code, "m"));
    const Json document = Json::parse(to_json_string(response));
    CHECK_EQ(document.at("error").at("code").get<std::string>(), std::string(name));
  }
}

TEST_CASE("an event carries its sequence, job and payload") {
  Event event;
  event.event = "job.progress";
  event.sequence = 12;
  event.job_id = "job-2";
  event.project_version = 7;
  event.payload = Json{{"state", "running"}, {"phase", "rendering"}, {"completed", 3},
                       {"total", 10}};
  const std::string json = to_json_string(event);
  const Json document = Json::parse(json);
  CHECK_EQ(document.at("kind").get<std::string>(), std::string("event"));
  CHECK_EQ(document.at("event").get<std::string>(), std::string("job.progress"));
  CHECK_EQ(document.at("sequence").get<int>(), 12);
  CHECK_EQ(document.at("jobId").get<std::string>(), std::string("job-2"));
  CHECK_EQ(document.at("projectVersion").get<int>(), 7);
  CHECK_EQ(document.at("payload").at("completed").get<int>(), 3);
}

TEST_CASE("an event without a job omits the job fields rather than sending null") {
  Event event;
  event.event = "app.closing";
  event.sequence = 1;
  event.payload = Json::object();
  const Json document = Json::parse(to_json_string(event));
  CHECK(!document.contains("jobId"));
  CHECK(!document.contains("projectVersion"));
}

TEST_CASE("unknown total serialises as null, not zero") {
  // The docs require an unknown total to be null so the UI cannot divide by zero or
  // show a false 100%.
  Event event;
  event.event = "job.progress";
  event.sequence = 1;
  event.job_id = "job-1";
  event.payload = Json{{"state", "running"}, {"completed", 0}, {"total", nullptr}};
  const Json document = Json::parse(to_json_string(event));
  CHECK(document.at("payload").at("total").is_null());
  CHECK(!document.at("payload").at("total").is_number());
}

CCS_TEST_MAIN()
