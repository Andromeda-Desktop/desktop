#pragma once

#include "dbus/picture_text/picture_text_client.h"
#include "dbus/picture_text/picture_text_settings.h"
#include "tab_set.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class SpeechClient;
namespace shell_text {
  class Client;
} // namespace shell_text

// The text of the pictures and scanned pages a Viewer shows (docs/copy-text.md §4).
namespace viewer {

  // One picture, or one page of a document, as the file holds it now.
  struct TextKey {
    std::string path;
    std::optional<FileId> version;
    std::size_t page = 0;
    int turn = 0; // quarter turns the page is shown with: a scan is read, and its words placed, as it stands
    bool operator==(const TextKey&) const = default;
  };

  struct PageResult {
    TextKey key;
    std::vector<picture_text::Line> lines;
    std::uint32_t width = 0; // of the picture that was read; the places of the lines are its pixels
    std::uint32_t height = 0;
    bool done = false;
    std::vector<std::string> missing; // models that are not on this computer and whose scripts the picture has
  };

  // The last pages read, in memory only. A pointer holds until the next put() or drop().
  class TextCache {
  public:
    static constexpr std::size_t kKept = 8;
    // Marks the result as used.
    const PageResult* find(const TextKey& key);
    [[nodiscard]] const PageResult* peek(const TextKey& key) const;
    void put(PageResult result);
    void drop(const TextKey& key);
    // The model is on this computer now: drops the results that missed it and returns their keys.
    std::vector<TextKey> dropMissing(const std::string& model);

  private:
    std::vector<PageResult> m_results; // the one used longest ago first
  };

  // What the windows of one Viewer process share.
  struct TextShared {
    picture_text::Client* client = nullptr; // null without a session bus
    shell_text::Client* shell = nullptr;    // the same: web search and Read Aloud of a selection
    SpeechClient* speech = nullptr;         // the same: reading a document aloud
    TextCache cache;
    picture_text::Settings settings;
  };

  // Reads what one document shows: a page is asked for once the view rested on it, one page at a time.
  class PageReader {
  public:
    static constexpr std::chrono::milliseconds kRest{200};

    // The pixels of a page; `owner` keeps them until the read took them.
    struct Raster {
      picture_text::Picture picture;
      std::shared_ptr<const void> owner;
    };
    struct Hooks {
      // Runs `call` once after `delay`, in place of one that waits.
      std::function<void(std::chrono::milliseconds delay, std::function<void()> call)> after;
      std::function<void()> cancel;
      // Empty: this page cannot be read.
      std::function<void(const TextKey&, std::function<void(std::optional<Raster>)>)> pixels;
      std::function<void(const TextKey&)> changed; // the result of that page changed
    };

    PageReader(picture_text::Client& client, TextCache& cache, Hooks hooks);
    ~PageReader();
    PageReader(const PageReader&) = delete;
    PageReader& operator=(const PageReader&) = delete;

    // The pages on screen that need reading, the most wanted first. A page that left the screen is not read on.
    void show(std::vector<TextKey> pages);
    // The view moved: it rests anew.
    void moved();
    // The page's picture changed.
    void drop(const TextKey& key);

  private:
    [[nodiscard]] bool wanted(const TextKey& key) const;
    void settle();
    void next();
    void read(const TextKey& key, const Raster& raster);
    void ended(const TextKey& key, picture_text::End how, const std::vector<std::string>& missing);
    void abandon();

    picture_text::Client& m_client;
    TextCache& m_cache;
    Hooks m_hooks;
    std::vector<TextKey> m_shown;
    std::vector<TextKey> m_tried; // since the view last moved: none is read twice in one rest
    std::optional<TextKey> m_current;
    picture_text::Client::ReadId m_read = 0;
    std::uint64_t m_ticket = 0;
    bool m_rested = false;
    std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  };

} // namespace viewer
