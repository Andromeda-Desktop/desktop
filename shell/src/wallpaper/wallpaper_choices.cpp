#include "wallpaper/wallpaper_choices.h"

#include "config/config_service.h"
#include "config/theme_settings.h"
#include "core/files/resource_paths.h"
#include "util/file_utils.h"

#include <algorithm>
#include <filesystem>
#include <utility>

using andromeda::config::ensureTable;

WallpaperChoices& wallpaperChoices(ConfigService& store) { return store.state<WallpaperChoices>(); }

const WallpaperChoices& wallpaperChoices(const ConfigService& store) { return store.state<WallpaperChoices>(); }

WallpaperChoices::Batch::Batch(WallpaperChoices& choices) : m_choices(choices) { ++m_choices.m_batchDepth; }

WallpaperChoices::Batch::~Batch() {
  if (--m_choices.m_batchDepth == 0) {
    m_choices.announce(std::exchange(m_choices.m_notice, Notice::None));
  }
}

void WallpaperChoices::announce(Notice notice) {
  if (m_batchDepth > 0) {
    m_notice = std::max(m_notice, notice);
    return;
  }
  if (notice == Notice::None) {
    return;
  }
  if (notice == Notice::Reload) {
    m_store.reloadForStoredState();
  }
  if (m_changeCallback) {
    m_changeCallback();
  }
}

std::shared_ptr<void> WallpaperChoices::holdAnnouncements() { return std::make_shared<Batch>(*this); }

std::function<void()> WallpaperChoices::watchChanges() {
  return [this, oldDefault = m_defaultPath, oldLast = m_lastPath, oldMonitors = m_monitorPaths] {
    const bool changed = oldDefault != m_defaultPath || oldLast != m_lastPath || oldMonitors != m_monitorPaths;
    if (changed && m_changeCallback) {
      m_changeCallback();
    }
  };
}

void WallpaperChoices::dropCallbacks() { m_changeCallback = {}; }

void WallpaperChoices::setupCompleted() {
  // The bundled wallpaper is served via firstRunWallpaperPath() until setup
  // completes. Persist it so finishing the wizard does not clear the desktop.
  if (!hasConfiguredWallpaper()) {
    const auto bundled = paths::assetPath("andromeda-wallpaper.png");
    std::error_code ec;
    if (std::filesystem::exists(bundled, ec)) {
      setWallpaperPath(std::nullopt, bundled.string());
    }
  }
}

bool WallpaperChoices::hasConfiguredWallpaper() const {
  if (!m_defaultPath.empty() || !m_lastPath.empty()) {
    return true;
  }
  return !m_monitorPaths.empty();
}

std::string WallpaperChoices::firstRunWallpaperPath() const {
  if (!m_store.shouldRunSetupWizard()) {
    return {};
  }
  if (hasConfiguredWallpaper()) {
    return {};
  }
  const auto path = paths::assetPath("andromeda-wallpaper.png");
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return {};
  }
  return path.string();
}

std::string WallpaperChoices::getWallpaperPath(const std::string& connectorName) const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  auto it = m_monitorPaths.find(connectorName);
  if (it != m_monitorPaths.end()) {
    return it->second;
  }
  return m_defaultPath;
}

std::string WallpaperChoices::getDefaultWallpaperPath() const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  return m_defaultPath;
}

std::string WallpaperChoices::getPaletteWallpaperPath() const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  if (!m_lastPath.empty()) {
    return m_lastPath;
  }
  return m_defaultPath;
}

std::string WallpaperChoices::getGreeterSyncWallpaperPath() const {
  std::string palettePath = getPaletteWallpaperPath();
  if (!palettePath.empty()) {
    return palettePath;
  }

  std::vector<std::string> connectors;
  connectors.reserve(m_monitorPaths.size());
  for (const auto& [connector, path] : m_monitorPaths) {
    if (!path.empty()) {
      connectors.push_back(connector);
    }
  }
  std::ranges::sort(connectors);
  for (const std::string& connector : connectors) {
    return m_monitorPaths.at(connector);
  }
  return {};
}

void WallpaperChoices::setWallpaperChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void WallpaperChoices::setWallpaperPath(const std::optional<std::string>& connectorName, const std::string& path) {
  if (!m_store.stateEditable([this, connectorName, path] { setWallpaperPath(connectorName, path); })) {
    return;
  }

  bool changed = false;
  if (connectorName.has_value()) {
    auto it = m_monitorPaths.find(*connectorName);
    if (it == m_monitorPaths.end() || it->second != path) {
      m_monitorPaths[*connectorName] = path;
      changed = true;
    }
  } else {
    if (m_defaultPath != path) {
      m_defaultPath = path;
      changed = true;
    }
  }

  // Track the most recently applied wallpaper so palette generation still has a usable image
  // when wallpaper management is only used on a subset of displays (no default path set).
  const bool lastChanged = (m_lastPath != path);
  if (lastChanged) {
    m_lastPath = path;
    changed = true;
  }

  if (!changed) {
    return;
  }

  // Mirror the change into the overrides table so the save serializes it.
  toml::table& wallpaperTbl = m_store.storedStateTable("wallpaper");
  if (connectorName.has_value()) {
    auto* monitorsTbl = ensureTable(wallpaperTbl, "monitors");
    auto* monTbl = ensureTable(*monitorsTbl, *connectorName);
    monTbl->insert_or_assign("path", path);
  } else {
    auto* defaultTbl = ensureTable(wallpaperTbl, "default");
    defaultTbl->insert_or_assign("path", path);
  }
  if (lastChanged) {
    auto* lastTbl = ensureTable(wallpaperTbl, "last");
    lastTbl->insert_or_assign("path", path);
  }

  if (!m_store.saveStoredState()) {
    return;
  }
  announce(Notice::Callback);
}

void WallpaperChoices::clear() {
  m_defaultPath.clear();
  m_lastPath.clear();
  m_monitorPaths.clear();
}

void WallpaperChoices::read(const toml::table& tables) {
  clear();
  m_favorites.clear();

  if (const auto* wpDefault = tables["wallpaper"]["default"].as_table()) {
    if (auto v = (*wpDefault)["path"].value<std::string>()) {
      m_defaultPath = FileUtils::expandUserPath(*v).string();
    }
  }
  if (const auto* wpLast = tables["wallpaper"]["last"].as_table()) {
    if (auto v = (*wpLast)["path"].value<std::string>()) {
      m_lastPath = FileUtils::expandUserPath(*v).string();
    }
  }
  if (const auto* monitors = tables["wallpaper"]["monitors"].as_table()) {
    for (const auto& [key, value] : *monitors) {
      if (const auto* monTbl = value.as_table()) {
        if (auto v = (*monTbl)["path"].value<std::string>()) {
          m_monitorPaths[std::string(key.str())] = FileUtils::expandUserPath(*v).string();
        }
      }
    }
  }
  if (const auto* favorites = tables["wallpaper"]["favorite"].as_array()) {
    for (const auto& node : *favorites) {
      const auto* favTbl = node.as_table();
      if (favTbl == nullptr) {
        continue;
      }
      WallpaperFavorite favorite;
      if (auto path = (*favTbl)["path"].value<std::string>()) {
        favorite.path = FileUtils::normalizeWallpaperPath(FileUtils::expandEnvVars(*path));
        favorite.configuredPath = *path;
      }
      if (favorite.path.empty()) {
        continue;
      }
      if (auto modeKey = (*favTbl)["theme_mode"].value<std::string>()) {
        if (auto parsed = enumFromKey(kThemeModes, *modeKey)) {
          favorite.themeMode = parsed;
        }
      }
      m_favorites.push_back(std::move(favorite));
    }
  }
}

void WallpaperChoices::syncFavoritesToOverrides() {
  toml::table& wallpaperTbl = m_store.storedStateTable("wallpaper");
  if (m_favorites.empty()) {
    wallpaperTbl.erase("favorite");
    return;
  }

  toml::array favoritesArray;
  favoritesArray.reserve(m_favorites.size());
  for (const auto& favorite : m_favorites) {
    toml::table entry;
    entry.insert("path", favorite.configuredPath.empty() ? favorite.path : favorite.configuredPath);
    if (favorite.themeMode.has_value()) {
      entry.insert("theme_mode", std::string(enumToKey(kThemeModes, *favorite.themeMode)));
    }
    favoritesArray.push_back(std::move(entry));
  }
  wallpaperTbl.insert_or_assign("favorite", std::move(favoritesArray));
}

bool WallpaperChoices::isWallpaperFavorite(std::string_view path) const {
  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  return std::ranges::any_of(m_favorites, [&](const auto& favorite) { return favorite.path == normalized; });
}

const WallpaperFavorite* WallpaperChoices::wallpaperFavorite(std::string_view path) const {
  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  for (const auto& favorite : m_favorites) {
    if (favorite.path == normalized) {
      return &favorite;
    }
  }
  return nullptr;
}

void WallpaperChoices::addWallpaperFavorite(std::string path, const std::optional<WallpaperFavorite>& preset) {
  if (!m_store.stateEditable([this, path, preset] { addWallpaperFavorite(path, preset); })) {
    return;
  }

  path = FileUtils::normalizeWallpaperPath(path);
  if (path.empty()) {
    return;
  }

  std::erase_if(m_favorites, [&](const WallpaperFavorite& favorite) { return favorite.path == path; });
  WallpaperFavorite favorite = preset.value_or(WallpaperFavorite{});
  favorite.path = std::move(path);
  m_favorites.push_back(std::move(favorite));

  syncFavoritesToOverrides();
  (void)m_store.saveStoredState();
}

void WallpaperChoices::removeWallpaperFavorite(std::string_view path) {
  if (!m_store.stateEditable([this, path = std::string(path)] { removeWallpaperFavorite(path); })) {
    return;
  }

  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  const auto before = m_favorites.size();
  std::erase_if(m_favorites, [&](const WallpaperFavorite& favorite) { return favorite.path == normalized; });
  if (m_favorites.size() == before) {
    return;
  }

  syncFavoritesToOverrides();
  (void)m_store.saveStoredState();
}

void WallpaperChoices::setWallpaperFavoriteThemeMode(std::string_view path, ThemeMode themeMode) {
  if (!m_store.stateEditable([this, path = std::string(path), themeMode] {
        setWallpaperFavoriteThemeMode(path, themeMode);
      })) {
    return;
  }

  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  bool changed = false;
  for (auto& favorite : m_favorites) {
    if (favorite.path != normalized) {
      continue;
    }
    if (favorite.themeMode != themeMode) {
      favorite.themeMode = themeMode;
      changed = true;
    }
    break;
  }
  if (!changed) {
    return;
  }

  syncFavoritesToOverrides();
  (void)m_store.saveStoredState();
}

void WallpaperChoices::applyWallpaperSelection(
    const std::optional<std::string>& connectorName, const std::string& path, const WallpaperFavorite* applyTheme,
    const std::vector<std::string>& allConnectors
) {
  if (!m_store.stateEditable([this, connectorName, path,
                              favorite = applyTheme != nullptr ? std::optional(*applyTheme) : std::nullopt,
                              allConnectors] {
        applyWallpaperSelection(connectorName, path, favorite ? &*favorite : nullptr, allConnectors);
      })) {
    return;
  }

  bool changed = false;
  std::optional<ThemeMode> writtenMode;

  if (applyTheme != nullptr) {
    toml::table& themeTbl = m_store.storedStateTable("theme");
    if (applyTheme->themeMode.has_value() && m_store.writtenThemeMode() != *applyTheme->themeMode) {
      writtenMode = applyTheme->themeMode;
      themeTbl.insert_or_assign("mode", std::string(enumToKey(kThemeModes, *writtenMode)));
      changed = true;
    }
  }

  toml::table& wallpaperTbl = m_store.storedStateTable("wallpaper");

  if (connectorName.has_value() && !connectorName->empty()) {
    auto it = m_monitorPaths.find(*connectorName);
    if (it == m_monitorPaths.end() || it->second != path) {
      m_monitorPaths[*connectorName] = path;
      changed = true;
    }
    auto* monitorsTbl = ensureTable(wallpaperTbl, "monitors");
    auto* monTbl = ensureTable(*monitorsTbl, *connectorName);
    monTbl->insert_or_assign("path", path);
  } else {
    for (const auto& connector : allConnectors) {
      if (connector.empty()) {
        continue;
      }
      auto it = m_monitorPaths.find(connector);
      if (it == m_monitorPaths.end() || it->second != path) {
        m_monitorPaths[connector] = path;
        changed = true;
      }
      auto* monitorsTbl = ensureTable(wallpaperTbl, "monitors");
      auto* monTbl = ensureTable(*monitorsTbl, connector);
      monTbl->insert_or_assign("path", path);
    }
    if (m_defaultPath != path) {
      m_defaultPath = path;
      changed = true;
    }
    auto* defaultTbl = ensureTable(wallpaperTbl, "default");
    defaultTbl->insert_or_assign("path", path);
  }

  if (m_lastPath != path) {
    m_lastPath = path;
    changed = true;
    auto* lastTbl = ensureTable(wallpaperTbl, "last");
    lastTbl->insert_or_assign("path", path);
  }

  if (!changed) {
    return;
  }

  if (!m_store.saveStoredState(writtenMode)) {
    return;
  }
  announce(Notice::Reload);
}
