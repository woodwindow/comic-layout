#include "ccs/app/preview_store.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace ccs::app {
namespace {

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

std::string PreviewStore::put(std::vector<std::uint8_t> bytes, std::string mime_type) {
  if (bytes.empty()) {
    return {};
  }
  if (bytes.size() > limits_.max_entry_bytes) {
    // Refusing is better than evicting everything else: a single oversized preview would
    // otherwise flush the whole cache and the next request would re-render it too.
    return {};
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const std::string id = "p" + std::to_string(++next_id_);
  PreviewEntry entry;
  entry.bytes = std::move(bytes);
  entry.mime_type = std::move(mime_type);
  entry.last_used = ++use_counter_;
  entry.created_ms = now_ms();
  total_bytes_ += entry.bytes.size();
  entries_.emplace(id, std::move(entry));
  evict_locked();
  return id;
}

bool PreviewStore::get(const std::string& id, PreviewEntry& out) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(id);
  if (found == entries_.end()) {
    return false;
  }
  // Expire on read too: a caller polling an old id should see it gone rather than get a
  // stale image that no longer matches the plan.
  if (now_ms() - found->second.created_ms > limits_.max_age_ms) {
    total_bytes_ -= found->second.bytes.size();
    entries_.erase(found);
    return false;
  }
  found->second.last_used = ++use_counter_;
  out = found->second;
  return true;
}

void PreviewStore::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
  total_bytes_ = 0;
}

void PreviewStore::invalidate(const std::string& id) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(id);
  if (found == entries_.end()) {
    return;
  }
  total_bytes_ -= found->second.bytes.size();
  entries_.erase(found);
}

std::size_t PreviewStore::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

std::uint64_t PreviewStore::total_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return total_bytes_;
}

std::string PreviewStore::url_for(const std::string& id) {
  return std::string(kOrigin) + "/preview/" + id;
}

std::string PreviewStore::id_from_path(const std::string& path) {
  // Accept either a bare path ("/preview/p12") or an absolute URL on OUR origin. An
  // absolute URL on some other origin is refused even though it contains the right path:
  // the resource handler only ever sees the app origin, so accepting anything else would be
  // a parser that trusts a string it never has to trust.
  static constexpr const char* kPrefix = "/preview/";
  std::string_view view(path);
  const std::string origin_prefix = std::string(kOrigin) + kPrefix;
  if (view.rfind(origin_prefix, 0) == 0) {
    view.remove_prefix(origin_prefix.size());
  } else if (view.rfind(kPrefix, 0) == 0) {
    view.remove_prefix(std::string_view(kPrefix).size());
  } else {
    return {};
  }
  std::string id(view);
  // Trim a query string: cache-busting parameters are allowed but carry no identity.
  const std::size_t query = id.find_first_of("?#");
  if (query != std::string::npos) {
    id.erase(query);
  }
  // Ids are generated as "p<digits>"; reject anything else so the URL cannot address an
  // arbitrary cache key or traverse anywhere.
  if (id.size() < 2 || id[0] != 'p') {
    return {};
  }
  if (!std::all_of(id.begin() + 1, id.end(),
                   [](unsigned char c) { return c >= '0' && c <= '9'; })) {
    return {};
  }
  return id;
}

void PreviewStore::evict_locked() {
  const std::int64_t current = now_ms();

  // Age first: an expired entry is dead weight regardless of pressure.
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (current - it->second.created_ms > limits_.max_age_ms) {
      total_bytes_ -= it->second.bytes.size();
      it = entries_.erase(it);
    } else {
      ++it;
    }
  }

  // Then LRU until under both caps.
  while (!entries_.empty() &&
         (total_bytes_ > limits_.max_total_bytes || entries_.size() > limits_.max_entries)) {
    auto oldest = entries_.begin();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->second.last_used < oldest->second.last_used) {
        oldest = it;
      }
    }
    total_bytes_ -= oldest->second.bytes.size();
    entries_.erase(oldest);
  }
}

}  // namespace ccs::app
