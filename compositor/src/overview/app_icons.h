#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct wl_event_loop;
struct wlr_buffer;

namespace andromeda {
  class MainLoopWorker;
}

namespace andromeda::ov {

  // App icons for the overview's title capsules, by app id: the .desktop file's Icon= (or the app id itself) looked up
  // in the GTK icon theme, Adwaita and hicolor, drawn on a worker thread. The least recently used go once the drawn
  // ones take over kMaxBytes or over kMaxMisses apps have none. One per server (Server::appIcons), shared by every
  // surface that shows app icons.
  class AppIcons {
  public:
    static constexpr std::size_t kMaxBytes = 16 * 1024 * 1024;
    static constexpr std::size_t kMaxMisses = 256;

    explicit AppIcons(wl_event_loop* loop);
    ~AppIcons();
    AppIcons(const AppIcons&) = delete;
    AppIcons& operator=(const AppIcons&) = delete;

    // The icon at `px` device pixels square, or null while it loads or when the app has none. The buffer stays owned
    // by this cache, which may drop it once the event loop runs again: whoever keeps it longer locks it.
    [[nodiscard]] wlr_buffer* get(std::string_view appId, int px);

    // Reads which icon theme is set, for a surface about to show icons. A new one drops the icons of the old.
    void refreshTheme();

    // `changed` runs on the event loop each time an icon finished loading or all were dropped, until unsubscribe(id).
    [[nodiscard]] std::uint64_t subscribe(std::function<void()> changed);
    void unsubscribe(std::uint64_t id);

  private:
    // A finished load; a null buffer: the app has no icon.
    struct Entry {
      std::string key; // "<app id>@<px>"
      wlr_buffer* buffer = nullptr;
    };

    void keep(std::string key, wlr_buffer* buffer);
    // The worker found `theme` set. True when it replaced another, whose icons are gone.
    bool noteTheme(std::string theme);
    void notify();
    void dropAll();

    std::unordered_set<std::string> m_loading; // keys on the worker, which nothing evicts
    std::list<Entry> m_entries;                // most recently used first
    std::unordered_map<std::string, std::list<Entry>::iterator> m_index;
    std::size_t m_bytes = 0; // pixels of the drawn icons
    std::size_t m_misses = 0;
    std::vector<std::pair<std::uint64_t, std::function<void()>>> m_listeners;
    std::uint64_t m_nextListener = 1;
    std::optional<std::string> m_theme; // of the icons kept; unset before the first load
    std::unique_ptr<MainLoopWorker> m_worker; // last: joined before the entries its results write go away
  };

} // namespace andromeda::ov
