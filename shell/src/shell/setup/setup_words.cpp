#include "scripting/plugins_config.h"
#include "shell/setup/setup_words.h"

#include "config/color_spec.h"
#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "shell/desktop/desktop_widget_settings_registry.h"
#include "shell/lockscreen/lockscreen_login_box.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_language.h"
#include "shell/settings/settings_content_shortcuts.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/update_problem.h"
#include "time/time_format.h"
#include "ui/files/file_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <ranges>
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

    // A path below home as "~/…".
    std::string belowHome(const std::string& text) {
      const char* home = std::getenv("HOME");
      if (home == nullptr || *home == '\0') {
        return text;
      }
      const std::string_view root(home);
      const bool below = text.starts_with(root) && (text.size() == root.size() || text[root.size()] == '/');
      return below ? "~" + text.substr(root.size()) : text;
    }

    std::string listText(const Json& value, const std::vector<settings::SelectOption>& options) {
      std::string out;
      for (const Json& item : value) {
        const std::string raw = scalarText(item);
        const std::string* label = optionLabelFor(options, raw);
        out += (out.empty() ? "" : ", ") + (label != nullptr ? *label : printable(belowHome(raw)));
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
      return {.text = raw.contains('/') && isPicture(path) ? pictureText(path) : shownName(belowHome(raw)), .dot = {}};
    }

    // The settings people know that have no row in Settings, by owner and path; no owner: any of them.
    struct NamedSetting {
      std::string_view owner;
      std::string_view path;
      const char* key;
    };
    constexpr std::array<NamedSetting, 18> kNamedSettings{{
        {"system", "language", "settings.setup.names.language"},
        {"system", "timezone", "settings.setup.names.timezone"},
        {"apps", "repo", "settings.setup.apps.repo"},
        {"apps", "tools", "settings.setup.apps.tools"},
        {"apps", "aur", "settings.setup.apps.aur"},
        {"apps", "flatpak", "settings.setup.apps.flatpak"},
        {"shell", "lockscreen_widgets.widget_order", "settings.setup.names.lock-order"},
        {"shell", "lockscreen_widgets.grid.visible", "settings.setup.names.lock-grid-shown"},
        {"shell", "lockscreen_widgets.grid.cell_size", "settings.setup.names.lock-grid-cell"},
        {"shell", "lockscreen_widgets.grid.major_interval", "settings.setup.names.lock-grid-major"},
        {"shell", "lockscreen_widgets.schema_version", "settings.setup.names.lock-format"},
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

    // The id and the key of the shell's `lockscreen_widgets.widget.<id>.<key>`; both empty for any other setting.
    std::pair<std::string_view, std::string_view> lockWidgetPath(std::string_view owner, std::string_view path) {
      constexpr std::string_view kPrefix = "lockscreen_widgets.widget.";
      if (owner != "shell" || !path.starts_with(kPrefix)) {
        return {};
      }
      const std::string_view rest = path.substr(kPrefix.size());
      const std::size_t dot = rest.find('.');
      return dot == std::string_view::npos ? std::pair<std::string_view, std::string_view>{}
                                           : std::pair{rest.substr(0, dot), rest.substr(dot + 1)};
    }

    std::string displayName(std::string_view connector) {
      const bool builtIn =
          connector.starts_with("eDP") || connector.starts_with("LVDS") || connector.starts_with("DSI");
      return builtIn ? i18n::tr("settings.displays.built-in") : shownName(connector);
    }

    // "Login Box on DP-1" for a sign-in box, else what kind of widget it is, when that is known.
    std::string lockWidgetLabel(std::string_view id, std::string_view type) {
      if (lockscreen_login_box::isLoginBoxWidgetId(id)) {
        return i18n::tr(
            "settings.setup.names.lock-widget-on", "widget",
            desktop_settings::desktopWidgetTypeLabel(lockscreen_login_box::kWidgetType), "display",
            displayName(id.substr(lockscreen_login_box::kWidgetIdPrefix.size()))
        );
      }
      return type.empty() ? i18n::tr("settings.setup.names.lock-widget-any")
                          : desktop_settings::desktopWidgetTypeLabel(type);
    }

    std::string lockWidgetSetting(std::string_view widget, std::string_view key) {
      constexpr std::array<std::string_view, 13> kKeys{
          "box_height", "box_width",       "cx",   "cy",     "enabled", "flip_x", "flip_y", "id",
          "output",     "placement_height", "placement_width", "rotation", "type",
      };
      std::string property;
      if (std::ranges::contains(kKeys, key)) {
        std::string name(key);
        std::ranges::replace(name, '_', '-');
        property = i18n::tr("settings.setup.names.lock." + name);
      } else {
        // A widget's own option: "show seconds".
        property = shownName(key.starts_with("settings.") ? key.substr(9) : key);
        std::ranges::replace_if(property, [](char c) { return c == '.' || c == '_'; }, ' ');
      }
      return i18n::tr("settings.setup.names.lock-widget", "widget", widget, "property", property);
    }

    // What each lock screen widget among these changes is told by; two of one kind are numbered.
    std::map<std::string_view, std::string>
    lockWidgetLabels(const Plan& plan, std::span<const DesktopWidgetState> placed) {
      std::map<std::string_view, std::string_view> types;
      for (const DesktopWidgetState& widget : placed) {
        types[widget.id] = widget.type;
      }
      std::vector<std::string_view> ids;
      for (const Change& change : plan.changes) {
        const auto [id, key] = lockWidgetPath(change.owner, change.path);
        if (id.empty()) {
          continue;
        }
        if (key == "type" && change.now.is_string()) {
          types[id] = change.now.get_ref<const std::string&>();
        }
        if (!std::ranges::contains(ids, id)) {
          ids.push_back(id);
        }
      }
      std::map<std::string_view, std::string> labels;
      std::map<std::string, std::size_t> uses;
      for (const std::string_view id : ids) {
        ++uses[labels.emplace(id, lockWidgetLabel(id, types[id])).first->second];
      }
      std::map<std::string, std::size_t> numbered;
      for (const std::string_view id : ids) {
        std::string& label = labels.at(id);
        if (uses.at(label) > 1) {
          const std::size_t number = ++numbered[label];
          label = i18n::tr(
              "settings.setup.names.lock-widget-numbered", "widget", label, "number", std::to_string(number)
          );
        }
      }
      return labels;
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

    // "System bar, dock, 6 widgets": the words that apply, the first one capitalized.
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

    // Where a setting's row is: its page, or for the bar and the dock, which share theirs, their own name.
    std::string placeName(const settings::SettingEntry& entry) {
      if (entry.section == settings::SettingsSection::Bar || entry.section == settings::SettingsSection::Dock) {
        return i18n::tr(settings::settingsSectionLabelKey(entry.section));
      }
      return i18n::tr(settings::settingsPageLabelKey(settings::settingsPageForEntry(entry)));
    }

    // Titles that say nothing without the place they are in.
    bool saysNothingAlone(std::string_view title) {
      constexpr std::array<std::string_view, 6> kKeys{
          "settings.schema.shell.screenshot-directory.label", "settings.schema.shared.position.label",
          "settings.schema.shared.enabled.label",             "settings.schema.bar.thickness.label",
          "settings.schema.panels.launcher-layout.label",     "settings.schema.andromeda.animation-duration-ms.label",
      };
      return std::ranges::any_of(kKeys, [title](std::string_view key) { return i18n::tr(key) == title; });
    }

    // The compositor's scheme and scales have no row of their own: they read as the shell's rows do.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kShellRowFor{{
        {"appearance.scheme", "theme.mode"},
        {"appearance.ui_scale", "accessibility.ui_scale"},
        {"appearance.corner_scale", "shell.corner_radius_scale"},
    }};

    // "~/.config/nvim" for an export's "files/home/.config/nvim"; empty for anything else.
    std::string ownPath(std::string_view owner, std::string_view path) {
      constexpr std::string_view kBelowHome = "files/home/";
      if (owner != "files" || !path.starts_with(kBelowHome)) {
        return {};
      }
      return "~/" + printable(path.substr(kBelowHome.size()));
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
    if (auto file = ownPath(owner, path); !file.empty()) {
      return {.text = std::move(file), .known = true};
    }
    if (const auto [id, key] = lockWidgetPath(owner, path); !id.empty()) {
      return {.text = lockWidgetSetting(lockWidgetLabel(id, {}), key), .known = true};
    }
    for (const NamedSetting& named : kNamedSettings) {
      if ((named.owner.empty() || named.owner == owner) && named.path == path) {
        return {.text = i18n::tr(named.key), .known = true};
      }
    }
    // An app's name is its path.
    if (owner == "apps") {
      return {.text = shownName(path), .known = true};
    }
    return {.text = readableName(owner, path)};
  }

  std::string
  listedName(const std::vector<settings::SettingEntry>& registry, std::string_view owner, std::string_view path) {
    SettingName name = settingName(registry, owner, path);
    if (name.entry == nullptr) {
      return name.text;
    }
    return i18n::tr("settings.setup.names.on-page", "page", placeName(*name.entry), "name", name.text);
  }

  std::vector<ChangeRow> changeRows(
      Part part, const Plan& plan, const std::vector<settings::SettingEntry>& registry,
      std::span<const CompositorAction> actions, std::span<const DesktopWidgetState> lockWidgets
  ) {
    const auto widgets = lockWidgetLabels(plan, lockWidgets);
    std::vector<std::pair<const Change*, SettingName>> named;
    std::map<std::string, std::size_t> uses;
    for (const Change& change : plan.changes) {
      if (change.part == part) {
        SettingName name = settingName(registry, change.owner, change.path);
        if (const auto [id, key] = lockWidgetPath(change.owner, change.path); !id.empty()) {
          name.text = lockWidgetSetting(widgets.at(id), key);
        }
        ++uses[name.text];
        named.emplace_back(&change, std::move(name));
      }
    }
    std::vector<ChangeRow> rows;
    for (auto& [change, name] : named) {
      const auto* shellRow = std::ranges::find(kShellRowFor, change->path, &decltype(kShellRowFor)::value_type::first);
      const settings::SettingEntry* options = change->owner == "compositor" && shellRow != kShellRowFor.end()
          ? findEntry(registry, "shell", shellRow->second)
          : name.entry;
      const bool file = change->owner == "files";
      const bool shortcut = change->owner == "compositor" && change->path.starts_with("keybinds.");
      const auto [widget, key] = lockWidgetPath(change->owner, change->path);
      const bool order = change->owner == "shell" && change->path == "lockscreen_widgets.widget_order";
      const auto shown = [&](const Json& value, bool now) {
        if (file) {
          return fileText(value, now);
        }
        if ((order || !widget.empty()) && value.is_null()) {
          return ValueText{.text = i18n::tr("settings.setup.values.none"), .dot = {}};
        }
        if (key == "type" && value.is_string()) {
          return ValueText{.text = desktop_settings::desktopWidgetTypeLabel(value.get<std::string>()), .dot = {}};
        }
        if (key == "output" && value.is_string()) {
          return ValueText{.text = displayName(value.get<std::string>()), .dot = {}};
        }
        if (change->owner == "system" && change->path == "language" && value.is_string()) {
          return ValueText{.text = settings::localeName(value.get<std::string>()), .dot = {}};
        }
        if (order && value.is_array()) {
          return ValueText{.text = countText("settings.setup.export.widgets", value.size()), .dot = {}};
        }
        if (shortcut && value.is_string()) {
          if (auto title = settings::shortcutActionTitle(value.get<std::string>(), actions)) {
            return ValueText{.text = shownName(*title), .dot = {}};
          }
        }
        return valueText(options, value);
      };
      const bool vague = name.entry != nullptr && (uses[name.text] > 1 || saysNothingAlone(name.text));
      rows.push_back({
          .name = vague ? listedName(registry, change->owner, change->path) : std::move(name.text),
          .old = shown(change->old, false),
          .now = shown(change->now, true),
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

  std::string commandShown(const Command& command) {
    if (command.owner == "shell" && command.path == "plugins.auto_update") {
      for (const auto& mode : kPluginAutoUpdateModes) {
        if (command.text == mode.key) {
          return i18n::tr(mode.labelKey);
        }
      }
    }
    if (command.owner == "shell" && command.path.starts_with("hooks.")) {
      const Json list = Json::parse(command.text, nullptr, false);
      if (list.is_array() && !list.empty()
          && std::ranges::all_of(list, [](const Json& item) { return item.is_string(); })) {
        std::string out;
        for (const Json& item : list) {
          out += (out.empty() ? "" : "\n") + commandText(item.get<std::string>());
        }
        return out;
      }
    }
    constexpr std::string_view kSpawn = "spawn:";
    std::string_view text = command.text;
    if (command.owner == "compositor" && text.starts_with(kSpawn)) {
      text.remove_prefix(kSpawn.size());
    }
    return commandText(text);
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
    case Part::Files:
      return "folder";
    case Part::Machine:
      return "device-laptop";
    case Part::Apps:
      return "apps";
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
      return i18n::tr(
          part == Part::Apps || part == Part::System ? "settings.setup.values.none" : "settings.setup.export.nothing"
      );
    }
    const ExportPart& held = found->second;
    std::vector<std::string> words;
    switch (part) {
    case Part::Apps:
      words.push_back(countText("settings.setup.export.apps", held.settings));
      break;
    case Part::System: {
      std::size_t others = 0;
      for (const Path& path : held.paths) {
        if (path.owner == "system" && path.path == "language") {
          words.push_back(i18n::tr("settings.setup.export.language"));
        } else if (path.owner == "system" && path.path == "timezone") {
          words.push_back(i18n::tr("settings.setup.export.timezone"));
        } else {
          ++others;
        }
      }
      if (others > 0) {
        words.push_back(countText("settings.setup.export.settings", others));
      }
      break;
    }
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
    // Your own files have their own row, from the list of what you added.
    case Part::Files:
    case Part::Command:
      break;
    }
    if (!words.empty()) {
      return listed(words);
    }
    return countText("settings.setup.export.settings", held.settings + held.files);
  }

  std::string reasonText(std::string_view reason) {
    constexpr std::array<std::string_view, 18> kReasons{
        "private",       "command", "unknown",    "secret",  "home",        "too-large", "too-many", "needs-part",
        "name-too-long", "link",    "special",    "unreadable", "details",  "merge-marks", "no-screen", "later",
        "missing",       "derived"
    };
    if (!std::ranges::contains(kReasons, reason)) {
      return printable(reason);
    }
    return i18n::tr("settings.setup.reasons." + std::string(reason));
  }

  std::string errorText(const Error& error) {
    // A sentence of the hint that is a command for a terminal has no place in a window.
    std::string out = error.message;
    std::string_view hint = error.hint;
    while (!hint.empty()) {
      const std::size_t end = hint.find(". ");
      const std::string_view sentence = hint.substr(0, end == std::string_view::npos ? hint.size() : end + 1);
      if (!sentence.contains("andromeda-setup") && !sentence.contains("--")) {
        out += " " + std::string(sentence);
      }
      hint.remove_prefix(std::min(hint.size(), sentence.size() + 1));
    }
    return printable(out);
  }

  std::string stoppedText(const Error& error) {
    // The helper says what it left behind, and its hint is a terminal command; without an answer nobody knows.
    return error.code == "unfinished" ? error.message : i18n::tr("settings.setup.alerts.stopped-body");
  }

  std::string dayText(std::int64_t seconds) { return formatLocalUnixTime(seconds, "%-d %b %Y"); }

  std::string ownSummary(const OwnList& list) {
    if (list.entries.empty()) {
      return i18n::tr("settings.setup.own.none");
    }
    std::size_t files = 0;
    for (const OwnEntry& entry : list.entries) {
      files += entry.files;
    }
    return countText("settings.setup.own.files", files) + ", " + formatFileSize(list.bytes);
  }

  std::string ownEntryDetail(const OwnEntry& entry) {
    if (entry.missing) {
      return i18n::tr("settings.setup.own.missing");
    }
    const std::string size = formatFileSize(entry.bytes);
    return entry.folder ? countText("settings.setup.own.files", entry.files) + ", " + size : size;
  }

  std::string ownOverLimit(const OwnList& list) {
    if (list.bytes <= list.limit) {
      return {};
    }
    std::vector<const OwnEntry*> largest;
    for (const OwnEntry& entry : list.entries) {
      largest.push_back(&entry);
    }
    std::ranges::stable_sort(largest, std::ranges::greater{}, &OwnEntry::bytes);
    std::string names;
    std::uint64_t left = list.bytes;
    for (const OwnEntry* entry : largest) {
      if (left <= list.limit) {
        break;
      }
      names += (names.empty() ? "" : ", ") + printable(entry->path);
      left -= std::min(left, entry->bytes);
    }
    return i18n::tr("settings.setup.own.over-limit", "limit", formatFileSize(list.limit), "names", names);
  }

  std::string ownBroughtSummary(const std::vector<Command>& commands) {
    std::size_t folders = 0;
    std::size_t files = 0;
    for (const Command& command : commands) {
      if (command.own.has_value()) {
        ++(command.own->folder ? folders : files);
      }
    }
    std::string out = folders > 0 ? countText("settings.setup.own.folders", folders) : std::string{};
    if (files > 0) {
      out += (out.empty() ? "" : ", ") + countText("settings.setup.own.files", files);
    }
    return out;
  }

  std::string ownBroughtDetail(const OwnBrings& brings) {
    const auto replaced = static_cast<std::size_t>(std::ranges::count_if(brings.files, &OwnFile::replaced));
    if (!brings.folder) {
      return i18n::tr(replaced > 0 ? "settings.setup.own.replaces-yours" : "settings.setup.own.new-file");
    }
    if (replaced == 0) {
      return countText("settings.setup.own.new-files", brings.files.size());
    }
    // A folder with one file needs no second count.
    return countText("settings.setup.own.files", brings.files.size()) + ", "
        + (brings.files.size() == 1 ? i18n::tr("settings.setup.own.replaces-it")
                                    : countText("settings.setup.own.replace", replaced));
  }

  std::string ownFileLine(const OwnFile& file, std::string_view entry) {
    std::string_view name = file.path;
    if (name.size() > entry.size() && name.starts_with(entry) && name[entry.size()] == '/') {
      name.remove_prefix(entry.size() + 1);
    }
    return i18n::tr(
        file.replaced ? "settings.setup.own.line-replaced" : "settings.setup.own.line-new", "name", printable(name),
        "size", formatFileSize(file.bytes)
    );
  }

  Stays ownStays(const std::vector<LeftOut>& leftOut) {
    std::vector<std::pair<std::string, const LeftOut*>> staying;
    for (const LeftOut& left : leftOut) {
      if (auto path = ownPath(left.owner, left.path); !path.empty()) {
        staying.emplace_back(std::move(path), &left);
      }
    }
    const bool secrets = std::ranges::all_of(staying, [](const auto& item) { return item.second->reason == "secret"; });
    Stays out;
    for (auto& [path, left] : staying) {
      out.lines.push_back(secrets ? std::move(path) : path + ": " + reasonText(left->reason));
    }
    if (!out.lines.empty()) {
      out.text = countText(secrets ? "settings.setup.own.stays-secret" : "settings.setup.own.stays", out.lines.size());
    }
    return out;
  }

  std::string previousTitle(const Entry& entry) {
    if (entry.restored.has_value()) {
      return i18n::tr("settings.setup.page.before-restore", "date", dayText(*entry.restored));
    }
    return i18n::tr("settings.setup.page.before", "name", shownName(entry.name));
  }

  std::string keepTitle(const Entry& entry) {
    return i18n::tr(entry.restored.has_value() ? "settings.setup.keep.restored-title" : "settings.setup.keep.title");
  }

  std::string namesText(const std::vector<std::string>& names) {
    constexpr std::size_t kShown = 10;
    std::vector<std::string> quoted;
    for (const std::string& name : names | std::views::take(kShown)) {
      quoted.push_back("“" + shownName(name) + "”");
    }
    if (names.size() > kShown) {
      quoted.push_back(i18n::trp("settings.setup.steps.more", static_cast<long>(names.size() - kShown)));
    }
    std::string out;
    for (std::size_t i = 0; i < quoted.size(); ++i) {
      if (i == 0) {
        out = quoted[i];
      } else if (i + 1 == quoted.size()) {
        out = i18n::tr("settings.setup.keep.and", "list", out, "last", quoted[i]);
      } else {
        out += ", " + quoted[i];
      }
    }
    return out;
  }

  StepsText stepsText(const StepsModel& model, bool pacman) {
    const std::vector<Step>& steps = model.list().steps;
    const Step* current = model.current();
    const auto value = [](const Step& step) {
      return step.id == StepId::Language ? settings::localeName(step.now) : shownName(step.now);
    };
    const auto appsOf = [](const Step& step) { return static_cast<long>(step.names.size()); };
    if (model.state() == RunnerState::Idle) {
      const bool skipped = std::ranges::contains(steps, StepPhase::Skipped, &Step::phase);
      return {
          .title = i18n::tr("settings.setup.steps.finished"),
          .body = i18n::tr(skipped ? "settings.setup.steps.finished-skipped" : "settings.setup.steps.finished-body"),
      };
    }
    if (current == nullptr) {
      return {};
    }
    switch (model.state()) {
    case RunnerState::Idle:
      break;
    case RunnerState::Offered: {
      long apps = 0;
      std::vector<std::string> lines;
      for (const Step& step : steps) {
        if (!step.open()) {
          continue;
        }
        if (step.id == StepId::Packages || step.id == StepId::Flatpak) {
          apps += appsOf(step);
        } else if (step.id == StepId::Language) {
          lines.push_back(i18n::tr("settings.setup.steps.language", "name", value(step)));
        } else if (step.id == StepId::Timezone) {
          lines.push_back(i18n::tr("settings.setup.steps.timezone", "name", value(step)));
        }
      }
      std::string body;
      for (const std::string& line : lines) {
        body += (body.empty() ? "" : " · ") + line;
      }
      return {
          .title = apps > 0 ? i18n::trp("settings.setup.steps.not-installed", apps)
                            : i18n::tr("settings.setup.steps.unfinished"),
          .body = std::move(body),
      };
    }
    case RunnerState::Marking:
    case RunnerState::Working:
    case RunnerState::Recording:
      if (current->id == StepId::Language) {
        return {.title = i18n::tr("settings.setup.steps.setting-language"), .body = value(*current)};
      }
      if (current->id == StepId::Timezone) {
        return {.title = i18n::tr("settings.setup.steps.setting-timezone"), .body = value(*current)};
      }
      if (current->id == StepId::ByHand) {
        return {};
      }
      return {.title = i18n::trp("settings.setup.steps.installing", appsOf(*current)), .body = {}};
    case RunnerState::Asking:
      return {.title = i18n::tr("settings.setup.steps.asks"), .body = {}};
    case RunnerState::Failed: {
      const char* title = current->id == StepId::Language ? "settings.setup.steps.language-failed"
          : current->id == StepId::Timezone               ? "settings.setup.steps.timezone-failed"
                                                          : "settings.setup.steps.apps-failed";
      if (const auto& error = model.helperError()) {
        return {.title = i18n::tr(title), .body = errorText(*error)};
      }
      const auto problem = [](settings::UpdateProblem known) {
        const settings::UpdateProblemText text = settings::updateProblemText(known);
        return i18n::tr(text.title) + ". " + i18n::tr(text.body);
      };
      std::string body;
      switch (stepProblem(current->message)) {
      case StepProblem::NoInternet:
        body = problem(settings::UpdateProblem::NoInternet);
        break;
      case StepProblem::Server:
        body = problem(settings::UpdateProblem::ServerUnreachable);
        break;
      case StepProblem::DiskFull:
        body = problem(settings::UpdateProblem::DiskFull);
        break;
      case StepProblem::Busy:
        body = problem(settings::UpdateProblem::Busy);
        break;
      case StepProblem::SignIn:
        body = problem(settings::UpdateProblem::SignInCancelled);
        break;
      case StepProblem::Signature:
        body = problem(settings::UpdateProblem::BadSignature);
        break;
      case StepProblem::Service:
        body = current->id == StepId::Packages ? problem(settings::UpdateProblem::ServiceUnavailable)
                                               : i18n::tr("settings.setup.steps.no-service");
        break;
      case StepProblem::News:
        body = i18n::tr("settings.setup.steps.news");
        break;
      case StepProblem::NotFound: {
        std::vector<std::string> names;
        std::string_view rest = std::string_view(current->message).substr(kNotFoundMessage.size());
        while (!rest.empty()) {
          const std::size_t comma = rest.find(", ");
          names.emplace_back(rest.substr(0, comma));
          rest.remove_prefix(comma == std::string_view::npos ? rest.size() : comma + 2);
        }
        return {
            .title = i18n::tr("settings.setup.steps.some-failed"),
            .body = i18n::tr("settings.setup.steps.not-found", "names", namesText(names)),
        };
      }
      case StepProblem::Stopped:
        body = i18n::tr("settings.setup.steps.stopped");
        break;
      case StepProblem::NotAvailable:
        body = i18n::tr(
            current->id == StepId::Language      ? "settings.setup.steps.no-language"
                : current->id == StepId::Flatpak ? "settings.setup.steps.no-flatpak"
                                                 : "settings.setup.steps.no-install"
        );
        break;
      case StepProblem::Other:
        body = i18n::tr("settings.setup.steps.failed");
        break;
      }
      return {.title = i18n::tr(title), .body = std::move(body)};
    }
    case RunnerState::ByHand: {
      const bool ready = std::ranges::all_of(steps, [](const Step& step) {
        return step.id == StepId::ByHand || step.phase == StepPhase::Done;
      });
      const char* key = pacman ? (ready ? "settings.setup.steps.by-hand-aur-ready" : "settings.setup.steps.by-hand-aur")
                               : (ready ? "settings.setup.steps.by-hand-ready" : "settings.setup.steps.by-hand");
      return {
          .title = i18n::trp("settings.setup.steps.need-you", appsOf(*current)),
          .body = i18n::trp(key, appsOf(*current), "names", namesText(current->names)),
      };
    }
    }
    return {};
  }

  std::string keepText(const Entry& entry, long seconds) {
    const bool restore = entry.restored.has_value();
    const std::string name = restore ? dayText(*entry.restored) : shownName(entry.name);
    const std::string_view key = restore ? "date" : "name";
    if (!entry.deadline.has_value()) {
      return i18n::tr(restore ? "settings.setup.keep.restored" : "settings.setup.keep.untimed", key, name);
    }
    std::vector<std::string> reasons;
    for (const std::string_view reason : {"display", "scale", "input", "machine"}) {
      if (std::ranges::contains(entry.because, reason)) {
        reasons.push_back(i18n::tr("settings.setup.keep.because." + std::string(reason)));
      }
    }
    std::string what;
    for (std::size_t i = 0; i < reasons.size(); ++i) {
      if (i > 0 && i + 1 == reasons.size()) {
        what = i18n::tr("settings.setup.keep.and", "list", what, "last", reasons[i]);
      } else {
        what += (i > 0 ? ", " : "") + reasons[i];
      }
    }
    return i18n::trp(
        restore ? "settings.setup.keep.restored-timed" : "settings.setup.keep.timed", seconds, key, name, "what", what
    );
  }

} // namespace setup
