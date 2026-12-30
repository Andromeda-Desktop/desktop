#pragma once

#include "dbus/name_owner_watch.h"
#include "wallpaper_model.h"

#include <functional>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>

class SessionBus;

// The shell's org.andromeda.Wallpaper1. Every call is asynchronous.
class WallpaperClient {
public:
  enum class Link : std::uint8_t {
    Waiting, // no answer yet
    Ready,
    Absent, // the shell is not running or lacks the interface
  };

  // `changed` runs when the link or the choices change.
  WallpaperClient(SessionBus& bus, std::function<void()> changed);
  WallpaperClient(const WallpaperClient&) = delete;
  WallpaperClient& operator=(const WallpaperClient&) = delete;

  [[nodiscard]] Link link() const noexcept { return m_link; }
  [[nodiscard]] const wallpaper_model::Choices& choices() const noexcept { return m_choices; }

  void apply(const std::string& output, const std::string& value, bool favoriteTheme);
  void setFillMode(const std::string& mode);
  // The folder `output` lists its pictures from. Only a shell with a lock Selection has it (Choices::lock).
  void setFolder(const std::string& output, const std::string& path);
  void addFavorite(const std::string& output, const std::string& path);
  void removeFavorite(const std::string& path);
  // The new view shows at once; the shell keeps it.
  void setView(wallpaper_model::SortMode sort, bool flatten);

private:
  void fetch();
  void setLink(Link link);
  template <typename... Args> void call(const char* method, const Args&... args);

  std::function<void()> m_changed;
  Link m_link = Link::Waiting;
  wallpaper_model::Choices m_choices;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  sdbus::PendingAsyncCall m_fetch;
  NameOwnerWatch m_shellWatch;
};
