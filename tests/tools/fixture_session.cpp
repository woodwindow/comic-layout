// Test-only JSON-lines transport for integration tests. Picker answers are
// restricted to named directories in the disposable test book. No listener
// or test endpoint is compiled into ComicCollageStudioNative.exe.
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"

int wmain(int argc, wchar_t** argv) {
  namespace fs = std::filesystem;
  using Json = ccs::app::Json;
  if (argc != 2) return 2;
  const fs::path fixture = fs::canonical(argv[1]);
  if (!fs::is_regular_file(fixture / ".acceptance-fixture")) return 2;
  auto jobs = std::make_shared<ccs::app::JobManager>();
  std::mutex event_mutex;
  Json events = Json::array();
  ccs::app::CommandRouter router(jobs, [&](const Json& event) {
    std::lock_guard lock(event_mutex);
    events.push_back(event);
  });
  std::string line;
  while (std::getline(std::cin, line)) {
    try {
      const auto request = Json::parse(line);
      if (request.contains("fixtureDirectory")) {
        const auto name = request.at("fixtureDirectory").get<std::string>();
        const auto wide = ccs::adapters::win32::to_wide(name);
        if (!wide.ok() || name.empty() || name == "." || name == ".." ||
            fs::path(*wide).filename() != fs::path(*wide)) return 3;
        const auto path = fs::canonical(fixture / *wide);
        if (path.parent_path() != fixture) return 3;
        const auto grant = router.add_grant(ccs::adapters::win32::to_utf8(path.native()),
                                            request.at("purpose").get<std::string>());
        if (!grant.ok()) return 3;
        std::cout << Json{{"grantId", grant->grant_id}, {"path", grant->utf8_path}}.dump();
      } else if (request.contains("pollEvents")) {
        std::lock_guard lock(event_mutex);
        std::cout << events.dump();
        events.clear();
      } else if (request.contains("previewResource")) {
        std::vector<std::uint8_t> bytes;
        std::string mime;
        if (!router.fetch_preview(request.at("previewResource"), bytes, mime)) return 4;
        static constexpr char digits[] = "0123456789abcdef";
        std::string hex;
        hex.reserve(bytes.size() * 2);
        for (const auto byte : bytes) {
          hex.push_back(digits[byte >> 4]);
          hex.push_back(digits[byte & 15]);
        }
        std::cout << Json{{"hex", hex}, {"mime", mime}}.dump();
      } else {
        std::cout << router.handle(line);
      }
      std::cout << std::endl;
    } catch (const std::exception& e) {
      std::cerr << e.what() << '\n';
      return 1;
    }
  }
  jobs->wait_until_idle();
  return 0;
}
