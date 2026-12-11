// WebView2 host.
//
// The threading rules from 02-系统架构与模块边界.md §4 are structural here:
//
//   * the WebView2 environment, controller and all COM objects are created and used
//     ONLY on the STA UI thread that owns the message pump;
//   * WebMessageReceived does validation and dispatch only -- it never scans, renders
//     or waits, because doing so would block the message pump and deadlock the
//     controller's own callbacks;
//   * worker threads post results back to the UI thread, which is the only place that
//     calls PostWebMessageAsJson.
//
// The app origin is a fixed https:// URL served entirely from embedded resources, so
// the packaged application is fully offline and never fetches remote script.
#ifndef CCS_HOST_WEBVIEW_HOST_H_
#define CCS_HOST_WEBVIEW_HOST_H_

#include <windows.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "ccs/core/result.h"

namespace ccs::host {

// Fixed origin.  The `.invalid` TLD is reserved by RFC 2606, so it can never resolve
// to a real host even if navigation escaping were attempted.
constexpr wchar_t kAppOrigin[] = L"https://app.comiccollage.invalid";

// An embedded resource: the packaged frontend, served from memory.
struct EmbeddedResource {
  std::string path;      // e.g. "/index.html", "/assets/app-abc123.js"
  std::string mime_type; // e.g. "text/html", "text/javascript"
  std::string body;
  // Content-Encoding the body is already in ("br" or "gzip"), or empty.  Serving a
  // pre-compressed asset avoids re-compressing it per request.
  std::string content_encoding;
};

// Receives validated messages from the page.  Called on the UI thread.
using MessageHandler =
    std::function<void(const std::string& request_json, std::string& response_json)>;
using DirectoryDropHandler = std::function<void(const std::string& path)>;

// Serves a dynamic resource (a render preview) that is not part of the embedded corpus.
//
// 02 §5 requires previews to travel as URLs rather than Base64 in JSON, which means the
// host has to answer `<origin>/preview/<id>` from the preview cache. Without this hook the
// URL the router produced had no server behind it: the request 404'd and the canvas showed
// nothing. `path` is the request path with the origin already stripped.
//
// Returning false means "not mine", so the embedded corpus is consulted next. The
// implementation must only resolve opaque cache ids -- 03 §5 forbids mapping a URL onto a
// directory or proxying an arbitrary URL.
using DynamicResourceProvider = std::function<bool(
    const std::string& path, std::vector<std::uint8_t>& bytes, std::string& mime_type)>;

// A unit of work to run later on the UI thread.  Used to move a modal folder dialog OUT of
// WebView2's WebMessageReceived callback: the callback returns first, then the pump runs
// this, so no nested modal loop ever re-enters the controller.
using DeferredTask = std::function<void()>;

struct HostOptions {
  std::wstring title = L"漫画拼贴打印";
  int width = 1440;
  int height = 920;
  // LocalAppData user-data folder.  The docs require this to live outside the EXE
  // directory so a read-only install still works.
  std::wstring user_data_folder;
  // Resource corpus keyed by request path.
  std::vector<EmbeddedResource> resources;
  bool enable_devtools = false;
};

class WebViewHost {
 public:
  WebViewHost();
  ~WebViewHost();

  WebViewHost(const WebViewHost&) = delete;
  WebViewHost& operator=(const WebViewHost&) = delete;

  // Create the window and the WebView2 environment.  Returns RUNTIME_UNAVAILABLE with
  // a user-facing message when the Evergreen Runtime is missing, so the caller can
  // show a native prompt instead of an empty window.
  [[nodiscard]] core::Result<void> create(HINSTANCE instance, const HostOptions& options);

  // Send a message (response or event JSON) to the page.  UI thread only.
  void post_to_page(const std::string& json);

  // Post an event from any thread.  Marshals onto the UI thread internally, because
  // WebView2 forbids touching the controller from a worker.
  void post_event(const std::string& event_json);

  // Registered before create(); invoked on the UI thread for each page message.
  void set_message_handler(MessageHandler handler);
  void set_directory_drop_handler(DirectoryDropHandler handler);

  // Registered before create(); answers URLs that are not in the embedded corpus.
  void set_dynamic_resource_provider(DynamicResourceProvider provider);

  // Post work to run on the UI thread after the current message finishes. Safe to call
  // from anywhere, including from inside a WebView2 callback. This is how a modal dialog
  // is opened without re-entering the message pump.
  void post_deferred(DeferredTask task);

  // Run the message loop until the window closes.
  [[nodiscard]] int run();

  // Request the controlled shutdown sequence: stop accepting work, cancel tasks, then
  // release COM objects.  Called from WM_CLOSE.
  void request_close();

  [[nodiscard]] HWND window() const;

  // Called from the window procedure for the marshalled-event message.
  void drain_pending_event(LPARAM parameter);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Check whether the WebView2 Evergreen Runtime is installed.  Used at startup so a
// missing runtime produces a native dialog with the official download link rather than
// a window that never finishes loading.
[[nodiscard]] bool webview2_runtime_available();

// The official runtime download page, shown in the native prompt.
constexpr wchar_t kRuntimeDownloadUrl[] =
    L"https://developer.microsoft.com/microsoft-edge/webview2/";

}  // namespace ccs::host

#endif  // CCS_HOST_WEBVIEW_HOST_H_
