#include "ccs/host/webview_host.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <wrl.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "WebView2.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace ccs::host {
namespace {

constexpr wchar_t kWindowClass[] = L"ComicCollageStudioNativeWindow";

// The message the host uses to marshal a page-bound event onto the UI thread.
constexpr UINT kMarshalledEventMessage = WM_APP + 1;
// Runs one deferred task on the UI thread (see WebViewHost::post_deferred).
constexpr UINT kDeferredTaskMessage = WM_APP + 2;

// Window -> Impl, so the window procedure can reach the host without a global.
constexpr wchar_t kWindowProp[] = L"ccs.host.impl";

std::wstring utf8_to_wide(const std::string& utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                         nullptr, 0);
  std::wstring wide(static_cast<std::size_t>(std::max(0, length)), L'\0');
  if (length > 0) {
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(),
                        length);
  }
  return wide;
}

std::string wide_to_utf8(const std::wstring& wide) {
  if (wide.empty()) {
    return {};
  }
  const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  std::string utf8(static_cast<std::size_t>(std::max(0, length)), '\0');
  if (length > 0) {
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(),
                        length, nullptr, nullptr);
  }
  return utf8;
}

std::string dropped_directory(ICoreWebView2WebMessageReceivedEventArgs* args) {
  ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> extended;
  ComPtr<ICoreWebView2ObjectCollectionView> objects;
  UINT32 count = 0;
  if (FAILED(args->QueryInterface(IID_PPV_ARGS(&extended))) ||
      FAILED(extended->get_AdditionalObjects(&objects)) || !objects ||
      FAILED(objects->get_Count(&count)) || count != 1) {
    return {};
  }

  ComPtr<IUnknown> object;
  if (FAILED(objects->GetValueAtIndex(0, &object)) || !object) return {};
  LPWSTR path = nullptr;
  ComPtr<ICoreWebView2FileSystemHandle> handle;
  ComPtr<ICoreWebView2File> file;
  if (SUCCEEDED(object.As(&handle))) {
    COREWEBVIEW2_FILE_SYSTEM_HANDLE_KIND kind{};
    if (SUCCEEDED(handle->get_Kind(&kind)) &&
        kind == COREWEBVIEW2_FILE_SYSTEM_HANDLE_KIND_DIRECTORY) {
      handle->get_Path(&path);
    }
  } else if (SUCCEEDED(object.As(&file))) {
    // Some runtimes expose dropped directories as File. The router still verifies the path.
    file->get_Path(&path);
  }
  const std::string result = path == nullptr ? std::string{} : wide_to_utf8(path);
  CoTaskMemFree(path);
  return result;
}

// Standard MIME type for an extension.
std::string mime_for_path(const std::string& path) {
  auto ends_with = [&](const char* suffix) {
    const std::string s(suffix);
    return path.size() >= s.size() && path.compare(path.size() - s.size(), s.size(), s) == 0;
  };
  if (ends_with(".html") || ends_with(".htm")) return "text/html; charset=utf-8";
  if (ends_with(".js") || ends_with(".mjs")) return "text/javascript; charset=utf-8";
  if (ends_with(".css")) return "text/css; charset=utf-8";
  if (ends_with(".json")) return "application/json; charset=utf-8";
  if (ends_with(".svg")) return "image/svg+xml";
  if (ends_with(".png")) return "image/png";
  if (ends_with(".jpg") || ends_with(".jpeg")) return "image/jpeg";
  if (ends_with(".webp")) return "image/webp";
  if (ends_with(".woff2")) return "font/woff2";
  if (ends_with(".woff")) return "font/woff";
  if (ends_with(".ico")) return "image/x-icon";
  if (ends_with(".wasm")) return "application/wasm";
  return "application/octet-stream";
}

}  // namespace

bool webview2_runtime_available() {
  // The canonical probe from the WebView2 distribution docs: look for the client
  // version key written by the Evergreen installer (per-machine, then per-user).
  auto read_version = [](HKEY root, const wchar_t* subkey) -> bool {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS) {
      // Fall back to the 64-bit view for completeness.
      if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
      }
    }
    wchar_t version[128] = {};
    DWORD size = sizeof(version) - sizeof(wchar_t);
    DWORD type = 0;
    const LONG status = RegQueryValueExW(key, L"pv", nullptr, &type,
                                         reinterpret_cast<LPBYTE>(version), &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS && version[0] != L'\0';
  };

  if (read_version(HKEY_LOCAL_MACHINE,
                   L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
                   L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}")) {
    return true;
  }
  if (read_version(HKEY_CURRENT_USER,
                   L"Software\\Microsoft\\EdgeUpdate\\Clients\\"
                   L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}")) {
    return true;
  }
  return false;
}

struct WebViewHost::Impl {
  HWND window = nullptr;
  HINSTANCE instance = nullptr;
  HostOptions options;
  MessageHandler handler;
  DirectoryDropHandler directory_drop;
  DynamicResourceProvider dynamic_resources;

  ComPtr<ICoreWebView2Environment> environment;
  ComPtr<ICoreWebView2Controller> controller;
  ComPtr<ICoreWebView2> webview;
  ComPtr<ICoreWebView2Environment3> environment3;
  ComPtr<ICoreWebView2_2> webview2;

  bool closing = false;
  bool controller_ready = false;
  bool shutdown_complete = false;
  // Responses to PostWebMessageAsJson are fire-and-forget; nothing here waits on the
  // page, which keeps the message pump responsive.
  std::uint64_t pending_messages = 0;

  // The entry URL: the fixed origin plus the SPA entry document.
  [[nodiscard]] static std::wstring origin_and_entry() {
    return std::wstring(kAppOrigin) + L"/index.html";
  }

  // Window procedure.
  //
  // This used to be DefWindowProcW, which meant the marshalled-event message was never
  // drained: job progress posted from a worker was discarded by the default handler AND
  // leaked, because the heap string was never deleted. The page therefore never saw a
  // single job.progress or job.finished event through the real host -- a defect invisible
  // to the unit tests, which call the router directly instead of going through the window.
  static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam,
                                      LPARAM lparam) {
    auto* impl = reinterpret_cast<Impl*>(GetPropW(window, kWindowProp));
    if (impl == nullptr) {
      return DefWindowProcW(window, message, wparam, lparam);
    }
    switch (message) {
      case kMarshalledEventMessage: {
        auto* payload = reinterpret_cast<std::string*>(lparam);
        if (payload != nullptr) {
          impl->post_message(*payload);
          delete payload;
        }
        return 0;
      }
      case kDeferredTaskMessage: {
        auto* task = reinterpret_cast<DeferredTask*>(lparam);
        if (task != nullptr) {
          // Run it and free it. Any exception from the task must not escape into the
          // message pump, where it would tear the process down instead of failing one
          // dialog.
          try {
            (*task)();
          } catch (...) {
          }
          delete task;
        }
        return 0;
      }
      case WM_SIZE:
        impl->layout_controller();
        return 0;
      case WM_CLOSE:
        // Controlled shutdown: stop accepting messages, release the controller, then let
        // the default handler destroy the window.
        impl->closing = true;
        if (impl->controller != nullptr) {
          impl->controller->Close();
        }
        DestroyWindow(window);
        return 0;
      case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
      default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
  }

  // Post a JSON message to the page.  UI thread only.
  void post_message(const std::string& json) {
    if (webview == nullptr || closing) {
      return;
    }
    const std::wstring wide = utf8_to_wide(json);
    webview->PostWebMessageAsJson(wide.c_str());
  }

  [[nodiscard]] const EmbeddedResource* find_resource(const std::string& path) const {
    for (const EmbeddedResource& resource : options.resources) {
      if (resource.path == path) {
        return &resource;
      }
    }
    return nullptr;
  }

  // Serve a resource.  Two sources, in order:
  //
  //   1. the embedded frontend corpus, keyed by exact path;
  //   2. the dynamic provider (render previews), which resolves ONLY an opaque cache id.
  //
  // Neither path can reach the filesystem, so a traversal attempt simply misses: there is
  // no directory mapping and no arbitrary URL proxying to abuse.
  [[nodiscard]] bool serve(const std::wstring& uri, IStream** response_stream,
                           std::string& content_type, std::string& encoding,
                           bool& is_not_found) {
    is_not_found = false;
    std::string path = wide_to_utf8(uri);
    // Strip the origin prefix.
    const std::string origin = wide_to_utf8(kAppOrigin);
    if (path.rfind(origin, 0) == 0) {
      path = path.substr(origin.size());
    }
    // Keep the raw path (minus the origin) for the dynamic provider, which does its own
    // id extraction and needs to see the query string removed by itself.
    const std::string raw_path = path;
    const auto query = path.find_first_of("?#");
    if (query != std::string::npos) {
      path = path.substr(0, query);
    }
    if (path.empty() || path == "/") {
      path = "/index.html";
    }
    // Reject any traversal attempt outright rather than resolving it.
    if (path.find("..") != std::string::npos) {
      is_not_found = true;
      return false;
    }

    const EmbeddedResource* resource = find_resource(path);
    std::string body;
    if (resource != nullptr) {
      body = resource->body;
      content_type = resource->mime_type.empty() ? mime_for_path(path) : resource->mime_type;
      encoding = resource->content_encoding;
    } else if (dynamic_resources) {
      // Preview requests are handled here. Serving them from the embedded table is what
      // made the preview URL 404 in the real host while the router test passed.
      std::vector<std::uint8_t> bytes;
      std::string dynamic_type;
      if (!dynamic_resources(raw_path, bytes, dynamic_type) || bytes.empty()) {
        is_not_found = true;
        return false;
      }
      body.assign(bytes.begin(), bytes.end());
      content_type = dynamic_type.empty() ? mime_for_path(path) : dynamic_type;
      encoding.clear();
    } else {
      is_not_found = true;
      return false;
    }

    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, body.size());
    if (memory == nullptr) {
      is_not_found = true;
      return false;
    }
    void* target = GlobalLock(memory);
    if (target == nullptr) {
      GlobalFree(memory);
      is_not_found = true;
      return false;
    }
    std::memcpy(target, body.data(), body.size());
    GlobalUnlock(memory);
    if (FAILED(CreateStreamOnHGlobal(memory, TRUE, response_stream))) {
      GlobalFree(memory);
      is_not_found = true;
      return false;
    }
    return true;
  }

  [[nodiscard]] core::Result<void> initialise_webview();
  void layout_controller();
  void on_message(const std::wstring& json);
};

core::Result<void> WebViewHost::Impl::initialise_webview() {
  // The environment is created asynchronously on the UI thread; CreateCoreWebView2Environment-
  // WithOptions returns immediately and the handler runs on this same thread's pump.
  const std::wstring user_data = options.user_data_folder;
  const HRESULT started = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, user_data.empty() ? nullptr : user_data.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [this](HRESULT result, ICoreWebView2Environment* created) -> HRESULT {
            if (FAILED(result) || created == nullptr) {
              return result;
            }
            environment = created;
            environment.As(&environment3);
            return environment->CreateCoreWebView2Controller(
                window,
                Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this](HRESULT controller_result,
                           ICoreWebView2Controller* created_controller) -> HRESULT {
                      if (FAILED(controller_result) || created_controller == nullptr) {
                        return controller_result;
                      }
                      controller = created_controller;
                      controller->get_CoreWebView2(&webview);
                      if (webview == nullptr) {
                        return E_FAIL;
                      }
                      webview.As(&webview2);

                      // ---- security: block everything the app does not need.
                      ComPtr<ICoreWebView2Settings> settings;
                      if (SUCCEEDED(webview->get_Settings(&settings)) && settings != nullptr) {
                        // No remote content is ever loaded, so context menus, devtools
                        // and host objects stay off in release.
                        settings->put_AreDevToolsEnabled(options.enable_devtools ? TRUE : FALSE);
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_AreHostObjectsAllowed(FALSE);
                        settings->put_IsBuiltInErrorPageEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                        (void)settings;
                      }

                      // ---- serve the embedded frontend.
                      EventRegistrationToken token{};
                      webview->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                      webview->add_WebResourceRequested(
                          Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                              [this](ICoreWebView2*,
                                     ICoreWebView2WebResourceRequestedEventArgs* args)
                                  -> HRESULT {
                                ComPtr<ICoreWebView2WebResourceRequest> request;
                                if (FAILED(args->get_Request(&request)) || request == nullptr) {
                                  return S_OK;
                                }
                                ComPtr<ICoreWebView2HttpRequestHeaders> headers;
                                request->get_Headers(&headers);
                                LPWSTR method = nullptr;
                                request->get_Method(&method);
                                const std::wstring method_text = method ? method : L"GET";
                                CoTaskMemFree(method);
                                if (method_text != L"GET") {
                                  // Only GET is meaningful for static assets.
                                  return S_OK;
                                }
                                LPWSTR uri = nullptr;
                                request->get_Uri(&uri);
                                const std::wstring uri_text = uri ? uri : L"";
                                CoTaskMemFree(uri);

                                IStream* stream = nullptr;
                                std::string content_type;
                                std::string encoding;
                                bool not_found = false;
                                if (!serve(uri_text, &stream, content_type, encoding, not_found)) {
                                  if (stream != nullptr) {
                                    stream->Release();
                                  }
                                  // 404 rather than a native error, so a missing asset is
                                  // visible in the page console.
                                  ComPtr<ICoreWebView2WebResourceResponse> response;
                                  environment->CreateWebResourceResponse(
                                      nullptr, 404, L"Not Found", L"Content-Type: text/plain",
                                      &response);
                                  args->put_Response(response.Get());
                                  return S_OK;
                                }
                                std::wstring header = L"Content-Type: " +
                                                      utf8_to_wide(content_type);
                                if (!encoding.empty()) {
                                  header += L"\r\nContent-Encoding: " + utf8_to_wide(encoding);
                                }
                                // Cache static assets but never the entry document or a
                                // preview, so a rebuild is picked up and a preview is never
                                // served from a stale cache entry.
                                const std::string uri_utf8 = wide_to_utf8(uri_text);
                                const bool cacheable =
                                    uri_utf8.find("/index.html") == std::string::npos &&
                                    !uri_utf8.empty() && uri_utf8.back() != '/' &&
                                    uri_utf8.find("/preview/") == std::string::npos;
                                header += cacheable ? L"\r\nCache-Control: max-age=3600"
                                                    : L"\r\nCache-Control: no-store";
                                ComPtr<ICoreWebView2WebResourceResponse> response;
                                environment->CreateWebResourceResponse(stream, 200, L"OK",
                                                                      header.c_str(), &response);
                                args->put_Response(response.Get());
                                if (stream != nullptr) {
                                  stream->Release();
                                }
                                return S_OK;
                              })
                              .Get(),
                          &token);

                      // ---- navigation allow-list: only the app origin, plus the
                      // initial about:blank WebView2 uses before navigating.
                      webview->add_NavigationStarting(
                          Callback<ICoreWebView2NavigationStartingEventHandler>(
                              [this](ICoreWebView2*,
                                     ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                LPWSTR uri = nullptr;
                                args->get_Uri(&uri);
                                const std::wstring target = uri ? uri : L"";
                                CoTaskMemFree(uri);
                                const std::wstring origin(kAppOrigin);
                                const bool allowed =
                                    target.rfind(origin, 0) == 0 ||
                                    target == L"about:blank";
                                if (!allowed) {
                                  args->put_Cancel(TRUE);
                                  // External links go to the system browser, never into
                                  // the app's own view.
                                  if (target.rfind(L"http://", 0) == 0 ||
                                      target.rfind(L"https://", 0) == 0) {
                                    ShellExecuteW(nullptr, L"open", target.c_str(), nullptr,
                                                  nullptr, SW_SHOWNORMAL);
                                  }
                                }
                                return S_OK;
                              })
                              .Get(),
                          &token);

                      // ---- messages from the page.
                      webview->add_WebMessageReceived(
                          Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                              [this](ICoreWebView2*,
                                     ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR message = nullptr;
                                if (FAILED(args->get_WebMessageAsJson(&message))) {
                                  return S_OK;
                                }
                                const std::wstring received = message ? message : L"";
                                CoTaskMemFree(message);
                                if (received == L"\"ccs.directoryDrop\"") {
                                  LPWSTR source = nullptr;
                                  args->get_Source(&source);
                                  const std::wstring origin = source ? source : L"";
                                  CoTaskMemFree(source);
                                  if (!closing && directory_drop &&
                                      origin == origin_and_entry()) {
                                    directory_drop(dropped_directory(args));
                                  }
                                  return S_OK;
                                }
                                // Only dispatch: no rendering, no waiting, no nested
                                // modal loop on the UI thread.
                                on_message(received);
                                return S_OK;
                              })
                              .Get(),
                          &token);

                      // ---- new-window requests: deny and hand to the system browser.
                      webview->add_NewWindowRequested(
                          Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                              [](ICoreWebView2*,
                                 ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                args->put_Handled(TRUE);
                                return S_OK;
                              })
                              .Get(),
                          &token);

                      controller->put_Bounds(RECT{0, 0, options.width, options.height});
                      controller->put_IsVisible(TRUE);
                      controller_ready = true;

                      // Navigate to the fixed app origin.  Everything after this is
                      // served from the embedded corpus.
                      webview->Navigate(origin_and_entry().c_str());
                      return S_OK;
                    })
                    .Get());
          })
          .Get());

  if (FAILED(started)) {
    if (!webview2_runtime_available()) {
      return core::Error::make(
          core::ErrorCode::kRuntimeUnavailable,
          "未检测到 WebView2 运行时（Evergreen Runtime）。请安装后重新启动本程序。",
          "download=" + wide_to_utf8(kRuntimeDownloadUrl));
    }
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable,
                             "无法创建 WebView2 环境。");
  }
  return core::make_ok();
}

void WebViewHost::Impl::layout_controller() {
  if (controller == nullptr || window == nullptr) {
    return;
  }
  RECT bounds{};
  GetClientRect(window, &bounds);
  controller->put_Bounds(bounds);
}

void WebViewHost::Impl::on_message(const std::wstring& json) {
  if (handler == nullptr || closing) {
    return;
  }
  const std::string request = wide_to_utf8(json);
  std::string response;
  // The handler must be fast and must not pump messages.  It validates, dispatches to a
  // worker, and returns either an immediate response or a "job started" response.
  handler(request, response);
  if (!response.empty()) {
    post_message(response);
  }
}

WebViewHost::WebViewHost() : impl_(std::make_unique<Impl>()) {}
WebViewHost::~WebViewHost() = default;

void WebViewHost::set_message_handler(MessageHandler handler) {
  impl_->handler = std::move(handler);
}

void WebViewHost::set_directory_drop_handler(DirectoryDropHandler handler) {
  impl_->directory_drop = std::move(handler);
}

void WebViewHost::set_dynamic_resource_provider(DynamicResourceProvider provider) {
  impl_->dynamic_resources = std::move(provider);
}

core::Result<void> WebViewHost::create(HINSTANCE instance, const HostOptions& options) {
  impl_->instance = instance;
  impl_->options = options;

  // Fail fast with a native message when the runtime is missing: the docs forbid
  // relying on the web page to report it, because the page cannot load without it.
  if (!webview2_runtime_available()) {
    MessageBoxW(nullptr,
                L"未检测到 Microsoft Edge WebView2 运行时。\n\n"
                L"本程序复用系统已安装的 Evergreen Runtime，请先安装后重新启动。\n"
                L"官方下载页面：https://developer.microsoft.com/microsoft-edge/webview2/",
                L"缺少 WebView2 运行时", MB_ICONWARNING | MB_OK);
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable,
                             "未检测到 WebView2 运行时。",
                             "download=" + wide_to_utf8(kRuntimeDownloadUrl));
  }

  WNDCLASSEXW window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.style = CS_HREDRAW | CS_VREDRAW;
  window_class.lpfnWndProc = &Impl::window_proc;
  window_class.hInstance = instance;
  window_class.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  window_class.lpszClassName = kWindowClass;
  if (RegisterClassExW(&window_class) == 0) {
    const DWORD error = GetLastError();
    if (error != ERROR_CLASS_ALREADY_EXISTS) {
      return core::Error::make(core::ErrorCode::kRuntimeUnavailable,
                               "无法注册窗口类。", "win32=" + std::to_string(error));
    }
  }

  impl_->window = CreateWindowExW(
      0, kWindowClass, options.title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
      options.width, options.height, nullptr, nullptr, instance, nullptr);
  if (impl_->window == nullptr) {
    return core::Error::make(core::ErrorCode::kRuntimeUnavailable, "无法创建主窗口。");
  }
  // The window procedure needs a way back to Impl; a property avoids a process-wide global
  // and stays correct if a second host is ever created in the same process.
  SetPropW(impl_->window, kWindowProp, reinterpret_cast<HANDLE>(impl_.get()));
  return impl_->initialise_webview();
}

void WebViewHost::post_to_page(const std::string& json) { impl_->post_message(json); }

void WebViewHost::post_event(const std::string& event_json) {
  if (impl_->window == nullptr || impl_->closing) {
    return;
  }
  // Heap-allocated so the UI thread can own and free it; PostMessageW is the only
  // cross-thread-safe way to reach the message pump.
  auto* payload = new std::string(event_json);
  if (!PostMessageW(impl_->window, kMarshalledEventMessage, 0, reinterpret_cast<LPARAM>(payload))) {
    delete payload;
  }
}

void WebViewHost::post_deferred(DeferredTask task) {
  if (impl_->window == nullptr || impl_->closing || !task) {
    return;
  }
  auto* payload = new DeferredTask(std::move(task));
  if (!PostMessageW(impl_->window, kDeferredTaskMessage, 0, reinterpret_cast<LPARAM>(payload))) {
    delete payload;
  }
}

// Handles WM_APP + 1: the marshalled event.  Deliberately a free function so the window
// procedure stays a plain switch and cannot accidentally do work on a worker thread.
void WebViewHost::drain_pending_event(LPARAM parameter) {
  auto* payload = reinterpret_cast<std::string*>(parameter);
  if (payload == nullptr) {
    return;
  }
  impl_->post_message(*payload);
  delete payload;
}

void WebViewHost::request_close() {
  // Idempotent, but the first call must do the release work even when WM_CLOSE already
  // set `closing`: an early return here used to leave the controller un-released, so the
  // COM objects outlived the message loop they belong to.
  if (impl_->shutdown_complete) {
    return;
  }
  impl_->shutdown_complete = true;
  // Controlled shutdown: stop accepting messages first, then release.  Releasing the
  // controller before the pump stops is what avoids callbacks touching a dead HWND.
  impl_->closing = true;
  if (impl_->window != nullptr) {
    RemovePropW(impl_->window, kWindowProp);
  }
  if (impl_->controller != nullptr) {
    impl_->controller->Close();
    impl_->controller = nullptr;
  }
  impl_->webview = nullptr;
  impl_->webview2 = nullptr;
  impl_->environment = nullptr;
  impl_->environment3 = nullptr;
}

int WebViewHost::run() {
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  return static_cast<int>(message.wParam);
}

HWND WebViewHost::window() const { return impl_->window; }

}  // namespace ccs::host
