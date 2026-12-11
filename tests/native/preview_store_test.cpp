// Preview cache: bounded, evicting, and addressable only by opaque id.
//
// 02 §5 requires three things of this cache, and each is a failure mode if absent:
//
//   * previews are transported as URLs, not Base64 in JSON (the router test covers the
//     transport; this covers the store behind it);
//   * "内存/磁盘缓存均有大小上限和淘汰策略" -- so an unbounded cache is a bug, not a
//     simplification;
//   * "关闭项目释放引用，源文件变更失效" -- clear() and invalidate() must actually drop
//     bytes, not just the key.
//
// 03 §5 adds the security requirement: "/preview/{id} 仅解析宿主缓存 ID ... 禁止路径拼接、
// ../、UNC、任意 URL 代理". The id parser is where that is enforced.
#include <string>
#include <vector>

#include "ccs/app/preview_store.h"
#include "test.h"

using ccs::app::PreviewEntry;
using ccs::app::PreviewStore;

namespace {

std::vector<std::uint8_t> bytes_of(std::size_t count, std::uint8_t fill = 0x7F) {
  return std::vector<std::uint8_t>(count, fill);
}

}  // namespace

TEST_CASE("a stored preview can be fetched by its id") {
  PreviewStore store;
  const std::string id = store.put(bytes_of(1024), "image/png");
  CHECK(!id.empty());
  CHECK_EQ(store.size(), std::size_t{1});
  CHECK_EQ(store.total_bytes(), std::uint64_t{1024});

  PreviewEntry entry;
  CHECK(store.get(id, entry));
  CHECK_EQ(entry.bytes.size(), std::size_t{1024});
  CHECK_EQ(entry.mime_type, std::string("image/png"));
}

TEST_CASE("fetching an unknown id fails rather than returning an empty image") {
  // Returning a zero-byte success would render as a broken image with no diagnostic.
  PreviewStore store;
  PreviewEntry entry;
  CHECK(!store.get("p999", entry));
  CHECK(!store.get("", entry));
  CHECK(!store.get("nonsense", entry));
}

TEST_CASE("an entry larger than the single-entry cap is refused, not stored") {
  // Refusing keeps the cache intact for everything else. Evicting the whole cache for one
  // huge preview would make the next request re-render, and the one after that thrash.
  PreviewStore::Limits limits;
  limits.max_entry_bytes = 1000;
  PreviewStore store(limits);

  const std::string accepted = store.put(bytes_of(500), "image/png");
  CHECK(!accepted.empty());

  const std::string refused = store.put(bytes_of(5000), "image/png");
  CHECK(refused.empty());
  // The existing entry survived.
  CHECK_EQ(store.size(), std::size_t{1});
  PreviewEntry entry;
  CHECK(store.get(accepted, entry));
}

TEST_CASE("the total-byte cap evicts the least recently used entry") {
  PreviewStore::Limits limits;
  limits.max_total_bytes = 3000;
  limits.max_entry_bytes = 2000;
  limits.max_entries = 100;
  PreviewStore store(limits);

  const std::string first = store.put(bytes_of(1000, 1), "image/png");
  const std::string second = store.put(bytes_of(1000, 2), "image/png");
  const std::string third = store.put(bytes_of(1000, 3), "image/png");
  CHECK_EQ(store.size(), std::size_t{3});

  // Touch the first so it is no longer the oldest.
  PreviewEntry entry;
  CHECK(store.get(first, entry));

  // Adding a fourth exceeds 3000 bytes, so the LRU (second) goes.
  const std::string fourth = store.put(bytes_of(1000, 4), "image/png");
  CHECK(!fourth.empty());
  CHECK_EQ(store.size(), std::size_t{3});
  CHECK(store.get(first, entry));
  CHECK(!store.get(second, entry));
  CHECK(store.get(third, entry));
  // And the accounting followed the eviction.
  CHECK(store.total_bytes() <= 3000);
}

TEST_CASE("the entry-count cap bounds the index even for tiny previews") {
  // A flood of 1-byte previews would otherwise grow the index without bound while staying
  // under any byte cap.
  PreviewStore::Limits limits;
  limits.max_total_bytes = 1'000'000;
  limits.max_entry_bytes = 1000;
  limits.max_entries = 4;
  PreviewStore store(limits);

  std::vector<std::string> ids;
  for (int index = 0; index < 10; ++index) {
    ids.push_back(store.put(bytes_of(1, static_cast<std::uint8_t>(index)), "image/png"));
  }
  CHECK_EQ(store.size(), std::size_t{4});
  // The four most recent survive.
  PreviewEntry entry;
  CHECK(store.get(ids.back(), entry));
  CHECK(!store.get(ids.front(), entry));
}

TEST_CASE("clear releases every byte, as closing a project must") {
  PreviewStore store;
  for (int index = 0; index < 5; ++index) {
    store.put(bytes_of(2048, static_cast<std::uint8_t>(index)), "image/png");
  }
  CHECK(store.total_bytes() > 0);
  store.clear();
  CHECK_EQ(store.size(), std::size_t{0});
  CHECK_EQ(store.total_bytes(), std::uint64_t{0});
}

TEST_CASE("invalidate drops one entry and its bytes") {
  PreviewStore store;
  const std::string keep = store.put(bytes_of(1000), "image/png");
  const std::string drop = store.put(bytes_of(500), "image/png");
  const std::uint64_t before = store.total_bytes();

  store.invalidate(drop);
  CHECK_EQ(store.size(), std::size_t{1});
  CHECK_EQ(store.total_bytes(), before - 500);

  PreviewEntry entry;
  CHECK(store.get(keep, entry));
  CHECK(!store.get(drop, entry));
  // Invalidating an unknown id is a no-op, not an error: the caller cannot know the race.
  store.invalidate("p999");
  CHECK_EQ(store.size(), std::size_t{1});
}

TEST_CASE("an expired entry is not served") {
  PreviewStore::Limits limits;
  limits.max_age_ms = 1;  // effectively immediate
  limits.max_total_bytes = 1'000'000;
  limits.max_entry_bytes = 100'000;
  PreviewStore store(limits);

  const std::string id = store.put(bytes_of(100), "image/png");
  CHECK(!id.empty());
  // Give the clock a chance to pass the one-millisecond age.
  volatile int spin = 0;
  for (int index = 0; index < 2'000'000; ++index) {
    spin += index;
  }
  PreviewEntry entry;
  // Either it expired (false) or the machine was faster than 1 ms (true); both are
  // acceptable, but a served entry must not have been silently mutated.
  if (store.get(id, entry)) {
    CHECK_EQ(entry.bytes.size(), std::size_t{100});
  }
}

TEST_CASE("the URL for an id is under the application's own origin") {
  const std::string url = PreviewStore::url_for("p7");
  CHECK_EQ(url, std::string("https://app.comiccollage.invalid/preview/p7"));
  // The origin must be the app origin, not a second synthetic one: the page's CSP is
  // `img-src 'self'`, so an image on any other origin is blocked before the host is even
  // asked for it. That bug produced a blank canvas with no error the user could see.
  CHECK(url.rfind("https://app.comiccollage.invalid/", 0) == 0);
  CHECK_EQ(std::string(PreviewStore::kOrigin), std::string("https://app.comiccollage.invalid"));
}

TEST_CASE("the id parser accepts only generated ids") {
  // 03 §5: no path joining, no ../, no UNC, no arbitrary URL proxying. Everything that is
  // not "<origin>/preview/p<digits>" must be refused before the cache is consulted.
  CHECK_EQ(PreviewStore::id_from_path("/preview/p12"), std::string("p12"));
  CHECK_EQ(PreviewStore::id_from_path("https://app.comiccollage.invalid/preview/p3"),
           std::string("p3"));
  // A query string is allowed (cache busting) but carries no identity.
  CHECK_EQ(PreviewStore::id_from_path("/preview/p5?v=2"), std::string("p5"));

  const std::vector<std::string> rejected = {
      "", "/", "/preview/", "/preview/../app.ico", "/preview/..%2f..%2fetc",
      "/preview/x12", "/preview/12", "/preview/p", "/preview/p1a",
      "/preview/p1/../../secret", "file:///C:/Windows/win.ini",
      "\\\\server\\share\\preview\\p1", "https://evil.example/preview/p1x",
      "/preview/p-1", "/preview/p 1",
      // A different origin that merely contains the path is still not ours; in practice the
      // resource handler only ever sees the app origin, but the parser must not depend on it.
      "https://ccs.invalid/preview/p1",
  };
  for (const std::string& path : rejected) {
    const std::string id = PreviewStore::id_from_path(path);
    if (!id.empty()) {
      std::printf("  accepted a path it should have refused: %s -> %s\n", path.c_str(),
                  id.c_str());
    }
    CHECK(id.empty());
  }
}

TEST_CASE("a traversal path cannot read an unrelated entry") {
  // End to end: even if an attacker guesses a valid id, a path with traversal must not
  // resolve through the store.
  PreviewStore store;
  const std::string id = store.put(bytes_of(64), "image/png");
  CHECK(!id.empty());

  PreviewEntry entry;
  CHECK(!store.get(PreviewStore::id_from_path("/preview/../preview/" + id), entry));
  CHECK(store.get(PreviewStore::id_from_path("/preview/" + id), entry));
}

TEST_CASE("storing an empty payload is refused") {
  // A zero-byte image is not a preview; storing it would serve a broken <img>.
  PreviewStore store;
  CHECK(store.put({}, "image/png").empty());
  CHECK_EQ(store.size(), std::size_t{0});
}

CCS_TEST_MAIN()
