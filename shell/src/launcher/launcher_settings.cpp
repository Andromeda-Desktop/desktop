#include "launcher/launcher_settings.h"

#include "config/config_types.h"
#include "launcher/launcher_settings_schema.h"
#include "util/plugin_id.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using namespace andromeda::config::schema;

namespace {

  constexpr std::array kBuiltinProviders = {std::string_view("calculator"), std::string_view("emoji"),
                                            std::string_view("panels"),     std::string_view("session"),
                                            std::string_view("store"),      std::string_view("wallpaper"),
                                            std::string_view("windows")};

  constexpr Range<std::int64_t> kWidthRange{560, 1100, 10};

  constexpr EnumOption<LauncherLayout> kLayouts[] = {
      {LauncherLayout::Full, "full", "settings.options.shell.launcher-layout.full"},
      {LauncherLayout::Simple, "simple", "settings.options.shell.launcher-layout.simple"},
      {LauncherLayout::Start, "start", "settings.options.shell.launcher-layout.start"},
  };

  constexpr EnumOption<LauncherDefaultView> kDefaultViews[] = {
      {LauncherDefaultView::Recent, "recent", "settings.options.shell.launcher-default-view.recent"},
      {LauncherDefaultView::Pinned, "pinned", "settings.options.shell.launcher-default-view.pinned"},
      {LauncherDefaultView::All, "all", "settings.options.shell.launcher-default-view.all"},
      {LauncherDefaultView::Categories, "categories", "settings.options.shell.launcher-default-view.categories"},
  };

  constexpr EnumOption<EmojiSkinTone> kEmojiSkinTones[] = {
      {EmojiSkinTone::None, "none", "settings.options.emoji-tone.none"},
      {EmojiSkinTone::Light, "light", "settings.options.emoji-tone.light"},
      {EmojiSkinTone::MediumLight, "medium_light", "settings.options.emoji-tone.medium-light"},
      {EmojiSkinTone::Medium, "medium", "settings.options.emoji-tone.medium"},
      {EmojiSkinTone::MediumDark, "medium_dark", "settings.options.emoji-tone.medium-dark"},
      {EmojiSkinTone::Dark, "dark", "settings.options.emoji-tone.dark"},
  };

  // Optional strings stored trimmed-or-nullopt, always emitted (value_or("")).
  Field<DmenuEntryConfig>
  dmenuOptionalString(std::optional<std::string> DmenuEntryConfig::* member, std::string_view key) {
    return custom<DmenuEntryConfig>(
        key,
        [member, key](const toml::table& tbl, DmenuEntryConfig& out, std::string_view parentPath, Diagnostics& diag) {
          if (auto v = tbl[key].value<std::string>()) {
            const std::string trimmed = StringUtils::trim(*v);
            out.*member = trimmed.empty() ? std::optional<std::string>{} : std::optional<std::string>{trimmed};
          } else {
            warnWrongType(tbl, key, parentPath, diag, "a string");
          }
        },
        [member, key](toml::table& tbl, const DmenuEntryConfig& in) {
          tbl.insert_or_assign(key, (in.*member).value_or(""));
        }
    );
  }

  const Schema<DmenuEntryConfig>& dmenuEntrySchema() {
    static const Schema<DmenuEntryConfig> s = {
        field(&DmenuEntryConfig::command, "command"),
        dmenuOptionalString(&DmenuEntryConfig::exec, "exec"),
        dmenuOptionalString(&DmenuEntryConfig::prefix, "prefix"),
        dmenuOptionalString(&DmenuEntryConfig::label, "label"),
        dmenuOptionalString(&DmenuEntryConfig::glyph, "glyph"),
        field(&DmenuEntryConfig::global, "global"),
        field(&DmenuEntryConfig::freeform, "freeform"),
    };
    return s;
  }

  const Schema<LauncherSettings::DmenuConfig>& dmenuSchema() {
    static const Schema<LauncherSettings::DmenuConfig> s = {
        namedMap<LauncherSettings::DmenuConfig, DmenuEntryConfig>(
            &LauncherSettings::DmenuConfig::entries, "entry", dmenuEntrySchema(),
            [](DmenuEntryConfig& e, std::string_view name) { e.id = std::string(name); },
            [](const DmenuEntryConfig& e) { return e.id; }
        ),
    };
    return s;
  }

  const Schema<LauncherProviderConfig>& providerSchema() {
    static const Schema<LauncherProviderConfig> s = {
        field(&LauncherProviderConfig::prefix, "prefix"),
        optionalBoolField(&LauncherProviderConfig::global, "global"),
    };
    return s;
  }

  std::unordered_set<std::string> enabledPlugins(const toml::table& root) {
    std::unordered_set<std::string> enabled;
    if (const auto* plugins = root["plugins"].as_table()) {
      if (const auto* ids = (*plugins)["enabled"].as_array()) {
        for (const auto& node : *ids) {
          if (const auto* id = node.as_string()) {
            enabled.insert(StringUtils::toLower(id->get()));
          }
        }
      }
    }
    return enabled;
  }

  // Provider tables are keyed by provider id, which the schema can't enumerate. Why the settings of the provider `name`
  // (in lower case) don't apply: it is the fixed Applications provider, names nothing real, or its plugin is disabled.
  std::optional<std::string>
  providerProblem(std::string_view name, const std::unordered_set<std::string>& enabledPluginIds) {
    if (name == "applications") {
      return "custom settings are not allowed (Applications is always global)";
    }
    if (std::ranges::contains(kBuiltinProviders, name)) {
      return std::nullopt;
    }
    const std::size_t colon = name.find(':');
    if (colon == std::string_view::npos
        || !scripting::isValidPluginId(name.substr(0, colon))
        || !scripting::isValidPluginIdSegment(name.substr(colon + 1))) {
      return "provider is nonexistent";
    }
    const std::string plugin(name.substr(0, colon));
    if (!enabledPluginIds.contains(plugin)) {
      return "plugin '" + plugin + "' is not enabled";
    }
    return std::nullopt;
  }

  std::string providerPath(std::string_view name) { return "shell.launcher.providers." + std::string(name); }

  void dropUnknownProviders(LauncherSettings& settings, const toml::table& root, Diagnostics& diag) {
    const auto enabled = enabledPlugins(root);
    std::erase_if(settings.providers, [&](const LauncherProviderConfig& provider) {
      auto problem = providerProblem(provider.name, enabled);
      if (problem) {
        diag.warn(providerPath(provider.name), std::move(*problem));
      }
      return problem.has_value();
    });
  }

  // Two providers sharing a prefix are kept, and only told about here.
  void validateProviders(const toml::table& root, Diagnostics& diag, andromeda::config::ValidationScope&) {
    const auto* providers = root["shell"]["launcher"]["providers"].as_table();
    if (providers == nullptr) {
      return;
    }
    std::unordered_map<std::string, std::string> seenPrefixes;
    const auto enabled = enabledPlugins(root);
    for (const auto& [key, node] : *providers) {
      const auto* provider = node.as_table();
      if (provider == nullptr) {
        continue;
      }
      const std::string name = StringUtils::toLower(key.str());
      if (auto problem = providerProblem(name, enabled)) {
        diag.warn(providerPath(name), std::move(*problem));
        continue;
      }
      const auto* prefix = (*provider)["prefix"].as_string();
      if (prefix == nullptr || prefix->get().empty()) {
        continue;
      }
      auto [it, inserted] = seenPrefixes.emplace(prefix->get(), std::string(key.str()));
      if (!inserted) {
        diag.warn(
            providerPath(key.str()) + ".prefix",
            "duplicates the prefix of '" + it->second + "'; only one provider will be reachable by it"
        );
      }
    }
  }

} // namespace

const LauncherSettings& launcherSettings(const Config& config) { return config.shell.features.get<LauncherSettings>(); }

const Schema<LauncherSettings>& launcherSettingsSchema() {
  const auto launcherToggle = [](std::string_view label, std::string_view tags) {
    return RowSpec{.section = "launcher", .group = "launcher", .label = label, .tags = tags};
  };
  static const Schema<LauncherSettings> s = {
      enumField(
          &LauncherSettings::layout, "layout", kLayouts,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "launcher",
              .group = "launcher",
              .label = "panels.launcher-layout",
              .tags = "launcher layout simple full classic minimal compact toolbar tabs",
              .segmented = true,
          }
      ),
      field(
          &LauncherSettings::width, "width", kWidthRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "launcher",
              .group = "launcher",
              .label = "panels.launcher-width",
              .tags = "launcher panel width size",
              .suffix = "px",
          }
      ),
      retiredField<LauncherSettings>("search_position"),
      enumField(
          &LauncherSettings::defaultView, "default_view", kDefaultViews,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "launcher",
              .group = "launcher",
              .label = "panels.launcher-default-view",
              .tags = "launcher default view recent pinned all apps categories",
          }
      ),
      enumField(
          &LauncherSettings::startView, "start_view", kLauncherStartViews,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "launcher",
              .group = "launcher",
              .label = "panels.launcher-start-view",
              .tags = "launcher start all apps view category grid list",
          }
      ),
      field(
          &LauncherSettings::categories, "categories",
          launcherToggle("panels.launcher-categories", "launcher categories chips filter recent all")
      ),
      field(
          &LauncherSettings::categoryIconsOnly, "category_icons_only",
          launcherToggle("panels.launcher-category-icons-only", "launcher app category icons labels text")
      ),
      retiredField<LauncherSettings>("show_settings_button"),
      field(
          &LauncherSettings::showIcons, "show_icons",
          RowSpec{
              .section = "launcher",
              .group = "display",
              .label = "panels.launcher-show-icons",
              .tags = "launcher app icons hide",
          }
      ),
      field(
          &LauncherSettings::appGrid, "app_grid",
          RowSpec{
              .section = "launcher",
              .group = "display",
              .label = "panels.launcher-grid",
              .tags = "launcher grid icons view layout",
          }
      ),
      field(
          &LauncherSettings::trackUsage, "track_usage",
          RowSpec{
              .section = "launcher",
              .group = "history",
              .label = "panels.launcher-track-usage",
              .tags = "launcher track usage recent history frequency privacy",
          }
      ),
      field(
          &LauncherSettings::sortByUsage, "sort_by_usage",
          RowSpec{
              .section = "launcher",
              .group = "history",
              .label = "panels.launcher-sort-by-usage",
              .tags = "launcher sort usage recently used frequency",
          }
      ),
      field(
          &LauncherSettings::pinned, "pinned",
          RowSpec{
              .kind = RowSpec::Kind::List,
              .section = "launcher",
              .group = "pinned-apps",
              .label = "panels.launcher-pinned-apps",
              .tags = "launcher pinned apps",
          }
      ),
      field(&LauncherSettings::nicknames, "nicknames"),
      field(&LauncherSettings::favorites, "favorites"),
      field(&LauncherSettings::quicklinks, "quicklinks"),
      enumField(
          &LauncherSettings::emojiSkinTone, "emoji_skin_tone", kEmojiSkinTones,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "launcher",
              .group = "behavior",
              .label = "panels.launcher-emoji-skin-tone",
              .tags = "launcher emoji skin tone default",
          }
      ),
      subTable(&LauncherSettings::dmenu, "dmenu", dmenuSchema()),
      namedMap<LauncherSettings, LauncherProviderConfig>(
          &LauncherSettings::providers, "providers", providerSchema(),
          [](LauncherProviderConfig& elem, std::string_view name) { elem.name = StringUtils::toLower(name); },
          [](const LauncherProviderConfig& elem) { return elem.name; }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& launcherFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<LauncherSettings>(
      "shell", "launcher", launcherSettingsSchema(), dropUnknownProviders, validateProviders
  );
  return feature;
}
