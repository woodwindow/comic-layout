#include "ccs/host/folder_picker.h"

#include <objbase.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <string>

#include "ccs/adapters/win32_path.h"

using Microsoft::WRL::ComPtr;

namespace ccs::host {
namespace {

// The dialog must run on an STA thread; the UI thread already is one.  A nested COM
// initialisation is harmless here because RPC_E_CHANGED_MODE is tolerated and we never
// uninitialise (the thread keeps its apartment for the process lifetime).
bool ensure_com() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  return SUCCEEDED(com) || com == RPC_E_CHANGED_MODE || com == S_FALSE;
}

// Extract the filesystem path from the dialog result and normalise it.
std::string result_path(IFileDialog* dialog) {
  ComPtr<IShellItem> item;
  if (FAILED(dialog->GetResult(&item)) || item == nullptr) {
    return {};
  }
  PWSTR raw_path = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path)) || raw_path == nullptr) {
    return {};
  }
  std::wstring wide(raw_path);
  CoTaskMemFree(raw_path);

  // Normalise to a canonical absolute path; the router re-checks it anyway, but normalising
  // here means the UI shows the same path the host will use.
  const std::string utf8 = adapters::win32::to_utf8(wide);
  const auto absolute = adapters::win32::absolute_path(utf8, true);
  return absolute.ok() ? *absolute : utf8;
}

}  // namespace

std::string pick_folder(HWND owner, const std::string& purpose) {
  if (!ensure_com()) {
    return {};
  }

  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog))) ||
      dialog == nullptr) {
    return {};
  }

  // Folder-picker mode plus a clear title, so the user knows which workspace is asking.
  DWORD options = 0;
  if (FAILED(dialog->GetOptions(&options))) {
    return {};
  }
  dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

  const std::wstring title = purpose == "output" ? L"选择输出文件夹" : L"选择图片文件夹";
  dialog->SetTitle(title.c_str());

  // ERROR_CANCELLED arrives as a failed Show; the caller treats an empty result as cancel.
  if (FAILED(dialog->Show(owner))) {
    return {};
  }
  return result_path(dialog.Get());
}

std::string pick_file(HWND owner, const std::string& purpose, bool save) {
  if (!ensure_com()) {
    return {};
  }

  ComPtr<IFileDialog> dialog;
  if (save) {
    ComPtr<IFileSaveDialog> save_dialog;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&save_dialog))) ||
        save_dialog == nullptr) {
      return {};
    }
    dialog = save_dialog;
  } else {
    ComPtr<IFileOpenDialog> open_dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&open_dialog))) ||
        open_dialog == nullptr) {
      return {};
    }
    dialog = open_dialog;
  }
  if (dialog == nullptr) {
    return {};
  }

  DWORD options = 0;
  if (FAILED(dialog->GetOptions(&options))) {
    return {};
  }
  // Files only, and the path must exist for open (a save target may not exist yet).
  DWORD flags = options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST;
  if (save) {
    flags = options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT;
  }
  dialog->SetOptions(flags);

  // Filters and title per purpose, so the dialog says what it wants.
  const COMDLG_FILTERSPEC pdf_filter[] = {L"PDF 文件 (*.pdf)", L"*.pdf"};
  const COMDLG_FILTERSPEC image_filter[] = {
      L"图片 (*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff;*.gif)",
      L"*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.tif;*.tiff;*.gif"};
  const COMDLG_FILTERSPEC project_filter[] = {L"项目文件 (*.ccsproject.json)", L"*.json"};
  const COMDLG_FILTERSPEC any_filter[] = {L"所有文件 (*.*)", L"*.*"};

  std::wstring title;
  if (purpose == "pdf") {
    dialog->SetFileTypes(1, pdf_filter);
    title = save ? L"选择 PDF 输出文件" : L"选择 PDF 文件";
  } else if (purpose == "image") {
    dialog->SetFileTypes(1, image_filter);
    title = L"选择图片";
  } else if (purpose == "project") {
    dialog->SetFileTypes(1, project_filter);
    title = save ? L"保存项目" : L"打开项目";
  } else {
    dialog->SetFileTypes(1, any_filter);
    title = save ? L"选择输出文件" : L"选择文件";
  }
  dialog->SetTitle(title.c_str());

  if (FAILED(dialog->Show(owner))) {
    return {};
  }
  return result_path(dialog.Get());
}

}  // namespace ccs::host
