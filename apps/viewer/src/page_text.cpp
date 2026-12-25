#include "page_text.h"

#include <algorithm>
#include <utility>

namespace viewer {

  const PageResult* TextCache::find(const TextKey& key) {
    const auto at = std::ranges::find(m_results, key, &PageResult::key);
    if (at == m_results.end()) {
      return nullptr;
    }
    std::rotate(at, at + 1, m_results.end());
    return &m_results.back();
  }

  const PageResult* TextCache::peek(const TextKey& key) const {
    const auto at = std::ranges::find(m_results, key, &PageResult::key);
    return at != m_results.end() ? &*at : nullptr;
  }

  void TextCache::put(PageResult result) {
    drop(result.key);
    if (m_results.size() == kKept) {
      m_results.erase(m_results.begin());
    }
    m_results.push_back(std::move(result));
  }

  void TextCache::drop(const TextKey& key) {
    std::erase_if(m_results, [&](const PageResult& r) { return r.key == key; });
  }

  std::vector<TextKey> TextCache::dropMissing(const std::string& model) {
    std::vector<TextKey> dropped;
    std::erase_if(m_results, [&](const PageResult& r) {
      if (!std::ranges::contains(r.missing, model)) {
        return false;
      }
      dropped.push_back(r.key);
      return true;
    });
    return dropped;
  }

  PageReader::PageReader(picture_text::Client& client, TextCache& cache, Hooks hooks)
      : m_client(client), m_cache(cache), m_hooks(std::move(hooks)) {}

  PageReader::~PageReader() {
    m_hooks.cancel();
    abandon();
  }

  bool PageReader::wanted(const TextKey& key) const {
    const PageResult* result = m_cache.peek(key);
    return (result == nullptr || !result->done) && std::ranges::find(m_tried, key) == m_tried.end();
  }

  void PageReader::show(std::vector<TextKey> pages) {
    if (pages == m_shown) {
      return;
    }
    m_shown = std::move(pages);
    for (const TextKey& key : m_shown) {
      (void)m_cache.find(key);
    }
    if (m_current && std::ranges::find(m_shown, *m_current) == m_shown.end()) {
      abandon();
    }
    settle();
  }

  void PageReader::moved() { settle(); }

  void PageReader::settle() {
    m_rested = false;
    m_tried.clear();
    if (std::ranges::none_of(m_shown, [this](const TextKey& key) { return wanted(key); })) {
      m_hooks.cancel();
      return;
    }
    m_hooks.after(kRest, [this] {
      m_rested = true;
      next();
    });
  }

  void PageReader::next() {
    if (!m_rested || m_current) {
      return;
    }
    const auto page = std::ranges::find_if(m_shown, [this](const TextKey& key) { return wanted(key); });
    if (page == m_shown.end()) {
      return;
    }
    const TextKey key = *page;
    m_current = key;
    m_tried.push_back(key);
    const std::uint64_t ticket = ++m_ticket;
    m_hooks.pixels(key, [this, key, ticket, alive = std::weak_ptr<bool>(m_alive)](std::optional<Raster> raster) {
      if (alive.expired() || ticket != m_ticket) {
        return;
      }
      if (raster) {
        read(key, *raster);
        return;
      }
      m_current.reset();
      m_cache.put({.key = key, .lines = {}, .width = 0, .height = 0, .done = true});
      m_hooks.changed(key);
      next();
    });
  }

  void PageReader::read(const TextKey& key, const Raster& raster) {
    const std::uint32_t width = raster.picture.width;
    const std::uint32_t height = raster.picture.height;
    m_read = m_client.read(
        raster.picture, {},
        {.lines =
             [this, key, width, height](const std::vector<picture_text::Line>& lines) {
               m_cache.put({.key = key, .lines = lines, .width = width, .height = height, .done = false});
               m_hooks.changed(key);
             },
         .ended = [this, key](picture_text::End how, const std::vector<std::string>& missing) {
           ended(key, how, missing);
         }}
    );
  }

  void PageReader::ended(const TextKey& key, picture_text::End how, const std::vector<std::string>& missing) {
    m_read = 0;
    m_current.reset();
    switch (how) {
    case picture_text::End::Done:
    case picture_text::End::Failed:
    case picture_text::End::TooLarge:
    case picture_text::End::BadPicture:
    case picture_text::End::NotAllowed: {
      // Kept also when nothing was found, so the page is not asked for again.
      PageResult result{.key = key, .lines = {}, .width = 0, .height = 0, .done = true};
      if (const PageResult* partial = m_cache.peek(key)) {
        result = *partial;
        result.done = true;
      }
      result.missing = missing;
      m_cache.put(std::move(result));
      break;
    }
    case picture_text::End::Stopped:
    case picture_text::End::Unavailable:
    case picture_text::End::Busy:
      // Asked for again after the view next moves.
      m_cache.drop(key);
      break;
    }
    m_hooks.changed(key);
    next();
  }

  void PageReader::abandon() {
    if (!m_current) {
      return;
    }
    if (m_read != 0) {
      m_client.stop(std::exchange(m_read, 0));
    }
    if (const PageResult* partial = m_cache.peek(*m_current); partial != nullptr && !partial->done) {
      m_cache.drop(*m_current);
    }
    m_current.reset();
    ++m_ticket;
  }

  void PageReader::drop(const TextKey& key) {
    if (m_current == key) {
      abandon();
    }
    m_cache.drop(key);
    m_hooks.changed(key);
    if (std::ranges::find(m_shown, key) != m_shown.end()) {
      settle();
    }
  }

} // namespace viewer
