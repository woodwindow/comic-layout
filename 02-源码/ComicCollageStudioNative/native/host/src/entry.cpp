// Application entry point.
//
// Responsibilities, all of them things the docs call out explicitly:
//   * set DPI awareness BEFORE any window is created, so Windows does not bitmap-stretch
//     the UI at 150%/200%;
//   * give the process a stable AppUserModelID so the taskbar shows our icon;
//   * put the WebView2 user-data folder under LocalAppData, never beside the EXE (the
//     install directory may be read-only);
//   * report a missing WebView2 Runtime with a NATIVE dialog, because the page cannot
//     load without the runtime and therefore cannot display its own error.
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
// knownfolders.h defines FOLDERID_*; shlobj.h only forward-declares them.
#include <knownfolders.h>
#include <shobjidl.h>
#include <shobjidl_core.h>

#include <string>
#include <vector>

#include "ccs/host/embedded_frontend.h"
#include "ccs/host/folder_picker.h"
#include "ccs/host/webview_host.h"
#include "ccs/protocol/message.h"

#include "ccs/app/command_router.h"
#include "ccs/app/job_manager.h"
#include "ccs/adapters/win32_path.h"

namespace {

constexpr wchar_t kAppUserModelId[] = L"WoodWindow.ComicCollageStudio.Native";
constexpr wchar_t kAppTitle[] = L"漫画拼贴打印";

void enable_dpi_awareness() {
  // Per-monitor v2 where available, then the older per-monitor, then system aware.
  // Called before any window exists; changing awareness afterwards does not take effect.
  using SetDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
  if (HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
    const auto set_context = reinterpret_cast<SetDpiAwarenessContextFn>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context != nullptr) {
      if (set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        return;
      }
      if (set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE)) {
        return;
      }
    }
    // Fall back to the shcore API on older builds.
    using SetProcessDpiAwarenessFn = HRESULT(WINAPI*)(int);
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll"); shcore != nullptr) {
      const auto set_awareness =
          reinterpret_cast<SetProcessDpiAwarenessFn>(GetProcAddress(shcore, "SetProcessDpiAwareness"));
      if (set_awareness != nullptr && SUCCEEDED(set_awareness(2 /* PROCESS_PER_MONITOR_DPI_AWARE */))) {
        return;
      }
    }
  }
  // Last resort: system-DPI aware, which at least avoids full bitmap stretching.
  SetProcessDPIAware();
}

// LocalAppData\WoodWindow\ComicCollageStudio, created if needed.  The docs require the
// user-data folder to live outside the EXE directory so a read-only install still runs.
std::wstring resolve_user_data_folder() {
  PWSTR local_app_data = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) ||
      local_app_data == nullptr) {
    return std::wstring();
  }
  std::wstring base(local_app_data);
  CoTaskMemFree(local_app_data);

  const std::wstring folder = base + L"\\WoodWindow\\ComicCollageStudio\\WebView2";
  // Create the whole chain; ignore "already exists".
  const DWORD attributes = GetFileAttributesW(folder.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) {
    // SHCreateDirectoryEx creates intermediate directories in one call.
    SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
  }
  return folder;
}

// Convert the embedded assets into the host's resource list.
std::vector<ccs::host::EmbeddedResource> collect_resources() {
  std::vector<ccs::host::EmbeddedResource> resources;
  for (const ccs::host::EmbeddedAsset& asset : ccs::host::embedded_assets()) {
    ccs::host::EmbeddedResource resource;
    resource.path = std::string(asset.path);
    resource.mime_type = std::string(asset.mime_type);
    resource.body.assign(reinterpret_cast<const char*>(asset.bytes.data()), asset.bytes.size());
    resources.push_back(std::move(resource));
  }
  return resources;
}

// The real request router.  It is created once and reused for every message, so directory
// grants stay valid across requests.
std::unique_ptr<ccs::app::CommandRouter> g_router;
std::shared_ptr<ccs::app::JobManager> g_jobs;
ccs::host::WebViewHost* g_host = nullptr;

// Post an event to the page.  Called from worker threads, so it must marshal onto the UI
// thread: WebView2 forbids touching the controller from another thread.
void post_event_from_any_thread(const ccs::app::Json& event) {
  auto* payload = new std::string(ccs::protocol::to_json_string(
      ccs::protocol::Event{ccs::protocol::kProtocolVersion, event.value("event", ""),
                           event.value("sequence", 0ull), event.value("jobId", ""), -1,
                           event.value("payload", ccs::app::Json::object())}));
  HWND window = g_host != nullptr ? g_host->window() : nullptr;
  if (window == nullptr) {
    delete payload;
    return;
  }
  // The host's window procedure drains this on the UI thread.  Before it did, the message
  // was swallowed by DefWindowProcW and the heap string leaked, so no progress ever
  // reached the page.
  if (!PostMessageW(window, WM_APP + 1, 0, reinterpret_cast<LPARAM>(payload))) {
    delete payload;
  }
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous_instance, PWSTR command_line,
                    int show_command) {
  (void)previous_instance;
  (void)command_line;

  // DPI awareness first: before any window, before any GDI/D2D resource.
  enable_dpi_awareness();

  // A stable taskbar identity, so the custom icon and pinning behave correctly.
  SetCurrentProcessExplicitAppUserModelID(kAppUserModelId);

  // STA, because WebView2 requires an STA thread with a message pump.
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
    MessageBoxW(nullptr, L"无法启动漫画拼贴工作室。请重新打开应用。", kAppTitle,
                MB_ICONERROR | MB_OK);
    return 1;
  }

  auto resources = collect_resources();
  if (resources.empty()) {
    MessageBoxW(nullptr,
                L"应用文件不完整。请重新解压完整的便携包后启动。",
                kAppTitle, MB_ICONERROR | MB_OK);
    return 1;
  }

  ccs::host::HostOptions options;
  options.title = kAppTitle;
  options.width = 1440;
  options.height = 920;
  options.user_data_folder = resolve_user_data_folder();
  options.resources = std::move(resources);
#if defined(_DEBUG)
  options.enable_devtools = true;
#else
  options.enable_devtools = false;
#endif

  ccs::host::WebViewHost host;
  g_host = &host;

  // One job manager and one router for the process lifetime: directory grants must stay
  // valid across requests, and jobs must be cancellable from a later message.
  //
  // The third argument is the folder picker. Before it was passed, the router had no way
  // to open a dialog at all, so the very first "选择文件夹" on a fresh install returned an
  // empty grant list and every workspace was dead on arrival. The picker itself is NOT
  // called inline: see the deferred path installed below.
  g_jobs = std::make_shared<ccs::app::JobManager>();
  g_router = std::make_unique<ccs::app::CommandRouter>(
      g_jobs, [](const ccs::app::Json& event) { post_event_from_any_thread(event); },
      [](const std::string& purpose) -> std::string {
        // Only reachable from the synchronous path, which the host does not use. Kept so
        // the router still has a working picker when driven by tests or a headless host.
        return ccs::host::pick_folder(g_host != nullptr ? g_host->window() : nullptr, purpose);
      },
      [](const std::string& purpose, bool save) -> std::string {
        return ccs::host::pick_file(g_host != nullptr ? g_host->window() : nullptr, purpose,
                                    save);
      });
  g_router->set_defer_dialogs(true);
  g_router->set_directory_opener([](const std::string& path) {
    const auto wide = ccs::adapters::win32::to_wide(path);
    if (!wide.ok()) return false;
    return reinterpret_cast<INT_PTR>(
               ShellExecuteW(nullptr, L"explore", wide->c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
  });

  host.set_directory_drop_handler([](const std::string& path) {
    if (g_router == nullptr || g_host == nullptr) return;
    const auto grant = path.empty()
        ? ccs::core::Result<ccs::app::Grant>(ccs::core::Error::make(
              ccs::core::ErrorCode::kInvalidArgument, "没有取得文件夹。"))
        : g_router->add_grant(path, "input");
    const auto payload = grant.ok()
        ? ccs::app::Json{{"grant", {{"grantId", grant->grant_id}, {"path", grant->utf8_path},
                                     {"purpose", grant->purpose}}}}
        : ccs::app::Json{{"error", "请拖入一个漫画原稿文件夹。"}};
    g_host->post_to_page(ccs::protocol::to_json_string(ccs::protocol::Event{
        ccs::protocol::kProtocolVersion, "assets.directoryDropped", 0, "", -1, payload}));
  });

  // Preview images are served from the preview cache by opaque id. Without this the
  // previewUrl the router returns has no server behind it and the canvas stays blank.
  host.set_dynamic_resource_provider([](const std::string& path,
                                        std::vector<std::uint8_t>& bytes,
                                        std::string& mime_type) -> bool {
    if (g_router == nullptr) {
      return false;
    }
    return g_router->fetch_preview(path, bytes, mime_type);
  });

  host.set_message_handler([](const std::string& request, std::string& response) {
    // Runs on the UI thread. The rules: parse, dispatch, return -- and never open a modal
    // dialog from inside this callback, because WebView2's threading model requires the
    // controller to stay on an STA thread with a free message pump.
    if (g_router == nullptr) {
      response = ccs::protocol::to_json_string(ccs::protocol::make_failure(
          "", "INTERNAL_ERROR", "命令路由尚未就绪。"));
      return;
    }

    ccs::app::DeferredDialog dialog = g_router->begin_dialog(request);
    if (!dialog.deferred()) {
      response = std::move(dialog.immediate_response);
      return;
    }

    // A directory or file request. Answer the page only after the dialog closes, and open
    // the dialog only after this callback has returned: the posted task runs from the pump,
    // so the WebView2 callback is already unwound when the modal loop starts.
    HWND window = g_host != nullptr ? g_host->window() : nullptr;
    g_host->post_deferred([window, dialog]() {
      if (g_router == nullptr || g_host == nullptr) {
        return;
      }
      const std::string chosen =
          dialog.kind == ccs::app::DeferredDialog::Kind::kDirectory
              ? ccs::host::pick_folder(window, dialog.purpose)
              : ccs::host::pick_file(window, dialog.purpose, dialog.save);
      const std::string answer = g_router->finish_dialog(dialog, chosen);
      g_host->post_to_page(answer);
    });
    // No synchronous response: the page's promise stays pending until the dialog closes.
    response.clear();
  });

  const auto created = host.create(instance, options);
  if (!created.ok()) {
    MessageBoxW(nullptr,
                L"无法启动程序界面。\n\n请确认已安装 Microsoft Edge WebView2 运行时。",
                kAppTitle, MB_ICONERROR | MB_OK);
    g_host = nullptr;
    CoUninitialize();
    return 1;
  }

  ShowWindow(host.window(), show_command == 0 ? SW_SHOWDEFAULT : show_command);
  UpdateWindow(host.window());

  const int exit_code = host.run();

  host.request_close();
  // Release in dependency order: router, then jobs, then the host.
  g_router.reset();
  g_jobs.reset();
  g_host = nullptr;
  CoUninitialize();
  return exit_code;
}
