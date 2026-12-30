#include "dbus/andromeda/wallpaper_bus_service.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "config/theme_settings.h"
#include "core/log.h"
#include "dbus/session_bus.h"
#include "lockscreen/lock_wallpaper_selection.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/core/color.h"
#include "ui/palette.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_selection.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

  namespace wire = wallpaper_wire;

  constexpr Logger kLog("wallpaper-bus");

  static_assert(std::size(kWallpaperFillModes) == wire::kFillModes.size());
  static_assert(std::ranges::all_of(kWallpaperFillModes, [](const auto& mode) {
    return std::ranges::contains(wire::kFillModes, mode.key);
  }));

  sdbus::Error refusal(const char* name, const std::string& why) { return {sdbus::Error::Name{name}, why}; }

  // Throws unless `value` is an absolute path or a colour; returns true for a colour.
  bool requireWellFormed(const std::string& value) {
    if (value.size() > wire::kMaxPathBytes) {
      throw refusal(wire::kTooLong, "the value is too long");
    }
    if (value.starts_with(wire::kColorPrefix)) {
      Color color;
      if (!tryParseHexColor(std::string_view(value).substr(wire::kColorPrefix.size()), color)) {
        throw refusal(wire::kBadColor, "that is not a colour");
      }
      return true;
    }
    if (!std::filesystem::path(value).is_absolute()) {
      throw refusal(wire::kBadPath, "the path is not absolute");
    }
    return false;
  }

  void requirePicture(const std::string& value) {
    if (requireWellFormed(value)) {
      return;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(value, ec) || ::access(value.c_str(), R_OK) != 0) {
      throw refusal(wire::kBadPath, "there is no readable file at that path");
    }
  }

} // namespace

WallpaperBusService::WallpaperBusService(
    SessionBus& bus, ConfigService& config, std::function<const std::vector<WaylandOutput>&()> outputs,
    std::function<bool()> paletteIsLight
)
    : m_config(config), m_outputs(std::move(outputs)), m_paletteIsLight(std::move(paletteIsLight)),
      m_object(sdbus::createObject(bus.connection(), sdbus::ObjectPath{wire::kPath})) {
  m_object
      ->addVTable(
          sdbus::registerProperty(wire::kVersionProperty)
              .withGetter([] { return wire::kVersion; })
              .withUpdateBehavior(sdbus::Flags::CONST_PROPERTY_VALUE),
          sdbus::registerProperty(wire::kOutputs).withGetter([this] { return outputSelections(); }),
          sdbus::registerProperty(wire::kAll).withGetter([this] { return selection({}); }),
          sdbus::registerProperty(wire::kLock).withGetter([this] { return lockSelection(); }),
          sdbus::registerProperty(wire::kFillMode).withGetter([this] { return fillMode(); }),
          sdbus::registerProperty(wire::kFavorites).withGetter([this] { return favorites(); }),
          sdbus::registerProperty(wire::kLightMode).withGetter([this] { return lightMode(); }),
          sdbus::registerProperty(wire::kSort).withGetter([this] { return sortMode(); }),
          sdbus::registerProperty(wire::kFlatten).withGetter([this] {
            return wallpaper::includesSubfolders(m_config);
          }),
          sdbus::registerMethod(wire::kApply).implementedAs(
              [this](const std::string& output, const std::string& value, bool favoriteTheme) {
                apply(output, value, favoriteTheme);
              }
          ),
          sdbus::registerMethod(wire::kSetFillMode).implementedAs([this](const std::string& mode) { setFillMode(mode); }),
          sdbus::registerMethod(wire::kAddFavorite).implementedAs(
              [this](const std::string& output, const std::string& path) { addFavorite(output, path); }
          ),
          sdbus::registerMethod(wire::kRemoveFavorite).implementedAs([this](const std::string& path) {
            removeFavorite(path);
          }),
          sdbus::registerMethod(wire::kSetView).implementedAs([this](const std::string& sort, bool flatten) {
            setView(sort, flatten);
          }),
          sdbus::registerMethod(wire::kSetFolder).implementedAs(
              [this](const std::string& output, const std::string& path) { setFolder(output, path); }
          )
      )
      .forInterface(wire::kInterface);
  m_appWatch = NameOwnerWatch::name(
      bus.connection(), wire::kApp, [this](const std::string&, const std::string&, const std::string& owner) {
        m_appOwner = owner;
        if (appRunning()) {
          m_sent = state();
        }
      }
  );
}

void WallpaperBusService::refresh() {
  if (!appRunning()) {
    return;
  }
  State now = state();
  std::vector<sdbus::PropertyName> changed;
  const auto note = [&changed](bool differs, const char* property) {
    if (differs) {
      changed.emplace_back(property);
    }
  };
  note(now.outputs != m_sent.outputs, wire::kOutputs);
  note(now.all != m_sent.all, wire::kAll);
  note(now.lock != m_sent.lock, wire::kLock);
  note(now.fillMode != m_sent.fillMode, wire::kFillMode);
  note(now.favorites != m_sent.favorites, wire::kFavorites);
  note(now.lightMode != m_sent.lightMode, wire::kLightMode);
  note(now.sort != m_sent.sort, wire::kSort);
  note(now.flatten != m_sent.flatten, wire::kFlatten);
  m_sent = std::move(now);
  if (!changed.empty()) {
    m_object->emitPropertiesChangedSignal(wire::kInterface, changed);
  }
}

WallpaperBusService::State WallpaperBusService::state() const {
  return {
      .outputs = outputSelections(),
      .all = selection({}),
      .lock = lockSelection(),
      .fillMode = fillMode(),
      .favorites = favorites(),
      .lightMode = lightMode(),
      .sort = sortMode(),
      .flatten = wallpaper::includesSubfolders(m_config),
  };
}

wallpaper_wire::Selection WallpaperBusService::selection(const std::string& connector) const {
  const WallpaperConfig& config = wallpaperSettings(m_config.config());
  const auto& outputs = m_outputs();
  const std::string current = wallpaper::selectionWallpaper(m_config, connector);

  std::optional<Color> fill;
  Color parsed;
  if (current.starts_with(wire::kColorPrefix)
      && tryParseHexColor(std::string_view(current).substr(wire::kColorPrefix.size()), parsed)) {
    fill = parsed;
  }
  if (!fill && !connector.empty()) {
    for (const auto& override : config.monitorOverrides) {
      if (override.match == connector && override.fillColor) {
        fill = resolveColorSpec(*override.fillColor);
        break;
      }
    }
  }
  if (!fill && config.fillColor) {
    fill = resolveColorSpec(*config.fillColor);
  }

  return {
      connector,
      connector,
      current,
      wallpaper::selectionDirectory(config, outputs, connector, ThemeMode::Light),
      wallpaper::selectionDirectory(config, outputs, connector, ThemeMode::Dark),
      fill ? formatRgbHex(*fill) : std::string{},
  };
}

wallpaper_wire::Selection WallpaperBusService::lockSelection() const {
  const Config& config = m_config.config();
  const std::string& own = lockscreenSettings(config).wallpaper;
  Color fill;
  const bool colour = own.starts_with(wire::kColorPrefix)
      && tryParseHexColor(std::string_view(own).substr(wire::kColorPrefix.size()), fill);
  return {
      wire::kLockScreen,
      std::string{},
      own,
      lock_wallpaper::directory(config, ThemeMode::Light),
      lock_wallpaper::directory(config, ThemeMode::Dark),
      colour ? formatRgbHex(fill) : std::string{},
  };
}

std::vector<wallpaper_wire::Selection> WallpaperBusService::outputSelections() const {
  std::vector<wire::Selection> selections;
  for (const auto& connector : wallpaper::displayConnectors(m_outputs())) {
    selections.push_back(selection(connector));
  }
  return selections;
}

std::string WallpaperBusService::fillMode() const {
  return std::string(enumToKey(kWallpaperFillModes, wallpaperSettings(m_config.config()).fillMode));
}

std::vector<wallpaper_wire::Favorite> WallpaperBusService::favorites() const {
  std::vector<wire::Favorite> favorites;
  for (const auto& favorite : wallpaperChoices(m_config).wallpaperFavorites()) {
    const std::string theme = favorite.themeMode == ThemeMode::Light ? "light"
        : favorite.themeMode == ThemeMode::Dark                      ? "dark"
                                                                     : "";
    favorites.emplace_back(favorite.path, theme);
  }
  return favorites;
}

bool WallpaperBusService::lightMode() const {
  const ThemeMode configured = shellThemeMode(themeSettings(m_config.config()));
  return wallpaper::effectiveThemeMode(configured, m_paletteIsLight()) == ThemeMode::Light;
}

std::string WallpaperBusService::sortMode() const {
  const std::string saved = m_config.stateString("wallpaper_panel", "sort").value_or(std::string{});
  return std::ranges::contains(wire::kSortModes, saved) ? saved : std::string(wire::kSortModes.front());
}

void WallpaperBusService::requireOutput(const std::string& output) const {
  if (output.size() > wire::kMaxOutputBytes) {
    throw refusal(wire::kTooLong, "the output name is too long");
  }
  if (!output.empty() && !std::ranges::contains(wallpaper::displayConnectors(m_outputs()), output)) {
    throw refusal(wire::kUnknownOutput, "there is no such output");
  }
}

void WallpaperBusService::apply(const std::string& output, const std::string& value, bool favoriteTheme) {
  if (output == wire::kLockScreen) {
    if (!value.empty()) {
      requirePicture(value);
    }
    if (lock_wallpaper::apply(m_config, value)) {
      kLog.info("applied lock screen wallpaper {}", value.empty() ? "of the desktop" : value);
    }
    refresh();
    return;
  }
  requireOutput(output);
  requirePicture(value);
  wallpaper::applySelection(
      m_config, m_outputs(), output, value, favoriteTheme ? wallpaper::favoriteTheme(m_config, value) : nullptr
  );
  kLog.info("applied wallpaper {} to {}", value, output.empty() ? "ALL" : output);
  refresh();
}

void WallpaperBusService::setFillMode(const std::string& mode) {
  if (!std::ranges::contains(wire::kFillModes, mode)) {
    throw refusal(wire::kBadValue, "there is no such fill mode");
  }
  (void)m_config.setOverride({"wallpaper", "fill_mode"}, mode);
  refresh();
}

void WallpaperBusService::addFavorite(const std::string& output, const std::string& path) {
  requireOutput(output);
  requirePicture(path);
  if (wallpaperChoices(m_config).isWallpaperFavorite(path)) {
    return;
  }
  std::optional<WallpaperFavorite> preset;
  const std::string current = wallpaper::selectionWallpaper(m_config, output);
  if (!current.empty() && wallpaper::samePicture(path, current)) {
    preset = WallpaperFavorite{};
    preset->themeMode = themeSettings(m_config.config()).mode;
  }
  wallpaperChoices(m_config).addWallpaperFavorite(path, preset);
  refresh();
}

// A favourite whose file is gone can still be removed.
void WallpaperBusService::removeFavorite(const std::string& path) {
  (void)requireWellFormed(path);
  wallpaperChoices(m_config).removeWallpaperFavorite(path);
  refresh();
}

void WallpaperBusService::setView(const std::string& sort, bool flatten) {
  if (!std::ranges::contains(wire::kSortModes, sort)) {
    throw refusal(wire::kBadValue, "there is no such sort order");
  }
  // Only a changed choice is written.
  if (sort != sortMode()) {
    (void)m_config.setStateString("wallpaper_panel", "sort", sort);
  }
  if (flatten != wallpaper::includesSubfolders(m_config)) {
    (void)m_config.setStateBool("wallpaper_panel", "flatten", flatten);
  }
  refresh();
}

void WallpaperBusService::setFolder(const std::string& output, const std::string& path) {
  const bool lock = output == wire::kLockScreen;
  if (!lock) {
    requireOutput(output);
  }
  std::error_code ec;
  if (path.size() > wire::kMaxPathBytes) {
    throw refusal(wire::kTooLong, "the path is too long");
  }
  if (!std::filesystem::path(path).is_absolute() || !std::filesystem::is_directory(path, ec)) {
    throw refusal(wire::kBadPath, "there is no folder at that path");
  }
  const ThemeMode mode = lightMode() ? ThemeMode::Light : ThemeMode::Dark;
  if (lock) {
    (void)m_config.setOverride(
        {"lockscreen", "wallpaper_directory"}, lock_wallpaper::directorySetting(m_config.config(), mode, path)
    );
  } else {
    (void)m_config.setOverride(
        wallpaper::selectionDirectorySetting(wallpaperSettings(m_config.config()), m_outputs(), output, mode), path
    );
  }
  refresh();
}
