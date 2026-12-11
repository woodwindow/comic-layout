#include "ccs/protocol/message.h"

#include <string>

namespace ccs::protocol {
namespace {

core::Error invalid(const std::string& message, const std::string& details = {}) {
  return core::Error::make(core::ErrorCode::kInvalidArgument, message, details);
}

core::Error unsupported_protocol(const std::string& message, const std::string& details = {}) {
  return core::Error::make(core::ErrorCode::kUnsupportedProtocol, message, details);
}

}  // namespace

core::Result<Request> parse_request(const std::string& utf8_json) {
  if (utf8_json.size() > kMaxMessageBytes) {
    return invalid("消息超过大小上限。",
                   "bytes=" + std::to_string(utf8_json.size()));
  }
  if (utf8_json.empty()) {
    return invalid("消息为空。");
  }

  Json document = Json::parse(utf8_json, nullptr, false);
  if (document.is_discarded()) {
    return invalid("消息不是合法 JSON。");
  }
  if (!document.is_object()) {
    return invalid("消息必须是 JSON 对象。");
  }

  // kind: only "request" is accepted on this entry point.  A response or event
  // arriving here means the peer is confused, which is worth naming precisely.
  if (!document.contains("kind") || !document["kind"].is_string()) {
    return invalid("缺少 kind 字段。");
  }
  const std::string kind = document["kind"].get<std::string>();
  if (kind != "request") {
    return invalid("此通道只接受 request 消息。", "kind=" + kind);
  }

  Request request;

  if (!document.contains("protocolVersion") || !document["protocolVersion"].is_number_integer()) {
    return invalid("缺少 protocolVersion 字段。");
  }
  request.protocol_version = document["protocolVersion"].get<int>();
  if (request.protocol_version != kProtocolVersion) {
    return unsupported_protocol(
        "协议版本不受支持。",
        "expected=" + std::to_string(kProtocolVersion) +
            "; received=" + std::to_string(request.protocol_version));
  }

  if (!document.contains("requestId") || !document["requestId"].is_string()) {
    return invalid("缺少 requestId 字段。");
  }
  request.request_id = document["requestId"].get<std::string>();
  if (request.request_id.empty() || request.request_id.size() > kMaxRequestIdLength) {
    return invalid("requestId 长度无效。",
                   "length=" + std::to_string(request.request_id.size()));
  }

  if (!document.contains("method") || !document["method"].is_string()) {
    return invalid("缺少 method 字段。");
  }
  request.method = document["method"].get<std::string>();
  if (request.method.empty() || request.method.size() > kMaxMethodLength) {
    return invalid("method 长度无效。", "length=" + std::to_string(request.method.size()));
  }

  if (document.contains("params")) {
    if (!document["params"].is_object()) {
      return invalid("params 必须是 JSON 对象。");
    }
    request.params = document["params"];
  }
  return request;
}

std::string to_json_string(const Response& response) {
  Json document;
  document["protocolVersion"] = response.protocol_version;
  document["kind"] = "response";
  document["requestId"] = response.request_id;
  document["ok"] = response.ok;
  if (response.ok) {
    // A success response NEVER carries an error object.
    document["result"] = response.result;
  } else {
    Json error = Json::object();
    if (response.error.has_value()) {
      error["code"] = response.error->code;
      error["message"] = response.error->message;
      if (!response.error->details.empty()) {
        error["details"] = response.error->details;
      }
      error["retryable"] = response.error->retryable;
    } else {
      error["code"] = "INTERNAL_ERROR";
      error["message"] = "未提供错误详情。";
      error["retryable"] = false;
    }
    document["error"] = error;
  }
  return document.dump(-1, ' ', false, Json::error_handler_t::replace);
}

std::string to_json_string(const Event& event) {
  Json document;
  document["protocolVersion"] = event.protocol_version;
  document["kind"] = "event";
  document["event"] = event.event;
  document["sequence"] = event.sequence;
  if (!event.job_id.empty()) {
    document["jobId"] = event.job_id;
  }
  if (event.project_version >= 0) {
    document["projectVersion"] = event.project_version;
  }
  document["payload"] = event.payload;
  return document.dump(-1, ' ', false, Json::error_handler_t::replace);
}

Response make_success(const std::string& request_id, Json result) {
  Response response;
  response.request_id = request_id;
  response.ok = true;
  response.result = std::move(result);
  response.error.reset();
  return response;
}

Response make_failure(const std::string& request_id, const core::Error& error) {
  Response response;
  response.request_id = request_id;
  response.ok = false;
  response.result = Json::object();
  ResponseError converted;
  converted.code = core::error_code_name(error.code);
  converted.message = error.message;
  converted.details = error.details;
  converted.retryable = error.retryable;
  response.error = std::move(converted);
  return response;
}

Response make_failure(const std::string& request_id, const std::string& code,
                      const std::string& message, bool retryable) {
  Response response;
  response.request_id = request_id;
  response.ok = false;
  response.result = Json::object();
  ResponseError converted;
  converted.code = code;
  converted.message = message;
  converted.retryable = retryable;
  response.error = std::move(converted);
  return response;
}

}  // namespace ccs::protocol
