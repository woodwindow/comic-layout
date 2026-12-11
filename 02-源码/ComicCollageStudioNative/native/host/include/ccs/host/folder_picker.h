// Native folder and file pickers.
//
// The router must never show UI and the host must never construct paths, so the dialogs
// live here and hand back plain paths that the router then wraps in a grant.
//
// IFileOpenDialog (Vista+) rather than SHBrowseForFolder: it gives the modern picker, long
// path support and a proper "select folder" mode.  The owner window is passed so the dialog
// is modal to the app instead of floating free.
//
// IMPORTANT: a modal dialog pumps messages. WebView2's controller lives on this same STA
// thread, so opening one of these from inside WebMessageReceived would re-enter the
// controller from its own callback. The host therefore posts a task and calls these after
// the callback has returned (see WebViewHost::post_deferred).
#ifndef CCS_HOST_FOLDER_PICKER_H_
#define CCS_HOST_FOLDER_PICKER_H_

#include <windows.h>

#include <string>

namespace ccs::host {

// Show a folder picker.  Returns the chosen path as UTF-8, or an empty string when the user
// cancels or the dialog cannot be created.
//
// `purpose` only affects the dialog title ("输入" vs "输出"), so the user knows which folder
// the workspace is about to use.
[[nodiscard]] std::string pick_folder(HWND owner, const std::string& purpose);

// Show a file picker.  Returns the chosen path as UTF-8, or empty when cancelled.
//
// `purpose` selects the filter and the title: "pdf" for a PDF document, "image" for a
// single image (cover regions), "project" for a .ccsproject.json file, "any" for anything.
// `save` switches to the save dialog, which is what "图片转 PDF 的输出文件" needs (the user
// picks a name, the host still only hands back a path).
[[nodiscard]] std::string pick_file(HWND owner, const std::string& purpose, bool save);

}  // namespace ccs::host

#endif  // CCS_HOST_FOLDER_PICKER_H_
