#pragma once

#include "core/files/directory_watcher.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>

// Tells from the events of the Downloads folder when a download has finished. Browsers write under a partial name and
// rename it, other tools write the file in place; a file that was there before and is only edited is no download.
class FinishedDownloads {
public:
  using Event = DirectoryWatcher::Event;

  // The name of the file that has just finished, if this event finishes one.
  [[nodiscard]] std::optional<std::string> on(Event event, const std::string& name, const std::string& newName) {
    switch (event) {
    case Event::Created:
      if (!partial(name) && m_writing.size() < kMaxWriting) {
        m_writing.insert(name);
      }
      return std::nullopt;
    case Event::Written:
      return m_writing.erase(name) > 0 ? finished(name) : std::nullopt;
    case Event::MovedIn:
      return finished(name);
    case Event::Renamed:
      m_writing.erase(name);
      m_writing.erase(newName);
      return partial(name) ? finished(newName) : std::nullopt;
    case Event::Deleted:
      m_writing.erase(name);
      return std::nullopt;
    case Event::Gone:
    case Event::Overflow:
      m_writing.clear();
      return std::nullopt;
    case Event::Changed:
      return std::nullopt;
    }
    return std::nullopt;
  }

  // A download still on its way: Firefox, Chrome, Safari and Epiphany, Opera, and what others write.
  [[nodiscard]] static bool partial(std::string_view name) {
    static constexpr std::array<std::string_view, 7> kEndings{
        ".part", ".crdownload", ".download", ".opdownload", ".partial", ".tmp", ".aria2",
    };
    return name.starts_with('.') || std::ranges::any_of(kEndings, [&](std::string_view end) { return name.ends_with(end); });
  }

private:
  static constexpr std::size_t kMaxWriting = 256;

  [[nodiscard]] static std::optional<std::string> finished(const std::string& name) {
    return name.empty() || partial(name) ? std::nullopt : std::optional(name);
  }

  std::unordered_set<std::string> m_writing; // created here and not closed yet
};
