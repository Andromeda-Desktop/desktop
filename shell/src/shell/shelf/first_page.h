#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

struct FileInfo;

namespace shelf {
  // The start of a file for its cover, read from its own bytes. They are untrusted: every read is bounded, nothing in
  // them runs or loads anything else, and what comes out is plain text to print or a few sound levels.
  struct FirstPage {
    static constexpr std::size_t kLevels = 16;
    enum class Kind : std::uint8_t { None, Prose, Code, Sound };
    Kind kind = Kind::None;
    std::string text;
    std::array<float, kLevels> levels{}; // 0 to 1; all 0 while the sound's format is not read
    std::string duration;                // "0:42", "" when unknown
  };

  // Text and sound, going by the name alone. Never a file that looks like a secret (keys, tokens, dot files).
  [[nodiscard]] bool hasFirstPage(const FileInfo& info);
  // On a worker: opens a regular file only, reads a few KB of it. None when nothing can be shown.
  [[nodiscard]] FirstPage readFirstPage(const std::filesystem::path& path, const FileInfo& info);

  // The first pages read last, by path, size and time of change. Main thread; the reads run on workers.
  class FirstPages {
  public:
    // `ready` runs on the main thread after a read.
    explicit FirstPages(std::function<void()> ready) : m_ready(std::move(ready)) {}
    // nullptr until the page is read; then also for files with nothing to show.
    [[nodiscard]] const FirstPage* get(const std::filesystem::path& path, const FileInfo& info);
    void clear();

  private:
    static constexpr std::size_t kKept = 128;
    struct Entry {
      std::string key;
      std::optional<FirstPage> page; // empty while it is read
    };
    std::function<void()> m_ready;
    std::list<Entry> m_entries; // used last first
    std::unordered_map<std::string, std::list<Entry>::iterator> m_byKey;
    std::shared_ptr<int> m_alive = std::make_shared<int>(0);
  };
}
