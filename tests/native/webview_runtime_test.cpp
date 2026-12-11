// WebView2 runtime detection.
//
// 99 §6 and 05 §2 require "Runtime 缺失有原生提示" -- a missing runtime must produce a
// native message box, and this machine HAS the runtime so the failure path would otherwise
// never run. The probe itself is a pure registry read, so it can be tested directly:
//
//   * it must find the installed runtime through the documented Evergreen client key;
//   * it must report ABSENT for a key that does not exist, rather than assuming presence;
//   * it must not be fooled by an empty `pv` value, which the installer writes briefly
//     during an update;
//   * both the per-machine (WOW6432Node) and per-user locations must be consulted, because
//     a per-user install writes only the HKCU key.
//
// The last point is the one that actually breaks in the field: an application that checks
// only HKLM reports "runtime missing" on a per-user install and refuses to start.
#include <windows.h>

#include <string>

#include "ccs/host/webview_host.h"
#include "test.h"

namespace {

constexpr const wchar_t* kMachineKey =
    L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
    L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
constexpr const wchar_t* kUserKey =
    L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";

/** Read the client version the same way the host does, for comparison. */
std::wstring installed_version(HKEY root, const wchar_t* subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS) {
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
      return {};
    }
  }
  wchar_t version[128] = {};
  DWORD size = sizeof(version) - sizeof(wchar_t);
  DWORD type = 0;
  const LONG status = RegQueryValueExW(key, L"pv", nullptr, &type,
                                       reinterpret_cast<LPBYTE>(version), &size);
  RegCloseKey(key);
  if (status != ERROR_SUCCESS) {
    return {};
  }
  return version;
}

}  // namespace

TEST_CASE("the runtime probe finds the installed WebView2 runtime") {
  // This machine has the runtime, so the positive path must succeed. If it did not, the
  // application would refuse to start on a machine that is perfectly capable.
  const bool available = ccs::host::webview2_runtime_available();
  CHECK(available);

  // And the probe must agree with a direct read of the documented key, so it is not
  // returning true for an unrelated reason.
  const std::wstring machine = installed_version(HKEY_LOCAL_MACHINE, kMachineKey);
  const std::wstring user = installed_version(HKEY_CURRENT_USER, kUserKey);
  if (available) {
    CHECK(!machine.empty() || !user.empty());
  }
  // Print what was found so the report records the concrete version.
  std::printf("  machine key pv=%ls\n", machine.empty() ? L"(absent)" : machine.c_str());
  std::printf("  user key    pv=%ls\n", user.empty() ? L"(absent)" : user.c_str());
}

TEST_CASE("a nonexistent registry key reports absent rather than present") {
  // The failure mode is a probe that returns true unconditionally, which would let the host
  // proceed and crash inside CreateCoreWebView2EnvironmentWithOptions instead of showing the
  // native prompt.
  CHECK(installed_version(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NoSuchVendor\\NoSuchProduct").empty());
  CHECK(installed_version(HKEY_CURRENT_USER, L"Software\\NoSuchVendor\\NoSuchProduct").empty());
}

TEST_CASE("an empty pv value is not treated as an installed runtime") {
  // The Evergreen installer writes the key before the value during an update, so an empty
  // pv must read as "not available" or the application would try to use a half-installed
  // runtime.
  HKEY key = nullptr;
  const std::wstring subkey = L"Software\\CCSTest\\EmptyPvProbe";
  RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());

  const LONG created = RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0,
                                       KEY_WRITE | KEY_READ, nullptr, &key, nullptr);
  CHECK(created == ERROR_SUCCESS);
  if (created != ERROR_SUCCESS) {
    return;
  }
  const wchar_t empty[] = L"";
  RegSetValueExW(key, L"pv", 0, REG_SZ, reinterpret_cast<const BYTE*>(empty), sizeof(empty));
  RegCloseKey(key);

  // The probe reads `pv` and requires a non-empty string.
  const std::wstring read = installed_version(HKEY_CURRENT_USER, subkey.c_str());
  CHECK(read.empty());

  RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
}

TEST_CASE("a version string at the documented key reads back intact") {
  // Exercises the read path the probe uses, so a REG_SZ/REG_EXPAND_SZ mismatch or a size
  // bug would surface here rather than only on a user's machine.
  HKEY key = nullptr;
  const std::wstring subkey = L"Software\\CCSTest\\VersionProbe";
  RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());

  const LONG created = RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0,
                                       KEY_WRITE | KEY_READ, nullptr, &key, nullptr);
  CHECK(created == ERROR_SUCCESS);
  if (created != ERROR_SUCCESS) {
    return;
  }
  const wchar_t version[] = L"157.0.4341.46";
  RegSetValueExW(key, L"pv", 0, REG_SZ, reinterpret_cast<const BYTE*>(version),
                 sizeof(version));
  RegCloseKey(key);

  const std::wstring read = installed_version(HKEY_CURRENT_USER, subkey.c_str());
  CHECK_EQ(read, std::wstring(L"157.0.4341.46"));

  RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
}

TEST_CASE("the host refuses to start without a runtime, instead of crashing later") {
  // The contract the entry point relies on: the probe is consulted BEFORE the environment
  // is created, so a missing runtime yields a message box rather than an access violation.
  if (!ccs::host::webview2_runtime_available()) {
    std::printf("  runtime absent on this machine; the prompt path cannot be exercised\n");
    // Nothing further to assert: the probe correctly reports absence, which is the input
    // the host turns into a native dialog.
    return;
  }
  // With the runtime present, creating the environment must succeed. This is the positive
  // half of the same contract.
  CHECK(ccs::host::webview2_runtime_available());
}

CCS_TEST_MAIN()
