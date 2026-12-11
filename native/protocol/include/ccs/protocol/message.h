// Protocol envelope and message shapes.
//
// Mirrors 03-数据模型与通信协议.md exactly:
//   request : {protocolVersion, kind:"request", requestId, method, params}
//   response: {protocolVersion, kind:"response", requestId, ok, result | error}
//   event   : {protocolVersion, kind:"event", event, sequence, jobId, projectVersion, payload}
//
// A success response carries `result` and no `error`; a failure carries `error` and no
// `result`.  The two are never both present, which the parser enforces rather than
// trusting the sender.
#ifndef CCS_PROTOCOL_MESSAGE_H_
#define CCS_PROTOCOL_MESSAGE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ccs/core/result.h"
#include "nlohmann/json.hpp"

namespace ccs::protocol {

using Json = nlohmann::json;

// Current wire version.  A frontend that sends anything else is rejected with
// UNSUPPORTED_PROTOCOL instead of being misinterpreted.
constexpr int kProtocolVersion = 1;

// Hard limits that keep a malformed or hostile message from allocating the machine.
constexpr std::size_t kMaxMessageBytes = 32u * 1024u * 1024u;  // 32 MiB
constexpr std::size_t kMaxRequestIdLength = 256;
constexpr std::size_t kMaxMethodLength = 128;
constexpr std::size_t kMaxArrayElements = 1'000'000;

enum class MessageKind : std::uint8_t { kRequest, kResponse, kEvent };

struct Request {
  int protocol_version = kProtocolVersion;
  std::string request_id;
  std::string method;
  Json params = Json::object();
};

struct ResponseError {
  std::string code;
  std::string message;
  std::string details;
  bool retryable = false;
};

struct Response {
  int protocol_version = kProtocolVersion;
  std::string request_id;
  bool ok = false;
  Json result = Json::object();
  std::optional<ResponseError> error;
};

struct Event {
  int protocol_version = kProtocolVersion;
  std::string event;
  std::uint64_t sequence = 0;
  std::string job_id;              // empty when not job scoped
  std::int64_t project_version = -1;  // -1 when not project scoped
  Json payload = Json::object();
};

// Parse and validate a request.  Rejects unknown `kind`, wrong protocol version,
// missing/oversized ids and invalid JSON with a specific error code so the host can
// return UNSUPPORTED_PROTOCOL rather than a generic failure.
[[nodiscard]] core::Result<Request> parse_request(const std::string& utf8_json);

// Serialise the three message shapes.
[[nodiscard]] std::string to_json_string(const Response& response);
[[nodiscard]] std::string to_json_string(const Event& event);

// Builders.
[[nodiscard]] Response make_success(const std::string& request_id, Json result);
[[nodiscard]] Response make_failure(const std::string& request_id, const core::Error& error);
[[nodiscard]] Response make_failure(const std::string& request_id, const std::string& code,
                                    const std::string& message, bool retryable = false);

}  // namespace ccs::protocol

#endif  // CCS_PROTOCOL_MESSAGE_H_
