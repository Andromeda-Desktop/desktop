#include "wallpaper_client.h"

#include "core/log.h"
#include "dbus/reply_log.h"
#include "dbus/session_bus.h"

#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace {
  namespace wire = wallpaper_wire;

  constexpr Logger kLog("wallpaper");
  constexpr auto kProperties = "org.freedesktop.DBus.Properties";

  wallpaper_model::Selection decode(const wire::Selection& selection) {
    const auto& [connector, label, wallpaper, light, dark, fill] = selection;
    return {connector, label, wallpaper, light, dark, fill};
  }

  wallpaper_model::Choices decode(const std::map<std::string, sdbus::Variant>& properties) {
    wallpaper_model::Choices choices;
    for (const auto& output : properties.at(wire::kOutputs).get<std::vector<wire::Selection>>()) {
      choices.outputs.push_back(decode(output));
    }
    choices.all = decode(properties.at(wire::kAll).get<wire::Selection>());
    if (const auto lock = properties.find(wire::kLock); lock != properties.end()) {
      choices.lock = decode(lock->second.get<wire::Selection>());
    }
    choices.fillMode = properties.at(wire::kFillMode).get<std::string>();
    for (const auto& favorite : properties.at(wire::kFavorites).get<std::vector<wire::Favorite>>()) {
      const auto& [path, theme] = favorite;
      choices.favorites.push_back({path, theme});
    }
    choices.lightMode = properties.at(wire::kLightMode).get<bool>();
    choices.sort = wallpaper_model::sortModeFromState(properties.at(wire::kSort).get<std::string>());
    choices.flatten = properties.at(wire::kFlatten).get<bool>();
    return choices;
  }
} // namespace

WallpaperClient::WallpaperClient(SessionBus& bus, std::function<void()> changed)
    : m_changed(std::move(changed)),
      m_proxy(sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{wire::kService}, sdbus::ObjectPath{wire::kPath}
      )) {
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kProperties)
      .call([this](
                const std::string& interface, const std::map<std::string, sdbus::Variant>&,
                const std::vector<std::string>&
            ) {
        if (interface == wire::kInterface) {
          fetch();
        }
      });
  m_shellWatch = NameOwnerWatch::name(
      bus.connection(), wire::kService, [this](const std::string&, const std::string&, const std::string& owner) {
        if (owner.empty()) {
          m_fetch.cancel();
          setLink(Link::Absent);
        } else {
          fetch();
        }
      }
  );
}

void WallpaperClient::fetch() {
  m_fetch.cancel();
  try {
    m_fetch = m_proxy->callMethodAsync("GetAll")
                  .onInterface(kProperties)
                  .withArguments(std::string(wire::kInterface))
                  .uponReplyInvoke([this](
                                       std::optional<sdbus::Error> error,
                                       const std::map<std::string, sdbus::Variant>& properties
                                   ) {
                    if (error) {
                      kLog.warn("GetAll failed: {}", error->getMessage());
                      setLink(Link::Absent);
                      return;
                    }
                    try {
                      m_choices = decode(properties);
                    } catch (const std::exception& e) {
                      kLog.warn("unusable {}: {}", wire::kInterface, e.what());
                      setLink(Link::Absent);
                      return;
                    }
                    m_link = Link::Ready;
                    m_changed();
                  });
  } catch (const sdbus::Error& error) {
    kLog.warn("GetAll failed: {}", error.getMessage());
    setLink(Link::Absent);
  }
}

void WallpaperClient::setLink(Link link) {
  if (m_link == link) {
    return;
  }
  m_link = link;
  if (link == Link::Absent) {
    m_choices = {};
  }
  m_changed();
}

template <typename... Args> void WallpaperClient::call(const char* method, const Args&... args) {
  try {
    m_proxy->callMethodAsync(method)
        .onInterface(wire::kInterface)
        .withArguments(args...)
        .uponReplyInvoke(logReply(kLog, method));
  } catch (const sdbus::Error& error) {
    kLog.warn("{} failed: {}", method, error.getMessage());
  }
}

void WallpaperClient::apply(const std::string& output, const std::string& value, bool favoriteTheme) {
  call(wire::kApply, output, value, favoriteTheme);
}

void WallpaperClient::setFillMode(const std::string& mode) { call(wire::kSetFillMode, mode); }

void WallpaperClient::setFolder(const std::string& output, const std::string& path) {
  call(wire::kSetFolder, output, path);
}

void WallpaperClient::addFavorite(const std::string& output, const std::string& path) {
  call(wire::kAddFavorite, output, path);
}

void WallpaperClient::removeFavorite(const std::string& path) { call(wire::kRemoveFavorite, path); }

void WallpaperClient::setView(wallpaper_model::SortMode sort, bool flatten) {
  m_choices.sort = sort;
  m_choices.flatten = flatten;
  call(wire::kSetView, std::string(wallpaper_model::sortModeStateValue(sort)), flatten);
}
