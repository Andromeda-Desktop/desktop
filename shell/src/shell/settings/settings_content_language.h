#pragma once

#include "shell/settings/settings_row_pieces.h"
#include "dbus/locale/locale_service.h"
#include "system/xkb_layout_catalog.h"

#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsLanguageContext {
    float scale = 1.0F;
    // The part's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    const LocaleService* locale = nullptr;
    const xkb::Catalog* catalog = nullptr;
    // (locale id, display name) from loadLocaleNames(); empty while it loads.
    std::span<const std::pair<std::string, std::string>> locales;
    // Full locale1 assignment list ("LANG=…", "LC_TIME=…").
    std::function<void(std::vector<std::string>)> setLocale;
    // layout, variant
    std::function<void(std::string, std::string)> setX11Layout;
    // Settings › Keyboard, where the session's input sources live.
    std::function<void()> openKeyboard;
    OpenPart parts;
  };

  // The system's language and region with a preview of its formats, Andromeda's own language, and the keyboard.
  void addSettingsLanguage(Flex& content, const SettingsLanguageContext& ctx);

  // Every supported locale with its glibc display name; blocking (one newlocale each): run it off the main thread.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> loadLocaleNames();
  // "English (United States)" from glibc's LC_IDENTIFICATION; the locale id when it is not installed.
  [[nodiscard]] std::string localeName(const std::string& id);

} // namespace settings
