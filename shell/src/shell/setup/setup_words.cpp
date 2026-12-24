#include "shell/setup/setup_words.h"

#include "config/color_spec.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_pages.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <set>

namespace setup {
  namespace {

    using Json = nlohmann::json;

    constexpr std::size_t kNameLimit = 200;

    // The reader of the helper's JSON has already refused text that is not UTF-8.
    std::pair<char32_t, std::size_t> decode(std::string_view text) {
      const auto byte = [&text](std::size_t i) {
        return i < text.size() ? static_cast<unsigned char>(text[i]) : 0U;
      };
      const unsigned first = byte(0);
      const std::size_t length = first < 0x80 ? 1 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
      char32_t point = length == 1 ? first : first & (0x7FU >> length);
      for (std::size_t i = 1; i < length; ++i) {
        point = (point << 6U) | (byte(i) & 0x3FU);
      }
      return {point, std::min(length, text.size())};
    }

    bool hidden(char32_t c) {
      return c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0x061C || c == 0x200E || c == 0x200F
          || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);
    }

    std::string onOff(bool on) { return i18n::tr(on ? "common.states.on" : "common.states.off"); }

    std::string scalarText(const Json& value) {
      return value.is_string() ? value.get<std::string>() : value.dump();
    }

    const std::string* optionLabelFor(const std::vector<settings::SelectOption>& options, const std::string& value) {
      const auto it = std::ranges::find(options, value, &settings::SelectOption::value);
      return it == options.end() ? nullptr : &it->label;
    }

    std::string listText(const Json& value, const std::vector<settings::SelectOption>& options) {
      std::string out;
      for (const Json& item : value) {
        const std::string raw = scalarText(item);
        const std::string* label = optionLabelFor(options, raw);
        out += (out.empty() ? "" : ", ") + (label != nullptr ? *label : printable(raw));
        if (out.size() > kNameLimit) {
          break;
        }
      }
      return out.empty() ? i18n::tr("settings.setup.values.none") : shownName(out);
    }

    std::optional<std::string> numberText(const Json& value, bool integer, const std::string& suffix) {
      if (!value.is_number()) {
        return std::nullopt;
      }
      return settings::formatSliderText(value.get<double>(), integer, suffix);
    }

    std::optional<ValueText> controlText(const settings::SettingEntry& entry, const Json& value) {
      return std::visit(
          [&value]<typename Control>(const Control& control) -> std::optional<ValueText> {
            if constexpr (std::is_same_v<Control, settings::ToggleSetting>) {
              if (value.is_string() && !control.valuePath.empty()) {
                const std::string raw = value.template get<std::string>();
                if (raw == control.onValue || raw == control.offValue) {
                  return ValueText{.text = onOff(raw == control.onValue), .dot = {}};
                }
              }
            } else if constexpr (std::is_same_v<Control, settings::SelectSetting>) {
              const std::string raw = scalarText(value);
              if (const auto it = std::ranges::find(control.options, raw, &settings::SelectOption::value);
                  it != control.options.end()) {
                ValueText out{.text = it->label, .dot = {}};
                if (!it->preview.swatches.empty()) {
                  out.dot = it->preview.swatches.front();
                }
                return out;
              }
            } else if constexpr (std::is_same_v<Control, settings::SearchPickerSetting>) {
              if (const std::string* label = optionLabelFor(control.options, scalarText(value))) {
                return ValueText{.text = *label, .dot = {}};
              }
            } else if constexpr (std::is_same_v<Control, settings::SliderSetting>) {
              if (const auto text = numberText(value, control.integerValue, control.valueSuffix)) {
                return ValueText{.text = *text, .dot = {}};
              }
            } else if constexpr (std::is_same_v<Control, settings::StepperSetting>) {
              if (const auto text = numberText(value, true, control.valueSuffix)) {
                return ValueText{.text = *text, .dot = {}};
              }
            } else if constexpr (std::is_same_v<Control, settings::MultiSelectSetting>) {
              if (value.is_array()) {
                return ValueText{.text = listText(value, control.options), .dot = {}};
              }
            } else if constexpr (std::is_same_v<Control, settings::ListSetting>) {
              if (value.is_array()) {
                return ValueText{.text = listText(value, control.suggestedOptions), .dot = {}};
              }
            } else if constexpr (std::is_same_v<Control, settings::ColorSpecPickerSetting>) {
              if (value.is_string() && !value.template get<std::string>().empty()) {
                const std::string raw = value.template get<std::string>();
                return ValueText{.text = shownName(raw), .dot = colorSpecFromConfigString(raw)};
              }
            }
            return std::nullopt;
          },
          entry.control
      );
    }

    bool isPicture(const std::filesystem::path& path) {
      constexpr std::array<std::string_view, 9> kExtensions{
          ".png", ".jpg", ".jpeg", ".webp", ".avif", ".jxl", ".bmp", ".gif", ".svg"
      };
      return std::ranges::contains(kExtensions, StringUtils::toLower(path.extension().string()));
    }

    // A picture that came with a setup is stored under a hash of its content, so it has no name to show.
    std::string pictureText(const std::filesystem::path& path) {
      if (path.parent_path().filename() == "images" && path.parent_path().parent_path().filename() == "setups") {
        return i18n::tr("settings.setup.values.imported-picture");
      }
      return shownName(path.filename().string());
    }

    // A whole file is compared by a digest of its content: which one it is matters, the digest says nothing.
    ValueText fileText(const Json& value, bool now) {
      const char* key = value.is_null() ? "settings.setup.values.none"
          : now                         ? "settings.setup.values.from-the-file"
                                        : "settings.setup.values.yours";
      return {.text = i18n::tr(key), .dot = {}};
    }

    ValueText plainText(const Json& value) {
      if (value.is_object()) {
        if (const auto it = value.find("path"); value.size() == 1 && it != value.end() && it->is_string()) {
          return {.text = pictureText(it->get<std::string>()), .dot = {}};
        }
      }
      if (value.is_boolean()) {
        return {.text = onOff(value.get<bool>()), .dot = {}};
      }
      if (value.is_array()) {
        return {.text = listText(value, {}), .dot = {}};
      }
      if (value.is_number_float()) {
        return {.text = std::format("{}", value.get<double>()), .dot = {}};
      }
      if (!value.is_string()) {
        return {.text = shownName(value.dump()), .dot = {}};
      }
      const std::string raw = value.get<std::string>();
      if (raw.empty()) {
        return {.text = i18n::tr("settings.setup.values.none"), .dot = {}};
      }
      // The helper sends this word in place of a secret.
      if (raw == "hidden") {
        return {.text = i18n::tr("settings.setup.values.hidden"), .dot = {}};
      }
      Color color;
      if (raw.starts_with('#') && tryParseHexColor(raw, color)) {
        return {.text = raw, .dot = fixedColorSpec(color)};
      }
      const std::filesystem::path path(raw);
      return {.text = raw.contains('/') && isPicture(path) ? pictureText(path) : shownName(raw), .dot = {}};
    }

    // The settings people know that have no row in Settings, by owner and path; no owner: any of them.
    struct NamedSetting {
      std::string_view owner;
      std::string_view path;
      const char* key;
    };
    constexpr std::array<NamedSetting, 7> kNamedSettings{{
        {"shell", "wallpaper.default", "settings.setup.names.wallpaper"},
        {"shell", "plugins.auto_update", "settings.setup.names.plugin-updates"},
        {"", "theme-overrides.font.ui", "settings.setup.names.font"},
        {"files", "files/config/theme-overrides.toml", "settings.setup.names.theme-overrides"},
        {"compositor", "appearance.corner_scale", "settings.setup.names.window-corners"},
        {"compositor", "appearance.scheme", "settings.setup.names.window-scheme"},
        {"compositor", "appearance.ui_scale", "settings.setup.names.window-size"},
    }};

    // "Shortcut Super+Shift+T" for `keybinds.Mod+Shift+t` of the compositor.
    std::optional<std::string> shortcutName(std::string_view owner, std::string_view path) {
      constexpr std::string_view kPrefix = "keybinds.";
      if (owner != "compositor" || !path.starts_with(kPrefix)) {
        return std::nullopt;
      }
      const std::string_view rest = path.substr(kPrefix.size());
      std::string keys(rest.substr(0, rest.find('.')));
      if (keys.starts_with("Mod+")) {
        keys.replace(0, 3, "Super");
      }
      return i18n::tr("settings.setup.commands.shortcut", "keys", shownName(keys));
    }

    // "Dock icon" for `theme-overrides.dock.icon`: the path without the names of what holds it.
    std::string readableName(std::string_view owner, std::string_view path) {
      std::string words;
      if (owner.starts_with("app.")) {
        words = std::string(owner.substr(4)) + " ";
      }
      if (owner == "files") {
        // files/<root>/<name>.<extension>
        for (int skipped = 0; skipped < 2 && path.contains('/'); ++skipped) {
          path.remove_prefix(path.find('/') + 1);
        }
        path = path.substr(0, path.rfind('.'));
      }
      constexpr std::string_view kContainer = "theme-overrides.";
      if (path.starts_with(kContainer)) {
        path.remove_prefix(kContainer.size());
      }
      words += path;
      std::ranges::replace_if(words, [](char c) { return c == '.' || c == '_' || c == '-' || c == '/'; }, ' ');
      if (!words.empty()) {
        words[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(words[0])));
      }
      return shownName(words);
    }

    // "Bar, dock, 6 widgets": the words that apply, the first one capitalized.
    std::string listed(const std::vector<std::string>& words) {
      std::string out;
      for (const std::string& word : words) {
        out += (out.empty() ? "" : ", ") + word;
      }
      if (!out.empty()) {
        out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
      }
      return out;
    }

    // The distinct keys right under `prefix` among the paths of one owner.
    std::size_t keysUnder(const std::vector<Path>& paths, std::string_view owner, std::string_view prefix) {
      std::set<std::string_view> keys;
      for (const Path& path : paths) {
        if (path.owner == owner && path.path.starts_with(prefix)) {
          const std::string_view rest = std::string_view(path.path).substr(prefix.size());
          keys.insert(rest.substr(0, rest.find('.')));
        }
      }
      return keys.size();
    }

    bool anyUnder(const std::vector<Path>& paths, std::string_view prefix) {
      return std::ranges::any_of(paths, [prefix](const Path& path) { return path.path.starts_with(prefix); });
    }

    std::string countText(std::string_view key, std::size_t count) {
      return i18n::trp(key, static_cast<long>(count));
    }

  } // namespace

  std::string printable(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
      const auto [point, length] = decode(text.substr(at));
      if (point == '\n') {
        out += "\\n";
      } else if (point == '\t') {
        out += "\\t";
      } else if (point == '\r') {
        out += "\\r";
      } else if (hidden(point)) {
        out += std::format("\\u{{{:04X}}}", static_cast<std::uint32_t>(point));
      } else {
        out += text.substr(at, length);
      }
      at += length;
    }
    return out;
  }

  std::string commandText(std::string_view text) {
    std::string out;
    for (std::size_t at = 0;;) {
      const std::size_t end = text.find('\n', at);
      if (end == std::string_view::npos) {
        return out + printable(text.substr(at));
      }
      out += printable(text.substr(at, end - at)) + "↵\n";
      at = end + 1;
    }
  }

  std::string shownName(std::string_view name) {
    std::size_t at = 0;
    for (std::size_t count = 0; at < name.size() && count < kNameLimit; ++count) {
      at += decode(name.substr(at)).second;
    }
    return printable(name.substr(0, at)) + (at < name.size() ? "…" : "");
  }

  std::string versionText(std::string_view version) {
    constexpr std::string_view kProgram = "andromeda ";
    if (version.starts_with(kProgram)) {
      version.remove_prefix(kProgram.size());
    }
    return shownName(version);
  }

  ValueText valueText(const settings::SettingEntry* entry, const Json& value) {
    if (value.is_null()) {
      return {.text = i18n::tr("settings.setup.values.default"), .dot = {}};
    }
    if (entry != nullptr) {
      if (auto text = controlText(*entry, value)) {
        return *text;
      }
    }
    return plainText(value);
  }

  const settings::SettingEntry*
  findEntry(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path) {
    if (owner != "shell" && owner != "compositor") {
      return nullptr;
    }
    std::vector<std::string> wanted;
    if (owner == "compositor") {
      wanted.emplace_back("andromeda");
    }
    for (const auto part : StringUtils::split(path, '.')) {
      wanted.emplace_back(part);
    }
    const auto it = std::ranges::find_if(registry, [&wanted](const settings::SettingEntry& entry) {
      const auto* toggle = std::get_if<settings::ToggleSetting>(&entry.control);
      return entry.path == wanted || (toggle != nullptr && toggle->valuePath == wanted);
    });
    return it == registry.end() ? nullptr : &*it;
  }

  SettingName
  settingName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path) {
    if (const auto* entry = findEntry(registry, owner, path)) {
      return {.text = entry->title, .entry = entry, .known = true};
    }
    if (auto shortcut = shortcutName(owner, path)) {
      return {.text = std::move(*shortcut), .known = true};
    }
    for (const NamedSetting& named : kNamedSettings) {
      if ((named.owner.empty() || named.owner == owner) && named.path == path) {
        return {.text = i18n::tr(named.key), .known = true};
      }
    }
    return {.text = readableName(owner, path)};
  }

  std::string
  listedName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path) {
    SettingName name = settingName(registry, owner, path);
    if (name.entry == nullptr) {
      return name.text;
    }
    const auto page = i18n::tr(settings::settingsPageLabelKey(settings::settingsPageForEntry(*name.entry)));
    return i18n::tr("settings.setup.names.on-page", "page", page, "name", name.text);
  }

  std::vector<ChangeRow>
  changeRows(Part part, const Plan& plan, const std::vector<settings::SettingEntry>& registry) {
    std::vector<ChangeRow> rows;
    for (const Change& change : plan.changes) {
      if (change.part != part) {
        continue;
      }
      SettingName name = settingName(registry, change.owner, change.path);
      const bool file = change.owner == "files";
      rows.push_back({
          .name = std::move(name.text),
          .old = file ? fileText(change.old, false) : valueText(name.entry, change.old),
          .now = file ? fileText(change.now, true) : valueText(name.entry, change.now),
          .known = name.known,
      });
    }
    std::ranges::stable_partition(rows, &ChangeRow::known);
    return rows;
  }

  bool isPlugin(const Command& command) {
    return command.owner == "shell"
        && (command.path == "plugins.enabled" || command.path.starts_with("plugins.source")
            || command.path.starts_with("plugin_settings."));
  }

  std::string commandTitle(const Command& command, const std::vector<settings::SettingEntry>& registry) {
    // The segment of the path after `prefix`.
    const auto under = [&command](std::string_view prefix) {
      const std::string_view rest = std::string_view(command.path).substr(prefix.size());
      return std::string(rest.substr(0, rest.find('.')));
    };
    if (command.owner == "shell" && command.path.starts_with("plugin_settings.")) {
      return shownName(under("plugin_settings."));
    }
    if (isPlugin(command)) {
      return i18n::tr("settings.setup.commands.enabled-plugins");
    }
    // A hook's row in Settings is named for the field; a command is named for when it runs.
    if (command.owner == "shell" && command.path == "hooks.started") {
      return i18n::tr("settings.setup.commands.session-start");
    }
    if (command.owner == "shell" && command.path == "hooks.session_locked") {
      return i18n::tr("settings.setup.commands.screen-lock");
    }
    return settingName(registry, command.owner, command.path).text;
  }

  std::string partName(Part part) { return i18n::tr("settings.setup.parts." + std::string(partId(part))); }

  std::string_view partGlyph(Part part) {
    switch (part) {
    case Part::Look:
      return "palette";
    case Part::Desktop:
      return "layout-dashboard";
    case Part::Input:
      return "keyboard";
    case Part::App:
      return "adjustments";
    case Part::Machine:
      return "device-laptop";
    case Part::System:
      return "world";
    case Part::Command:
      return "terminal-2";
    }
    return {};
  }

  std::string exportValue(Part part, const ExportPreview& preview) {
    if (part == Part::Command) {
      const auto plugins = static_cast<std::size_t>(std::ranges::count_if(preview.commands, &isPlugin));
      const std::size_t commands = preview.commands.size() - plugins;
      std::vector<std::string> words;
      if (commands > 0) {
        words.push_back(countText("settings.setup.export.commands", commands));
      }
      if (plugins > 0) {
        words.push_back(countText("settings.setup.export.plugins", plugins));
      }
      return words.empty() ? i18n::tr("settings.setup.export.nothing") : listed(words);
    }

    const auto found = preview.parts.find(part);
    if (found == preview.parts.end() || (found->second.settings == 0 && found->second.files == 0)) {
      return i18n::tr("settings.setup.export.nothing");
    }
    const ExportPart& held = found->second;
    std::vector<std::string> words;
    switch (part) {
    case Part::Look:
      words.push_back(i18n::tr("settings.setup.export.theme"));
      if (preview.images > 0) {
        words.push_back(countText("settings.setup.export.wallpapers", preview.images));
      }
      break;
    case Part::Desktop: {
      if (anyUnder(held.paths, "bar.")) {
        words.push_back(i18n::tr("settings.setup.export.bar"));
      }
      if (anyUnder(held.paths, "dock.")) {
        words.push_back(i18n::tr("settings.setup.export.dock"));
      }
      if (const auto widgets = keysUnder(held.paths, "shell", "desktop_widgets.widget."); widgets > 0) {
        words.push_back(countText("settings.setup.export.widgets", widgets));
      }
      break;
    }
    case Part::Input:
      if (const auto shortcuts = keysUnder(held.paths, "compositor", "keybinds."); shortcuts > 0) {
        words.push_back(countText("settings.setup.export.shortcuts", shortcuts));
      }
      break;
    case Part::App: {
      std::set<std::string_view> apps;
      for (const Path& path : held.paths) {
        if (path.owner.starts_with("app.")) {
          apps.insert(path.owner);
        }
      }
      if (!apps.empty()) {
        words.push_back(countText("settings.setup.export.apps", apps.size()));
      }
      break;
    }
    case Part::Machine: {
      std::set<std::string_view> screens;
      for (const Path& path : held.paths) {
        if (path.owner == "compositor" && path.path.starts_with("output.")) {
          const std::string_view rest = std::string_view(path.path).substr(7);
          screens.insert(rest.substr(0, rest.find('.')));
        }
      }
      if (!screens.empty()) {
        words.push_back(countText("settings.setup.export.displays", screens.size()));
      }
      break;
    }
    case Part::System:
    case Part::Command:
      break;
    }
    if (!words.empty()) {
      return listed(words);
    }
    return countText("settings.setup.export.settings", held.settings + held.files);
  }

  std::string reasonText(std::string_view reason) {
    constexpr std::array<std::string_view, 16> kReasons{
        "private",       "command", "unknown",    "secret",  "home",        "too-large", "too-many", "needs-part",
        "name-too-long", "link",    "special",    "unreadable", "details",  "merge-marks", "no-screen", "later"
    };
    if (!std::ranges::contains(kReasons, reason)) {
      return printable(reason);
    }
    return i18n::tr("settings.setup.reasons." + std::string(reason));
  }

  std::string errorText(const Error& error) {
    return printable(error.hint.empty() ? error.message : error.message + " " + error.hint);
  }

  std::string stoppedText(const Error& error) {
    // The helper says what it left behind, and its hint is a terminal command; without an answer nobody knows.
    return error.code == "unfinished" ? error.message : i18n::tr("settings.setup.alerts.stopped-body");
  }

  std::string dayText(std::int64_t seconds) { return formatLocalUnixTime(seconds, "%-d %b %Y"); }

} // namespace setup
