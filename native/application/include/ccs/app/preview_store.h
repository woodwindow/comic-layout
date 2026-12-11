// Bounded cache of preview/thumbnail images, served to the page as URLs.
//
// 02 §5 is explicit: "缩略图和预览用 URL 传输，不用 JSON/Base64 重复传高分辨率像素" and
// "内存/磁盘缓存均有大小上限和淘汰策略，关闭项目释放引用，源文件变更失效".
//
// The previous implementation returned every preview as a base64 string inside the JSON
// response. A flat-colour fixture compresses to 8 KB, but a real comic page at 1200 px is
// hundreds of kilobytes of PNG per canvas, and base64 inflates it by a third -- through a
// JSON message path that also has a 32 MiB ceiling. Ten canvases of a real book would
// approach that limit, and the page would hold every decoded copy alive in JS.
//
// So previews are stored here and referenced by an opaque id; the host serves
// https://ccs.invalid/preview/<id> from this cache. The page gets a URL, the browser owns
// the decoded pixels and can evict them, and the JSON message stays small.
//
// Bounded and self-evicting, because an unbounded cache is just a slower memory leak:
//   * total bytes cap, and a per-entry cap so one enormous preview cannot fill it;
//   * least-recently-used eviction when the cap is reached;
//   * entries also expire by age, so a preview of a long-closed project does not pin
//     memory forever.
#ifndef CCS_APP_PREVIEW_STORE_H_
#define CCS_APP_PREVIEW_STORE_H_

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace ccs::app {

// What the host needs to answer one resource request.
struct PreviewEntry {
  std::vector<std::uint8_t> bytes;
  std::string mime_type;
  // Monotonic sequence, used for LRU ordering.
  std::uint64_t last_used = 0;
  std::int64_t created_ms = 0;
};

class PreviewStore {
 public:
  struct Limits {
    // Total bytes across all entries. 64 MiB holds several full-resolution canvases while
    // staying well under the 32 MiB JSON limit's spirit -- previews never travel in JSON.
    std::uint64_t max_total_bytes = 64ull * 1024 * 1024;
    // One entry larger than this is refused rather than evicting everything else for it.
    std::uint64_t max_entry_bytes = 24ull * 1024 * 1024;
    // Entries older than this are dropped on the next store. Ten minutes covers a working
    // session on one canvas; a re-request simply re-renders.
    std::int64_t max_age_ms = 10 * 60 * 1000;
    // Hard count cap, so a flood of tiny previews cannot grow the index without bound.
    std::size_t max_entries = 64;
  };

  PreviewStore() = default;
  explicit PreviewStore(Limits limits) : limits_(limits) {}

  PreviewStore(const PreviewStore&) = delete;
  PreviewStore& operator=(const PreviewStore&) = delete;

  // Store an image and return its id. Empty on failure (too large).
  [[nodiscard]] std::string put(std::vector<std::uint8_t> bytes, std::string mime_type);

  // Fetch by id, marking it recently used. Returns a copy: the caller may be on another
  // thread and holding a reference into the map would race with eviction.
  [[nodiscard]] bool get(const std::string& id, PreviewEntry& out);

  // Drop everything. Called when a project closes (02 §5: "关闭项目释放引用").
  void clear();

  // Drop one entry, for a source file that changed (02 §5: "源文件变更失效").
  void invalidate(const std::string& id);

  [[nodiscard]] std::size_t size() const;
  [[nodiscard]] std::uint64_t total_bytes() const;

  // Exposed so the host can map a URL path without knowing the id format.
  [[nodiscard]] static std::string url_for(const std::string& id);
  // Extract an id from a request path, or empty when the path is not a preview.
  [[nodiscard]] static std::string id_from_path(const std::string& path);
  // The origin the host serves under.
  //
  // This MUST be the application's own origin. An earlier version used a second synthetic
  // origin (https://ccs.invalid) to look more "isolated", but that origin is not 'self' for
  // the page, so `img-src 'self'` in the Content-Security-Policy blocked every preview: the
  // request never reached the host and the canvas stayed blank with only a console error.
  // Same origin means the URL is allowed by the existing policy, the host still serves the
  // bytes from its own cache by opaque id, and 03 §5's ban on directory mapping and
  // arbitrary URL proxying is unaffected -- only /preview/p<digits> resolves.
  static constexpr const char* kOrigin = "https://app.comiccollage.invalid";

 private:
  void evict_locked();

  mutable std::mutex mutex_;
  std::map<std::string, PreviewEntry> entries_;
  Limits limits_;
  std::uint64_t next_id_ = 0;
  std::uint64_t use_counter_ = 0;
  std::uint64_t total_bytes_ = 0;
};

}  // namespace ccs::app

#endif  // CCS_APP_PREVIEW_STORE_H_
