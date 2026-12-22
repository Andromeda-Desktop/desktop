#include "dbus/power/power_profiles_service.h"
#include "calendar/calendar_service.h"
#include "core/input/cursor_shape.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "auth/biometric_enrollment.h"
#include "config/config_service.h"
#include "config/schema/config_schema.h"
#include "config/schema/engine.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/ui_phase.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/bar/widget_action.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "shell/greeter/greeter_appearance_sync.h"
#include "shell/profile/avatar_path.h"
#include "shell/settings/font_family_catalog.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_bar_management.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_plugins.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_sidebar.h"
#include "shell/settings/settings_window.h"
#include "shell/tooltip/tooltip_manager.h"
#include "system/battery_warning_monitor.h"
#include "system/dependency_service.h"
#include "system/distro_info.h"
#include "ui/builders.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/palette.h"
#include "ui/scroll_into_view.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "util/sys_utils.h"
#include "clipboard/clipboard_service.h"
#include "wayland/toplevel_surface.h"
#include "compositors/shell_wayland_connection.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

  constexpr Logger kLog("settings");

  constexpr auto kSearchDebounceInterval = std::chrono::milliseconds(120);

  // The IPC command set is closed (IpcService::bind takes a static cli::Command), so a missing key
  // means en.json drifted from the schema; tr() surfaces that as !!key!! instead of hiding it.
  std::string translatedIpcActionField(std::string_view command, std::string_view field) {
    return i18n::tr(std::format("settings.widgets.actions.commands.{}.{}", command, field));
  }

  std::unique_ptr<Label>
  makeLabel(std::string_view text, float fontSize, const ColorSpec& color, FontWeight fontWeight = FontWeight::Normal) {
    return ui::label({
        .text = std::string(text),
        .fontSize = fontSize,
        .fontWeight = fontWeight,
        .color = color,
    });
  }

  // Shortcuts edits the compositor's keybinds, so it shows only where the compositor's settings manager is bound.
  std::vector<settings::SettingsSection>
  sectionKeys(const std::vector<settings::SettingEntry>& entries, bool compositorSettings) {
    std::vector<settings::SettingsSection> sections;
    for (const auto& descriptor : settings::settingsSectionDescriptors()) {
      if (!descriptor.sidebar || (descriptor.section == settings::SettingsSection::Shortcuts && !compositorSettings)) {
        continue;
      }
      const bool present = descriptor.alwaysShow
          || std::ranges::find_if(
                 entries, [section = descriptor.section](const settings::SettingEntry& entry) {
                   return entry.section == section;
                 }
             ) != entries.end();
      if (present) {
        sections.push_back(descriptor.section);
      }
    }
    return sections;
  }

  bool containsPath(const std::vector<std::vector<std::string>>& paths, const std::vector<std::string>& path) {
    return std::ranges::contains(paths, path);
  }

  bool settingPathMayReshapeRegistry(const std::vector<std::string>& path) {
    if (path.empty()) {
      return true;
    }
    if (path[0] == "bar" || path[0] == "widget" || path[0] == "plugins" || path[0] == "plugin_settings") {
      return true;
    }
    if (path.size() >= 2 && path[0] == "theme" && (path[1] == "mode" || path[1] == "source")) {
      return true;
    }
    if (path.size() >= 2 && path[0] == "calendar" && path[1] == "account") {
      return true;
    }
    if (path.size() >= 2 && path[0] == "shell" && path[1] == "greeter_sync") {
      return true;
    }
    // The floor is the minimum of the scheduled level sliders.
    if (path == std::vector<std::string>{"brightness", "minimum_brightness"}) {
      return true;
    }
    return false;
  }

  std::optional<double> overrideNumber(const ConfigOverrideValue& value) {
    if (const auto* v = std::get_if<double>(&value)) {
      return *v;
    }
    if (const auto* v = std::get_if<std::int64_t>(&value)) {
      return static_cast<double>(*v);
    }
    return std::nullopt;
  }

  std::optional<int> overrideInt(const ConfigOverrideValue& value) {
    if (const auto* v = std::get_if<std::int64_t>(&value)) {
      return static_cast<int>(*v);
    }
    if (const auto* v = std::get_if<double>(&value)) {
      return static_cast<int>(std::lround(*v));
    }
    return std::nullopt;
  }

  std::optional<std::string> overrideSelectValue(const ConfigOverrideValue& value) {
    if (const auto* v = std::get_if<std::string>(&value)) {
      return *v;
    }
    if (const auto* v = std::get_if<std::int64_t>(&value)) {
      return std::to_string(*v);
    }
    if (const auto* v = std::get_if<bool>(&value)) {
      return *v ? "true" : "false";
    }
    return std::nullopt;
  }

  bool patchSettingEntryValue(
      settings::SettingEntry& entry, const std::vector<std::string>& path, const ConfigOverrideValue& value
  ) {
    if (auto* range = std::get_if<settings::RangeSliderSetting>(&entry.control)) {
      const auto number = overrideNumber(value);
      if (!number.has_value()) {
        return false;
      }
      if (entry.path == path) {
        range->lowValue = *number;
        return true;
      }
      if (range->highPath == path) {
        range->highValue = *number;
        return true;
      }
      return false;
    }

    if (entry.path != path) {
      return false;
    }

    if (auto* toggle = std::get_if<settings::ToggleSetting>(&entry.control)) {
      const auto* checked = std::get_if<bool>(&value);
      if (checked == nullptr) {
        return false;
      }
      toggle->checked = *checked;
      return true;
    }
    if (auto* select = std::get_if<settings::SelectSetting>(&entry.control)) {
      auto selected = overrideSelectValue(value);
      if (!selected.has_value()) {
        return false;
      }
      select->selectedValue = std::move(*selected);
      return true;
    }
    if (auto* picker = std::get_if<settings::SearchPickerSetting>(&entry.control)) {
      const auto* selected = std::get_if<std::string>(&value);
      if (selected == nullptr) {
        return false;
      }
      picker->selectedValue = *selected;
      return true;
    }
    if (auto* slider = std::get_if<settings::SliderSetting>(&entry.control)) {
      const auto number = overrideNumber(value);
      if (!number.has_value()) {
        return false;
      }
      slider->value = *number;
      return true;
    }
    if (auto* text = std::get_if<settings::TextSetting>(&entry.control)) {
      const auto* next = std::get_if<std::string>(&value);
      if (next == nullptr) {
        return false;
      }
      text->value = *next;
      return true;
    }
    if (auto* optionalNumber = std::get_if<settings::OptionalNumberSetting>(&entry.control)) {
      if (auto number = overrideNumber(value); number.has_value()) {
        optionalNumber->value = number;
        return true;
      }
      const auto* text = std::get_if<std::string>(&value);
      if (text != nullptr && (*text == "auto" || text->empty())) {
        optionalNumber->value = std::nullopt;
        return true;
      }
      return false;
    }
    if (auto* optionalStepper = std::get_if<settings::OptionalStepperSetting>(&entry.control)) {
      if (auto number = overrideInt(value); number.has_value()) {
        optionalStepper->value = number;
        return true;
      }
      const auto* text = std::get_if<std::string>(&value);
      if (text != nullptr && (*text == "auto" || text->empty())) {
        optionalStepper->value = std::nullopt;
        return true;
      }
      return false;
    }
    if (auto* stepper = std::get_if<settings::StepperSetting>(&entry.control)) {
      const auto number = overrideInt(value);
      if (!number.has_value()) {
        return false;
      }
      stepper->value = *number;
      return true;
    }
    if (auto* list = std::get_if<settings::ListSetting>(&entry.control)) {
      const auto* items = std::get_if<std::vector<std::string>>(&value);
      if (items == nullptr) {
        return false;
      }
      list->items = *items;
      return true;
    }
    if (auto* keybinds = std::get_if<settings::KeybindListSetting>(&entry.control)) {
      const auto* items = std::get_if<std::vector<KeyChord>>(&value);
      if (items == nullptr) {
        return false;
      }
      keybinds->items = *items;
      return true;
    }
    if (auto* sessionActions = std::get_if<settings::SessionPanelActionsSetting>(&entry.control)) {
      const auto* items = std::get_if<std::vector<SessionPanelActionConfig>>(&value);
      if (items == nullptr) {
        return false;
      }
      sessionActions->items = *items;
      return true;
    }
    if (auto* idle = std::get_if<settings::IdleBehaviorsSetting>(&entry.control)) {
      const auto* items = std::get_if<std::vector<IdleBehaviorConfig>>(&value);
      if (items == nullptr) {
        return false;
      }
      idle->items = *items;
      return true;
    }
    if (auto* filters = std::get_if<settings::NotificationFiltersSetting>(&entry.control)) {
      const auto* items = std::get_if<std::vector<NotificationFilterConfig>>(&value);
      if (items == nullptr) {
        return false;
      }
      filters->items = *items;
      return true;
    }
    if (auto* multi = std::get_if<settings::MultiSelectSetting>(&entry.control)) {
      const auto* stored = std::get_if<std::vector<std::string>>(&value);
      if (stored == nullptr) {
        return false;
      }
      if (multi->persistUnselected) {
        // The override stores the unchecked complement (denylist); reconstruct the
        // selection as every option not present in it.
        std::vector<std::string> selected;
        selected.reserve(multi->options.size());
        for (const auto& option : multi->options) {
          if (!std::ranges::contains(*stored, option.value)) {
            selected.push_back(option.value);
          }
        }
        multi->selectedValues = std::move(selected);
      } else {
        multi->selectedValues = *stored;
      }
      return true;
    }
    if (auto* color = std::get_if<settings::ColorSpecPickerSetting>(&entry.control)) {
      const auto* selected = std::get_if<std::string>(&value);
      if (selected == nullptr) {
        return false;
      }
      color->selectedValue = *selected;
      return true;
    }
    return false;
  }

  bool patchSettingsRegistryValue(
      std::vector<settings::SettingEntry>& registry, const std::vector<std::string>& path,
      const ConfigOverrideValue& value
  ) {
    if (settingPathMayReshapeRegistry(path)) {
      return false;
    }

    bool patched = false;
    for (auto& entry : registry) {
      const bool pathMatches = entry.path == path
          || (std::holds_alternative<settings::RangeSliderSetting>(entry.control)
              && std::get<settings::RangeSliderSetting>(entry.control).highPath == path);
      if (!pathMatches) {
        continue;
      }
      if (!patchSettingEntryValue(entry, path, value)) {
        return false;
      }
      patched = true;
    }
    return patched;
  }

  std::optional<toml::table> configSectionTable(const Config& cfg, std::string_view section) {
    namespace schema = noctalia::config::schema;

    if (section == "audio") {
      return schema::writeTable(cfg.audio, schema::audioSchema());
    }
    if (section == "battery") {
      return schema::writeTable(cfg.battery, schema::batterySchema());
    }
    if (section == "bluetooth") {
      return schema::writeTable(cfg.bluetooth, schema::bluetoothSchema());
    }
    if (section == "brightness") {
      return schema::writeTable(cfg.brightness, schema::brightnessSchema());
    }
    if (section == "calendar") {
      return schema::writeTable(cfg.calendar, schema::calendarSchema());
    }
    if (section == "control_center") {
      return schema::writeTable(cfg.controlCenter, schema::controlCenterSchema());
    }
    if (section == "dock") {
      return schema::writeTable(cfg.dock, schema::dockSchema());
    }
    if (section == "desktop_widgets") {
      return schema::writeTable(cfg.desktopWidgets, schema::desktopWidgetsSchema());
    }
    if (section == "hooks") {
      return schema::writeTable(cfg.hooks, schema::hooksSchema());
    }
    if (section == "hot_corners") {
      return schema::writeTable(cfg.hotCorners, schema::hotCornersSchema());
    }
    if (section == "idle") {
      return schema::writeTable(cfg.idle, schema::idleSchema());
    }
    if (section == "keybinds") {
      return schema::writeTable(cfg.keybinds, schema::keybindsSchema());
    }
    if (section == "location") {
      return schema::writeTable(cfg.location, schema::locationSchema());
    }
    if (section == "lockscreen") {
      return schema::writeTable(cfg.lockscreen, schema::lockscreenSchema());
    }
    if (section == "lockscreen_widgets") {
      return schema::writeTable(cfg.lockscreenWidgets, schema::lockscreenWidgetsSchema());
    }
    if (section == "nightlight") {
      return schema::writeTable(cfg.nightlight, schema::nightlightSchema());
    }
    if (section == "notification") {
      return schema::writeTable(cfg.notification, schema::notificationSchema());
    }
    if (section == "osd") {
      return schema::writeTable(cfg.osd, schema::osdSchema());
    }
    if (section == "plugins") {
      return schema::writeTable(cfg.plugins, schema::pluginsSchema());
    }
    if (section == "shell") {
      return schema::writeTable(cfg.shell, schema::shellSchema());
    }
    if (section == "system") {
      return schema::writeTable(cfg.system, schema::systemSchema());
    }
    if (section == "theme") {
      return schema::writeTable(cfg.theme, schema::themeSchema());
    }
    if (section == "wallpaper") {
      return schema::writeTable(cfg.wallpaper, schema::wallpaperSchema());
    }
    if (section == "weather") {
      return schema::writeTable(cfg.weather, schema::weatherSchema());
    }
    return std::nullopt;
  }

  const toml::node* findSectionValue(const toml::table& sectionTable, const std::vector<std::string>& path) {
    if (path.size() < 2) {
      return nullptr;
    }

    const toml::node* node = &sectionTable;
    for (std::size_t i = 1; i < path.size(); ++i) {
      const auto* table = node->as_table();
      if (table == nullptr) {
        return nullptr;
      }
      node = table->get(path[i]);
      if (node == nullptr) {
        return nullptr;
      }
    }
    return node;
  }

  std::optional<ConfigOverrideValue> configOverrideValueFromNode(const toml::node& node) {
    if (auto value = node.value<bool>()) {
      return ConfigOverrideValue{*value};
    }
    if (auto value = node.value<std::int64_t>()) {
      return ConfigOverrideValue{*value};
    }
    if (auto value = node.value<double>()) {
      return ConfigOverrideValue{*value};
    }
    if (auto value = node.value<std::string>()) {
      return ConfigOverrideValue{*value};
    }

    const auto* array = node.as_array();
    if (array == nullptr) {
      return std::nullopt;
    }

    std::vector<std::string> values;
    values.reserve(array->size());
    for (const auto& item : *array) {
      auto value = item.value<std::string>();
      if (!value.has_value()) {
        return std::nullopt;
      }
      values.push_back(std::move(*value));
    }
    return ConfigOverrideValue{std::move(values)};
  }

  bool patchSettingsRegistryResetValues(
      std::vector<settings::SettingEntry>& registry, const Config& cfg,
      const std::vector<std::vector<std::string>>& paths
  ) {
    if (paths.empty()) {
      return false;
    }

    std::optional<std::string_view> currentSection;
    std::optional<toml::table> sectionTable;
    for (const auto& path : paths) {
      if (settingPathMayReshapeRegistry(path) || path.empty()) {
        return false;
      }
      if (!currentSection.has_value() || *currentSection != path[0]) {
        sectionTable = configSectionTable(cfg, path[0]);
        if (!sectionTable.has_value()) {
          return false;
        }
        currentSection = path[0];
      }

      const toml::node* node = findSectionValue(*sectionTable, path);
      if (node == nullptr) {
        return false;
      }
      auto value = configOverrideValueFromNode(*node);
      if (!value.has_value() || !patchSettingsRegistryValue(registry, path, *value)) {
        return false;
      }
    }
    return true;
  }

  class SettingsProfileWatch {
  public:
    SettingsProfileWatch() {
      if (noctalia::profiling::enabled()) {
        m_watch.emplace();
      }
    }

    void reset() {
      if (m_watch.has_value()) {
        m_watch->reset();
      }
    }

    [[nodiscard]] bool active() const noexcept { return m_watch.has_value(); }
    [[nodiscard]] double elapsedMs() const { return m_watch.has_value() ? m_watch->elapsedMs() : 0.0; }

  private:
    std::optional<noctalia::profiling::StopWatch> m_watch;
  };

  void logSettingsProfile(std::string_view label, const SettingsProfileWatch& watch) {
    if (watch.active()) {
      kLog.info("profile {}: {:.1F}ms", label, watch.elapsedMs());
    }
  }

  std::string pageScopeKey(
      std::string_view selectedSection, std::string_view selectedBarName, std::string_view selectedMonitorOverride
  ) {
    if (selectedSection == "desktop-dock") {
      std::string key = "desktop-dock";
      if (!selectedMonitorOverride.empty()) {
        key += ":monitor:" + std::string(selectedMonitorOverride);
      }
      return key;
    }
    if (selectedSection != "bar") {
      return std::string(selectedSection);
    }
    std::string key = "bar:" + std::string(selectedBarName);
    if (!selectedMonitorOverride.empty()) {
      key += ":monitor:" + std::string(selectedMonitorOverride);
    }
    return key;
  }

  std::string upowerDeviceLabel(const UPowerDeviceInfo& device) {
    const std::string nativeName =
        !device.nativePath.empty() ? StringUtils::pathTail(device.nativePath) : StringUtils::pathTail(device.path);

    std::string label;
    if (!device.vendor.empty() && !device.model.empty()) {
      label = device.vendor + " " + device.model;
    } else if (!device.model.empty()) {
      label = device.model;
    } else if (!device.vendor.empty()) {
      label = device.vendor;
    } else {
      label = nativeName;
    }

    if (!nativeName.empty() && label != nativeName) {
      label += " (" + nativeName + ")";
    }
    return label;
  }

  std::vector<settings::SelectOption> upowerBatteryDeviceOptions(UPowerService* upower) {
    std::vector<settings::SelectOption> options;
    options.push_back(settings::SelectOption{.value = "auto", .label = i18n::tr("common.states.auto")});
    if (upower == nullptr) {
      return options;
    }

    const auto devices = upower->batteryDevices();
    options.reserve(devices.size() + 1);
    for (const auto& device : devices) {
      std::string description = device.path;
      if (!device.nativePath.empty() && device.nativePath != device.path) {
        description = device.nativePath + " - " + device.path;
      }
      options.push_back(
          settings::SelectOption{
              .value = device.path,
              .label = upowerDeviceLabel(device),
              .description = std::move(description),
          }
      );
    }
    return options;
  }

  std::vector<settings::SelectOption> discoverFontFamilyOptions() {
    const std::vector<std::string>& families = settings::discoverFontFamilies();
    std::vector<settings::SelectOption> options;
    options.reserve(families.size());
    for (const std::string& family : families) {
      options.push_back(settings::SelectOption{family, family});
    }
    return options;
  }

} // namespace

void SettingsWindow::applyPendingContentScrollTarget(float margin) {
  if (!m_scrollToPendingContentTarget) {
    return;
  }

  auto clearPending = [this] {
    m_scrollToPendingContentTarget = false;
    m_pendingContentScrollTarget = nullptr;
  };

  if (m_contentScrollView == nullptr
      || m_contentScrollView->content() == nullptr
      || m_pendingContentScrollTarget == nullptr) {
    clearPending();
    return;
  }

  if (m_scrollSection.empty()) {
    scrollNodeIntoScrollView(*m_contentScrollView, &m_contentScrollState, *m_pendingContentScrollTarget, margin);
  } else {
    scrollNodeToScrollViewTop(*m_contentScrollView, *m_pendingContentScrollTarget, margin);
  }
  m_highlightKey.clear();
  m_scrollSection.clear();
  clearPending();
}

void SettingsWindow::scrollSidebarNodeIntoView(const Node* node) {
  if (node == nullptr || m_sidebarScrollView == nullptr) {
    return;
  }
  scrollNodeIntoScrollView(*m_sidebarScrollView, &m_sidebarScrollState, *node, Style::spaceXs * uiScale());
}

void SettingsWindow::scrollFocusedAreaIntoView(InputArea* area) {
  if (area == nullptr) {
    return;
  }

  if (m_contentScrollView != nullptr && m_contentScrollView->content() != nullptr) {
    for (const Node* node = area; node != nullptr; node = node->parent()) {
      if (node == m_contentScrollView->content()) {
        m_pendingContentScrollTarget = area;
        m_scrollToPendingContentTarget = true;
        if (!m_deferFocusScrollToLayout) {
          applyPendingContentScrollTarget(Style::spaceMd * uiScale());
        }
        return;
      }
    }
  }

  if (m_sidebarScrollView != nullptr && m_sidebarScrollView->content() != nullptr) {
    for (const Node* node = area; node != nullptr; node = node->parent()) {
      if (node == m_sidebarScrollView->content()) {
        scrollSidebarNodeIntoView(area);
        return;
      }
    }
  }
}

settings::RegistryEnvironment SettingsWindow::buildRegistryEnvironment() const {
  settings::RegistryEnvironment env;
  if (m_config != nullptr) {
    env.shellAvatarPath = shell::resolvedAvatarPath(m_accounts, m_config->config());
    env.layoutGlassStashed = m_config->hasStash(desktop_layout::kGlassStash);
  }
  if (m_compositorSettings != nullptr && m_compositorSettings->ready()) {
    env.compositorSettings = m_compositorSettings.get();
  }
  if (m_wallpaperAccent) {
    env.wallpaperAccent = m_wallpaperAccent();
  }
  if (m_accentChoices) {
    const bool light = env.compositorSettings != nullptr && env.compositorSettings->value("appearance.scheme") == "light";
    auto [theme, custom] = m_accentChoices(light);
    env.themeAccent = std::move(theme);
    env.customAccent = std::move(custom);
  }
  env.systemBus = m_systemBus;
  env.screencopySupported = m_wayland != nullptr && m_wayland->hasScreencopy();
  env.backgroundEffectBlurSupported = m_wayland != nullptr && m_wayland->hasBackgroundEffectBlur();
  env.andromedaCompositor = (m_wayland != nullptr && compositors::isAndromeda());
  env.andromedaOverviewCloseOnLaunchSupported =
      env.andromedaCompositor && m_platform != nullptr && m_platform->tracksOverviewState();
  env.ddcutilAvailable = (m_dependencies != nullptr && m_dependencies->hasDdcutil());
  env.systemdUserManaged = process::runningUnderSystemdUserManager();
  env.gammaControlAvailable = (m_wayland != nullptr && m_wayland->hasGammaControl());
  env.faceAvailable = m_enroll != nullptr && m_enroll->facePresent();
  env.fingerprintAvailable = m_enroll != nullptr && m_enroll->fingerPresent();
  env.lightSensorAvailable = m_sensors != nullptr && m_sensors->light();
  env.presenceSensorAvailable = m_sensors != nullptr && m_sensors->presence();
  if (const PowerProfilesService* profiles = m_powerProfilesProvider ? m_powerProfilesProvider() : nullptr) {
    env.powerProfiles = profiles->profiles();
  }
  env.keyboardBacklightAvailable = m_keyboardBacklightProbe && m_keyboardBacklightProbe();
  if (std::ifstream state("/sys/kernel/sched_ext/state"); state) {
    std::string value;
    std::getline(state, value);
    if (value == "enabled") {
      std::ifstream ops("/sys/kernel/sched_ext/root/ops");
      std::getline(ops, env.schedExtScheduler);
      // "scx_lavd_1.1.4_x86_64_unknown_linux_gnu" -> "scx_lavd"
      if (const auto cut = env.schedExtScheduler.find('_', 4); cut != std::string::npos) {
        env.schedExtScheduler.resize(cut);
      }
      if (env.schedExtScheduler.empty()) {
        env.schedExtScheduler = "sched_ext";
      }
    }
  }
  if (m_activityFlaggedCount) {
    env.backgroundActivityCount = m_activityFlaggedCount();
  }
  env.openActivity = m_openActivity;
  // Runs later, on a click, never while this const method builds the registry.
  env.openDetail = [window = const_cast<SettingsWindow*>(this)](std::string detail) { window->openDetail(std::move(detail)); };
  env.greeterSyncAvailable =
      m_config != nullptr && greeter::appearanceSyncAvailable(m_config->config().shell.greeterSync);
  static const std::vector<settings::SelectOption> kFontFamilies = discoverFontFamilyOptions();
  env.fontFamilies = kFontFamilies;
  const auto allBatteryDeviceOptions = upowerBatteryDeviceOptions(m_upower);
  const auto* systemBattery = m_upower != nullptr ? m_upower->defaultSystemBattery() : nullptr;
  env.systemBatteryAvailable = systemBattery != nullptr;
  for (const auto& option : allBatteryDeviceOptions) {
    if (option.value == "auto" || (systemBattery != nullptr && option.value == systemBattery->path)) {
      continue;
    }
    env.batteryDeviceOptions.push_back(option);
  }
  env.batteryAvailable = env.systemBatteryAvailable || !env.batteryDeviceOptions.empty();
  if (env.batteryAvailable && m_config != nullptr) {
    for (const auto& option : env.batteryDeviceOptions) {
      env.batteryWarningThresholds.emplace(
          option.value, batteryWarningThresholdForSelector(m_config->config().battery, m_upower, option.value)
      );
    }
  }
  env.keyboardLayoutNames = m_wayland != nullptr ? m_wayland->keyboardLayoutNames() : std::vector<std::string>{};
  env.availableOutputs = availableOutputs();
  return env;
}

std::vector<settings::SelectOption> SettingsWindow::availableOutputs() const {
  std::vector<settings::SelectOption> outputs;
  if (m_wayland != nullptr) {
    for (const auto& output : m_wayland->outputs()) {
      if (output.output == nullptr || output.connectorName.empty()) {
        continue;
      }
      std::string label = output.connectorName;
      if (!output.description.empty()) {
        label += " (" + output.description + ")";
      }
      outputs.push_back(settings::SelectOption{output.connectorName, std::move(label)});
    }
  }
  return outputs;
}

void SettingsWindow::syncSelectedBarState(const Config& cfg, const std::vector<std::string>& availableBars) {
  if (availableBars.empty()) {
    m_selectedBarName.clear();
  } else if (settings::findBar(cfg, m_selectedBarName) == nullptr) {
    m_selectedBarName = availableBars.front();
  }

  if (m_selectedMonitorOverride.empty()) {
    return;
  }
  if (m_selectedSection == "desktop-dock") {
    if (settings::findDockMonitorOverride(cfg.dock, m_selectedMonitorOverride) == nullptr) {
      m_selectedMonitorOverride.clear();
    }
    return;
  }
  if (m_selectedSection == "bar") {
    const BarConfig* selectedBar = settings::findBar(cfg, m_selectedBarName);
    if (selectedBar == nullptr || settings::findMonitorOverride(*selectedBar, m_selectedMonitorOverride) == nullptr) {
      m_selectedMonitorOverride.clear();
    }
    return;
  }
  m_selectedMonitorOverride.clear();
}

std::vector<settings::SelectOption> SettingsWindow::batteryDeviceOptions() const {
  return upowerBatteryDeviceOptions(m_upower);
}

std::vector<settings::GestureActionOption> SettingsWindow::gestureActionCatalog() const {
  if (m_ipcService == nullptr) {
    return {};
  }
  std::vector<settings::GestureActionOption> options;
  for (const auto& handler : m_ipcService->handlers()) {
    // `exec` and `none` are grammar keywords, not commands, and are offered as their own rows.
    if (handler.command == noctalia::bar::kExecVerb || handler.command == noctalia::bar::kNoneVerb) {
      continue;
    }
    if (handler.actionEditorVisibility == IpcService::ActionEditorVisibility::Hidden) {
      continue;
    }
    options.push_back(
        settings::GestureActionOption{
            .option =
                settings::SelectOption{
                    .value = std::string(handler.command),
                    .label = translatedIpcActionField(handler.command, "label"),
                    .description = translatedIpcActionField(handler.command, "description"),
                },
            .argsSpec = std::string(handler.args),
        }
    );
  }
  return options;
}

settings::SettingsContentContext SettingsWindow::makeContentContext(
    const Config& cfg, const BarConfig* selectedBar, const BarMonitorOverride* selectedMonitorOverride
) {
  const auto requestRebuild = [this] { requestContentRebuild(/*refreshRegistry=*/true, /*refreshFilterRow=*/true); };
  const auto requestContent = [this] { requestContentRebuild(); };
  const auto setOverride = [this](std::vector<std::string> path, ConfigOverrideValue value) {
    setSettingOverride(std::move(path), std::move(value));
  };
  const auto setOverrides = [this](std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides) {
    setSettingOverrides(std::move(overrides));
  };
  const auto clearOverride = [this](std::vector<std::string> path) { clearSettingOverride(std::move(path)); };
  const auto clearOverrides = [this](std::vector<std::vector<std::string>> paths) {
    clearSettingOverrides(std::move(paths));
  };
  const auto mutateOverrides = [this](
                                   std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides,
                                   std::vector<std::vector<std::string>> clears, std::vector<OverrideStash> stashes
                               ) { mutateSettingOverrides(std::move(overrides), std::move(clears), std::move(stashes)); };
  const auto resetLane = [this](std::vector<std::string> lanePath) { resetBarLane(std::move(lanePath)); };
  const auto renameWidget = [this](
                                std::string oldName, std::string newName,
                                std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> referenceOverrides
                            ) {
    renameWidgetInstance(std::move(oldName), std::move(newName), std::move(referenceOverrides));
  };

  return settings::SettingsContentContext{
      .config = cfg,
      .configService = m_config,
      .compositorSettings = m_compositorSettings.get(),
      .scale = uiScale(),
      .searchQuery = m_searchQuery,
      .selectedSection = m_selectedSection,
      .selectedBar = selectedBar,
      .selectedMonitorOverride = m_selectedSection == "bar" && selectedMonitorOverride != nullptr
          ? std::string_view(selectedMonitorOverride->match)
          : std::string_view(m_selectedMonitorOverride),
      .rowScope = m_expertOpen ? settings::RowScope::Expert : settings::RowScope::Main,
      .pageQuery = m_expertQuery,
      .moreFilter = m_moreFilter,
      .moreGroups = &m_moreGroups,
      .highlightKey = m_highlightKey,
      .scrollSection = m_scrollSection,
      .batteryDeviceOptions = batteryDeviceOptions(),
      .canHibernate = m_powerConfigProvider && m_powerConfigProvider() != nullptr
          && m_powerConfigProvider()->hibernateVerified(),
      .editingWidgetName = m_editingWidgetName,
      .editingCapsuleGroupId = m_editingCapsuleGroupId,
      .selectedLaneWidgets = m_selectedLaneWidgets,
      .pendingDeleteWidgetSettingPath = m_pendingDeleteWidgetSettingPath,
      .renamingWidgetName = m_renamingWidgetName,
      .pendingGestureKey = m_pendingGestureKey,
      .pendingGestureVerb = m_pendingGestureVerb,
      .actionsExpandedFor = m_actionsExpandedFor,
      .expandedGroupsByPage = m_expandedSettingGroups,
      .actionCatalog = gestureActionCatalog(),
      .openExpert = [this] { navigateTo(m_selectedSection, m_selectedBarName, true, {}, m_selectedMonitorOverride); },
      .openSearchResult = [this](const settings::SettingEntry& entry) { openSearchResult(entry); },
      .requestRebuild = requestRebuild,
      .requestContentRebuild = requestContent,
      .resetContentScroll = [this] { m_contentScrollState.offset = 0.0F; },
      .setScrollTarget =
          [this](Node* target) {
            m_pendingContentScrollTarget = target;
            m_scrollToPendingContentTarget = true;
          },
      // The row owns both steps: a rebuild that drops it cancels them.
      .fadeHighlight =
          [this](Flex& row) {
            const ColorSpec fill = row.fill();
            m_animations.animateTimer(
                0.0F, 1.0F, static_cast<float>(Tokens::componentSearchHighlightHoldMs), Easing::Linear,
                [](float) {},
                [this, &row, fill] {
                  m_animations.animateSpring(
                      1.0F, 0.0F, Style::spring(Tokens::springFadeOut),
                      [&row, fill](float v) {
                        ColorSpec faded = fill;
                        faded.alpha = fill.alpha * v;
                        row.setFill(faded);
                      },
                      {}, &row
                  );
                },
                &row
            );
          },
      .scrollContentToTop =
          [this](const Node& target) {
            if (m_contentScrollView != nullptr) {
              scrollNodeToScrollViewTop(*m_contentScrollView, target, Style::spaceMd * uiScale());
            }
          },
      .focusArea = [this](InputArea* area) { m_inputDispatcher.setFocus(area); },
      .openBarWidgetAddPopup = [this](const std::vector<std::string>& lanePath) { openBarWidgetAddPopup(lanePath); },
      .openSearchPickerPopup =
          [this](settings::SearchPickerOpenRequest request) { openSearchPickerPopup(std::move(request)); },
      .setOverride = setOverride,
      .setOverrides = setOverrides,
      .clearOverride = clearOverride,
      .clearOverrides = clearOverrides,
      .mutateOverrides = mutateOverrides,
      .resetBarLane = resetLane,
      .renameWidgetInstance = renameWidget,
      .openSessionActionEntryEditor = [this](std::size_t entryIndex) { openSessionActionEntryEditor(entryIndex); },
      .openIdleBehaviorEntryEditor = [this](std::size_t entryIndex) { openIdleBehaviorEntryEditor(entryIndex); },
      .openIdleBehaviorCreateEditor = [this] { openIdleBehaviorCreateEditor(); },
      .openNotificationFilterEntryEditor =
          [this](std::size_t entryIndex) { openNotificationFilterEntryEditor(entryIndex); },
      .openNotificationFilterCreateEditor = [this] { openNotificationFilterCreateEditor(); },
      .openWidgetInspectorEditor = [this](
                                       std::vector<std::string> laneListPath, std::string widgetName
                                   ) { openWidgetInspectorEditor(std::move(laneListPath), std::move(widgetName)); },
      .openCapsuleGroupEditor = [this](
                                    std::vector<std::string> laneListPath, std::string groupId
                                ) { openCapsuleGroupEditor(std::move(laneListPath), std::move(groupId)); },
      .registerIdleLiveStatusLabel =
          [this](Label* label) {
            m_idleLiveStatusLabel = label;
            refreshIdleLiveStatusText();
          },
      .registerSessionActionSummaryLabel =
          [this](std::size_t index, Label* label) {
            if (index >= m_sessionActionSummaryLabels.size()) {
              m_sessionActionSummaryLabels.resize(index + 1, nullptr);
            }
            m_sessionActionSummaryLabels[index] = label;
          },
      .bindSessionActionsEditState = [this](
                                         std::shared_ptr<std::vector<SessionPanelActionConfig>> state
                                     ) { m_sessionActionsEditState = std::move(state); },
      .afterIdleBehaviorApply = {},
      .afterNotificationFilterApply = {},
      .closeHostedEditor = {},
      .confirmDelete =
          [this](std::string title, std::string body, std::string action, std::function<void()> onConfirm) {
            showDeleteAlert(std::move(title), std::move(body), std::move(action), std::move(onConfirm));
          },
      .supportsTaskbarWorkspaceGrouping = m_platform != nullptr && m_platform->supportsTaskbarWorkspaceGrouping(),
  };
}

void SettingsWindow::syncSessionActionInlineSummary(std::size_t index, const SessionPanelActionConfig& row) {
  if (index >= m_sessionActionSummaryLabels.size()) {
    return;
  }
  Label* label = m_sessionActionSummaryLabels[index];
  if (label == nullptr) {
    return;
  }
  label->setText(settings::sessionActionDisplayTitle(row));
}

void SettingsWindow::rebuildSettingsContent() {
  uiAssertNotRendering("SettingsWindow::rebuildSettingsContent");
  if (m_contentContainer == nullptr) {
    return;
  }
  SettingsProfileWatch totalProfileWatch;
  SettingsProfileWatch phaseProfileWatch;

  m_pendingContentScrollTarget = nullptr;
  m_idleLiveStatusLabel = nullptr;
  m_displayConfirmLabel = nullptr;
  m_sessionActionSummaryLabels.clear();
  m_sessionActionsEditState.reset();
  while (!m_contentContainer->children().empty()) {
    m_contentContainer->removeChild(m_contentContainer->children().back().get());
  }
  if (m_groupJumpRow != nullptr) {
    while (!m_groupJumpRow->children().empty()) {
      m_groupJumpRow->removeChild(m_groupJumpRow->children().back().get());
    }
  }
  if (m_pageFooter != nullptr) {
    while (!m_pageFooter->children().empty()) {
      m_pageFooter->removeChild(m_pageFooter->children().back().get());
    }
    m_pageFooter->setVisible(false);
    m_pageFooter->setParticipatesInLayout(false);
  }
  logSettingsProfile("rebuildContent clear", phaseProfileWatch);
  phaseProfileWatch.reset();
  m_builtCardFill = settings::frameColors().cardFill;

  const float scale = uiScale();
  const Config fallbackCfg{};
  const Config& cfg = m_config != nullptr ? m_config->config() : fallbackCfg;
  const BarConfig* selectedBar = settings::findBar(cfg, m_selectedBarName);
  const BarMonitorOverride* selectedMonitorOverride = nullptr;
  if (selectedBar != nullptr && !m_selectedMonitorOverride.empty()) {
    selectedMonitorOverride = settings::findMonitorOverride(*selectedBar, m_selectedMonitorOverride);
  }
  const DockMonitorOverride* selectedDockMonitorOverride = nullptr;
  if (m_selectedSection == "desktop-dock" && !m_selectedMonitorOverride.empty()) {
    selectedDockMonitorOverride = settings::findDockMonitorOverride(cfg.dock, m_selectedMonitorOverride);
  }
  if (cfg.shell.settingsExpandAllGroups != m_expandedSettingGroupsSeededExpandAll) {
    m_expandedSettingGroups.clear();
    m_expandedSettingGroupsSeededExpandAll = cfg.shell.settingsExpandAllGroups;
  }

  m_contentContainer->setDirection(FlexDirection::Vertical);
  m_contentContainer->setAlign(FlexAlign::Stretch);
  m_contentContainer->setGap(Tokens::spaceP24 * scale);
  logSettingsProfile("rebuildContent setup", phaseProfileWatch);
  phaseProfileWatch.reset();

  const bool detailOpen = m_searchQuery.empty() && !m_detail.empty();
  const bool pageRows = m_searchQuery.empty() && !m_expertOpen && !detailOpen;

  {
    const auto* titlePage = settings::settingsPageFromId(m_selectedSection);
    const std::string pageLabel =
        titlePage != nullptr ? i18n::tr(settings::settingsPageLabelKey(*titlePage)) : std::string{};
    std::string title = pageLabel;
    if (!m_searchQuery.empty()) {
      title = i18n::tr("settings.window.search-results");
    } else if (m_expertOpen) {
      title = pageLabel + " › " + i18n::tr("settings.expert.row");
    } else if (detailOpen) {
      // "kind:name" or "kind:name<TAB>id"; the title is the name only.
      const auto colon = m_detail.find(':');
      std::string name = colon == std::string::npos ? m_detail : m_detail.substr(colon + 1);
      name = name.substr(0, name.find('\t'));
      // A notification opens "printer:<queue>"; the loaded model gives the display name.
      if (m_detail.starts_with("printer:") && m_printers != nullptr) {
        const auto& printers = m_printers->printers();
        const std::string queue = m_detail.substr(m_detail.find('\t') + 1);
        if (const auto it = std::ranges::find(printers, queue, &PrinterInfo::name); it != printers.end()) {
          name = it->label;
        }
      }
      title = name.empty() ? pageLabel : pageLabel + " › " + name;
    }
    // A sub-page (More options, a detail, Language under Date and Time) leads with a way up to its page.
    const auto* parentPage =
        titlePage != nullptr && !titlePage->parent.empty() ? settings::settingsPageFromId(titlePage->parent) : nullptr;
    // In a narrow window the More index replaces the sidebar and leads with the way back itself.
    const bool indexLeadsBack =
        m_expertOpen && m_moreIndex != nullptr && m_morePlacement == settings::metrics::MorePlacement::InSidebar;
    if (m_searchQuery.empty() && (m_expertOpen || detailOpen || parentPage != nullptr) && !indexLeadsBack) {
      const bool toParent = !m_expertOpen && !detailOpen;
      std::string upLabel = toParent ? i18n::tr(settings::settingsPageLabelKey(*parentPage)) : pageLabel;
      if (toParent) {
        title = pageLabel;
      } else if (const auto sep = title.rfind(" › "); sep != std::string::npos) {
        title = title.substr(sep + std::string_view(" › ").size());
      }
      auto upRow = ui::row({.align = FlexAlign::Center});
      upRow->addChild(ui::button({
          .text = std::move(upLabel),
          .glyph = "chevron-left",
          .fontSize = Style::fontSizeBody * scale,
          .glyphSize = Style::fontSizeTitle * scale,
          .variant = ButtonVariant::Ghost,
          .minHeight = Style::controlHeight * scale,
          .paddingV = Style::spaceXs * scale,
          .paddingH = Style::spaceXs * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick =
              [this, toParent, target = toParent ? std::string(parentPage->id) : m_selectedSection] {
                navigateTo(target, toParent ? std::string{} : m_selectedBarName, false, {},
                           toParent ? std::string{} : m_selectedMonitorOverride);
              },
      }));
      m_contentContainer->addChild(std::move(upRow));
    }
    if (indexLeadsBack) {
      title = i18n::tr("settings.expert.row");
    }
    m_contentContainer->addChild(
        makeLabel(title, Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::Bold)
    );

    if (m_expertOpen && m_searchQuery.empty()) {
      const auto* page = settings::settingsPageFromId(m_selectedSection);
      std::size_t optionCount = 0;
      for (const auto& entry : m_settingsRegistry) {
        optionCount += settings::settingEntryIsExpert(entry)
            && settings::settingEntryOnPage(entry, m_selectedSection, m_selectedBarName, m_selectedMonitorOverride)
            && (!entry.visibleWhen || entry.visibleWhen(cfg));
      }
      m_contentContainer->addChild(buildExpertSearchRow(
          scale, optionCount, page != nullptr ? i18n::tr(settings::settingsPageLabelKey(*page)) : std::string{}
      ));
    }
  }
  if (pageRows) {
    settings::addSettingsBarManagement(
      *m_contentContainer,
      settings::SettingsBarManagementContext{
          .config = cfg,
          .configService = m_config,
          .scale = scale,
          .searchQuery = m_searchQuery,
          .selectedSection = m_selectedSection,
          .selectedBar = selectedBar,
          .selectedMonitorOverride = selectedMonitorOverride,
          .selectedDockMonitorOverride = selectedDockMonitorOverride,
          .renamingBarName = m_renamingBarName,
          .renamingMonitorOverrideBarName = m_renamingMonitorOverrideBarName,
          .renamingMonitorOverrideMatch = m_renamingMonitorOverrideMatch,
          .renamingDockMonitorOverride = m_renamingDockMonitorOverride,
          .requestRebuild = [this] { requestContentRebuild(/*refreshRegistry=*/true, /*refreshFilterRow=*/true); },
          .renameBar =
              [this](std::string oldName, std::string newName) { renameBar(std::move(oldName), std::move(newName)); },
          .deleteBar = [this](std::string name) { deleteBar(std::move(name)); },
          .moveBar = [this](std::string name, int direction) { moveBar(std::move(name), direction); },
          .renameMonitorOverride =
              [this](std::string barName, std::string oldMatch, std::string newMatch) {
                renameMonitorOverride(std::move(barName), std::move(oldMatch), std::move(newMatch));
              },
          .deleteMonitorOverride = [this](
                                       std::string barName, std::string match
                                   ) { deleteMonitorOverride(std::move(barName), std::move(match)); },
          .selectMonitorOverride =
              [this](std::string match) {
                m_selectedMonitorOverride = std::move(match);
                m_contentScrollState.offset = 0.0F;
                requestSceneRebuild();
              },
          .createMonitorOverride = [this](std::string barName) { openMonitorOverrideCreateDialog(std::move(barName)); },
          .renameDockMonitorOverride = [this](
                                           std::string oldTableName, std::string newMatch
                                       ) { renameDockMonitorOverride(std::move(oldTableName), std::move(newMatch)); },
          .deleteDockMonitorOverride =
              [this](std::string tableName) { deleteDockMonitorOverride(std::move(tableName)); },
          .confirmDelete =
              [this](std::string title, std::string body, std::string action, std::function<void()> onConfirm) {
                showDeleteAlert(std::move(title), std::move(body), std::move(action), std::move(onConfirm));
              },
      }
    );
  }
  logSettingsProfile("rebuildContent barManagement", phaseProfileWatch);
  phaseProfileWatch.reset();

  if (pageRows) {
    addDisplaysContent(scale);
  }
  // Hand-built pages lead with their hero card; the page's registry rows and More options follow.
  if (pageRows || detailOpen) {
    addWifiContent(scale);
    addBluetoothContent(scale);
    addNetworkContent(scale);
    addPrintersContent(scale);
    addSoundContent(scale);
    addUsersContent(scale);
    addPrivacyContent(scale);
    addPowerContent(scale);
    addAboutContent(scale);
    addAutomationContent(scale);
    addServicesContent(scale);
    if (detailOpen) {
      addWorkspacesContent(scale);
    }
    addProblemsContent(scale);
    addSoftwareUpdateContent(scale);
  }
  const std::size_t visibleEntries = detailOpen ? 0
      : settings::addSettingsContentSections(
            *m_contentContainer, m_settingsRegistry, makeContentContext(cfg, selectedBar, selectedMonitorOverride)
        );
  if (m_moreIndex != nullptr) {
    fillMoreIndex(scale);
  }


  logSettingsProfile("rebuildContent sections", phaseProfileWatch);
  phaseProfileWatch.reset();

  if (pageRows) {
    addInputContent(scale, [&] { return makeContentContext(cfg, selectedBar, selectedMonitorOverride); });
    addShortcutsContent(scale);
    addDateTimeContent(scale);
    addLanguageContent(scale);
    addDefaultAppsContent(scale);
    addDevicesContent(scale);
    if (settings::settingsPageAddsContentAfterRows(m_selectedSection)) {
      settings::addSettingsExpertRow(
          *m_contentContainer, m_settingsRegistry, makeContentContext(cfg, selectedBar, selectedMonitorOverride)
      );
    }
  }

  if (pageRows && m_selectedSection == "plugins" && m_pluginManager != nullptr) {
    refreshPluginListIfNeeded();
    settings::addSettingsPlugins(
        *m_contentContainer,
        settings::SettingsPluginsContext{
            .scale = scale,
            .selectedSection = m_selectedSection,
            .plugins = m_pluginList,
            .sources = cfg.plugins.sources,
            .pluginsLoading = m_pluginListDirty || m_pluginListRefreshInFlight,
            .setEnabled =
                [this](const std::string& id, bool enable) {
                  if (enable) {
                    (void)m_pluginManager->enable(id);
                  } else {
                    m_pluginManager->disable(id);
                  }
                  markPluginListDirty();
                  requestSceneRebuild();
                },
            .isEnabling = [this](const std::string& id) { return m_pluginManager->isEnabling(id); },
            .addSource = [this]() { openPluginSourceCreateEditor(); },
            .setSourceEnabled =
                [this](PluginSourceConfig source, bool enabled) {
                  source.enabled = enabled;
                  m_pluginManager->addSource(source);
                  markPluginListDirty();
                  requestSceneRebuild();
                },
            .editSource = [this](PluginSourceConfig source) { openPluginSourceCreateEditor(std::move(source)); },
            .updateSource = [this](const std::string& source) { m_pluginManager->update(source); },
            .autoUpdateMode = cfg.plugins.autoUpdate,
            .setAutoUpdate =
                [this](PluginAutoUpdateMode mode) {
                  m_pluginManager->setAutoUpdateMode(mode);
                  markPluginListDirty();
                  requestSceneRebuild();
                },
            .updateAll = [this] { m_pluginManager->updateAutoUpdateScope(PluginAutoUpdateMode::All); },
            .config = &cfg,
            .onConfigure = [this](std::string id) { openPluginSettingsEditor(std::move(id)); },
            .openStore = [this] { openPluginStore(); },
        }
    );
  }

  if (m_groupJumpRow != nullptr) {
    const bool hasJumpRow = !m_groupJumpRow->children().empty();
    m_groupJumpRow->setVisible(hasJumpRow);
    m_groupJumpRow->setParticipatesInLayout(hasJumpRow);
  }
  if (m_pageFooter != nullptr) {
    const bool hasFooter = !m_pageFooter->children().empty();
    m_pageFooter->setVisible(hasFooter);
    m_pageFooter->setParticipatesInLayout(hasFooter);
    settings::SettingsControlFactory::bindRowClicks(*m_pageFooter);
  }
  settings::SettingsControlFactory::bindRowClicks(*m_contentContainer);
  logSettingsProfile("rebuildContent plugins", phaseProfileWatch);
  logSettingsProfile("rebuildContent total", totalProfileWatch);
  if (noctalia::profiling::enabled()) {
    kLog.info(
        "profile rebuildContent visibleEntries={} registrySize={} selectedSection=\"{}\" searchActive={}",
        visibleEntries, m_settingsRegistry.size(), m_selectedSection, !m_searchQuery.empty()
    );
  }
}

std::unique_ptr<Flex> SettingsWindow::buildSearchField(float scale) {
  Input* searchInputPtr = nullptr;
  auto input = ui::input({
      .out = &searchInputPtr,
      .value = m_searchQuery,
      .placeholder = i18n::tr("settings.window.search-placeholder"),
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = settings::metrics::kSearchFieldHeight * scale,
      .horizontalPadding = 0.0F,
      .clearButtonEnabled = true,
      .frameVisible = false,
      .flexGrow = 1.0F,
      .onChange = [this](const std::string& value) {
        const bool wasSearchActive = !m_searchQuery.empty();
        m_searchQuery = value;
        const bool searchActiveChanged = wasSearchActive != !m_searchQuery.empty();
        const bool hadPendingReset = !m_pendingResetPageScope.empty();
        m_pendingResetPageScope.clear();

        if (hadPendingReset || searchActiveChanged) {
          // Toggling between empty/non-empty changes the sidebar highlight and the title, and recreates the
          // search input, so rebuild immediately and restore focus.
          m_searchDebounceTimer.stop();
          m_focusSearchOnRebuild = true;
          requestSceneRebuild();
        } else {
          // Typing/deleting within an active query only re-filters the result list. Coalesce
          // bursts (held backspace, fast typing) so each key repeat doesn't walk the registry.
          m_searchDebounceTimer.start(kSearchDebounceInterval, [this] { requestContentRebuild(); });
        }
      },
  });
  m_settingsSearchInput = searchInputPtr;
  if (searchInputPtr != nullptr && searchInputPtr->inputArea() != nullptr) {
    searchInputPtr->inputArea()->setTabFocusKey("settings.search");
  }
  return ui::row(
      {.align = FlexAlign::Center,
       .gap = Style::spaceSm * scale,
       .paddingH = Tokens::spaceP8 * scale,
       .fill = colorSpecFromRole(ColorRole::SolidRegular, 0.6F),
       .radius = Style::scaledRadiusMd(scale),
       .minHeight = settings::metrics::kSearchFieldHeight * scale},
      ui::glyph({
          .glyph = "search",
          .glyphSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }),
      std::move(input),
      ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .paddingH = Style::spaceXs * scale,
           .radius = Style::spaceXs * scale,
           .minWidth = settings::metrics::kKeycapHeight * scale,
           .minHeight = settings::metrics::kKeycapHeight * scale},
          makeLabel("/", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Medium)
      )
  );
}

std::unique_ptr<Flex> SettingsWindow::buildExpertSearchRow(float scale, std::size_t optionCount, std::string_view pageLabel) {
  auto input = ui::input({
      .value = m_expertQuery,
      .placeholder = i18n::tr("settings.expert.search-placeholder", "page", std::string(pageLabel)),
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = settings::metrics::kSearchFieldHeight * scale,
      .horizontalPadding = 0.0F,
      .clearButtonEnabled = true,
      .frameVisible = false,
      .flexGrow = 1.0F,
      .onChange = [this](const std::string& value) {
        m_expertQuery = value;
        m_searchDebounceTimer.start(kSearchDebounceInterval, [this] { requestContentRebuild(); });
      },
  });
  auto row = ui::row(
      {.align = FlexAlign::Center,
       .gap = Style::spaceSm * scale,
       .paddingH = Style::spaceMd * scale,
       .fill = colorSpecFromRole(ColorRole::SolidRegular),
       .radius = Style::scaledRadiusMd(scale),
       .minHeight = settings::metrics::kSearchFieldHeight * scale},
      ui::glyph({
          .glyph = "search",
          .glyphSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label3),
      }),
      std::move(input),
      makeLabel(
          (optionCount == 1 ? i18n::tr("settings.expert.count-one") : i18n::tr("settings.expert.count", "count", std::to_string(optionCount))), Style::fontSizeCaption * scale,
          colorSpecFromRole(ColorRole::Label3)
      )
  );
  auto host = ui::column({.align = FlexAlign::Stretch});
  host->addChild(std::move(row));
  return host;
}

std::unique_ptr<Flex> SettingsWindow::buildHeaderRow(
    float scale, const std::string& resetPageScope, std::vector<std::vector<std::string>> resetPagePaths
) {
  const auto clearOverrides = [this](std::vector<std::vector<std::string>> paths) {
    clearSettingOverrides(std::move(paths));
  };
  const auto navButton = [this, scale](std::string glyph, bool enabled, int delta) {
    return ui::button({
        .glyph = std::move(glyph),
        .glyphSize = Style::fontSizeTitle * scale,
        .enabled = enabled,
        .variant = ButtonVariant::Ghost,
        .minWidth = Style::controlHeight * scale,
        .minHeight = Style::controlHeight * scale,
        .padding = Style::spaceXs * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, delta] { navigateHistory(delta); },
        .configure = [](Button& button) { button.setTabStop(false); },
    });
  };

  auto row = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .fill = colorSpecFromRole(ColorRole::Fill1),
      .minHeight = settings::metrics::kTitleBarHeight * scale,
      .fillWidth = true,
      .configure = [scale](Flex& flex) { flex.setPadding(0.0F, Style::spaceSm * scale); },
  });
  const auto windowButton = [&](const char* glyph, std::function<void()> onClick) {
    row->addChild(
        ui::button({
            .glyph = glyph,
            .glyphSize = Tokens::sizeSymbolInline * scale,
            .variant = ButtonVariant::Default,
            .minWidth = Tokens::sizeControlS * scale,
            .minHeight = Tokens::sizeControlS * scale,
            .padding = 0.0F,
            .radius = Tokens::sizeControlS * 0.5F * scale,
            .onClick = std::move(onClick),
            .configure = [](Button& button) { button.setTabStop(false); },
        })
    );
  };
  // The desktop's button layout (Settings › Appearance › Title Bar): close, minimize, maximize leading the header, or
  // minimize, maximize, close ending it.
  const auto windowButtons = [&](bool left) {
    if (left && Style::closeButtonsEnabled()) {
      windowButton("close", [this] { close(); });
    }
    windowButton("minus", [this] { m_surface->setMinimized(); });
    windowButton(m_surface->state().maximized ? "minimize" : "square", [this] {
      m_surface->setMaximized(!m_surface->state().maximized);
    });
    if (!left && Style::closeButtonsEnabled()) {
      windowButton("close", [this] { close(); });
    }
  };
  if (Style::windowButtonsLeft()) {
    windowButtons(true);
  }
  using settings::metrics::SidebarMode;
  const bool stack = m_sidebarMode == SidebarMode::Stack;
  if (stack && !stackShowsPage()) {
    // The page list is the stack's root: nothing to go back to.
  } else if (stack) {
    // Stack mode: back to the page list, as a phone's Settings does.
    row->addChild(ui::button({
        .text = i18n::tr("settings.window.title"),
        .glyph = "chevron-left",
        .fontSize = Style::fontSizeBody * scale,
        .glyphSize = Style::fontSizeTitle * scale,
        .variant = ButtonVariant::Ghost,
        .minHeight = Style::controlHeight * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Style::spaceXs * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this] {
          m_stackShowsPage = false;
          m_searchQuery.clear();
          requestSceneRebuild();
        },
    }));
  } else {
    row->addChild(navButton("chevron-left", m_navIndex > 0, -1));
    row->addChild(navButton("chevron-right", m_navIndex + 1 < m_navHistory.size(), 1));
  }
  if (m_sidebarMode == SidebarMode::Rail || m_sidebarMode == SidebarMode::RailExpanded) {
    const bool expanded = m_sidebarMode == SidebarMode::RailExpanded;
    row->addChild(ui::button({
        .glyph = expanded ? "layout-sidebar-left-collapse" : "layout-sidebar-left-expand",
        .glyphSize = Style::fontSizeTitle * scale,
        .variant = ButtonVariant::Ghost,
        .tooltip = i18n::tr(expanded ? "settings.window.sidebar-collapse" : "settings.window.sidebar-expand"),
        .minWidth = Style::controlHeight * scale,
        .minHeight = Style::controlHeight * scale,
        .padding = Style::spaceXs * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = [this, expanded] {
          m_sidebarMode = expanded ? SidebarMode::Rail : SidebarMode::RailExpanded;
          requestSceneRebuild();
        },
        .configure = [](Button& button) { button.setTabStop(false); },
    }));
  }
  // Below 600 px the title and a centred layout do not fit beside the search field, which takes the free width.
  if (stack) {
    row->addChild(ui::row({.flexGrow = 1.0F}, buildSearchField(scale)));
  } else {
    row->addChild(ui::spacer());
    row->addChild(makeLabel(
        i18n::tr("settings.window.title"), Style::fontSizeTitle * scale, colorSpecFromRole(ColorRole::Label1),
        FontWeight::Bold
    ));
    row->addChild(ui::spacer());
  }

  static const bool translatorMode = SysUtils::isEnvFlagOn("ANDROMEDA_TRANSLATOR") || SysUtils::isEnvFlagOn("NOCTALIA_TRANSLATOR");
  if (translatorMode) {
    row->addChild(makeLabel("en", Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::DangerText)));
    row->addChild(
        ui::toggle({
            .checked = m_forceEnTranslation,
            .scale = scale,
            .onChange = [this](bool value) {
              m_forceEnTranslation = value;
              if (value)
                i18n::Service::instance().setLanguage("en");
              else if (m_config != nullptr)
                i18n::Service::instance().setLanguage(m_config->config().shell.lang);
              requestSceneRebuild();
            },
        })
    );
  }

  // Reset page starts from the ⋮ menu; the title bar only holds the confirmation it asks for.
  if (!resetPagePaths.empty() && m_pendingResetPageScope == resetPageScope) {
    row->addChild(
        ui::button({
            .text = i18n::tr("settings.window.reset-page-confirm"),
            .fontSize = Style::fontSizeCaption * scale,
            .variant = ButtonVariant::Destructive,
            .minHeight = Style::controlHeight * scale,
            .paddingV = Style::spaceXs * scale,
            .paddingH = Style::spaceSm * scale,
            .radius = Style::scaledRadiusMd(scale),
            .onClick = [resetPagePaths = std::move(resetPagePaths), clearOverrides]() mutable {
              clearOverrides(std::move(resetPagePaths));
            },
        })
    );
    row->addChild(
        ui::button({
            .text = i18n::tr("common.actions.cancel"),
            .fontSize = Style::fontSizeCaption * scale,
            .variant = ButtonVariant::Ghost,
            .minHeight = Style::controlHeight * scale,
            .paddingV = Style::spaceXs * scale,
            .paddingH = Style::spaceSm * scale,
            .radius = Style::scaledRadiusMd(scale),
            .onClick = [this]() {
              m_pendingResetPageScope.clear();
              requestContentRebuild(/*refreshRegistry=*/false, /*refreshFilterRow=*/true);
            },
        })
    );
  }

  if (m_sidebarMode == SidebarMode::Rail) {
    row->addChild(ui::row({.width = settings::metrics::kSearchFieldWidth * scale}, buildSearchField(scale)));
  }
  row->addChild(
      ui::button({
          .out = &m_actionsMenuButton,
          .glyph = "more-vertical",
          .glyphSize = Style::fontSizeBody * scale,
          .variant = ButtonVariant::Ghost,
          .minWidth = Style::controlHeight * scale,
          .minHeight = Style::controlHeight * scale,
          .padding = Style::spaceXs * scale,
          .radius = Style::scaledRadiusMd(scale),
          .onClick = [this] { openActionsMenu(); },
          .configure = [](Button& button) { button.setTabStop(false); },
      })
  );
  if (!Style::windowButtonsLeft()) {
    windowButtons(false);
  }
  return row;
}

std::unique_ptr<Flex> SettingsWindow::buildStatusRow(float scale) {
  const auto* legacyIssue = m_config != nullptr && !m_config->legacyConfigIssues().empty()
      ? &m_config->legacyConfigIssues().front()
      : nullptr;
  if (m_statusMessage.empty() && legacyIssue == nullptr) {
    return nullptr;
  }

  const bool transientStatus = !m_statusMessage.empty();
  const bool statusIsError = transientStatus ? m_statusIsError : true;
  const std::string issueDescription = legacyIssue != nullptr
      ? legacyIssue->origin.prefixed(legacyIssue->path + ": " + legacyIssue->message)
      : std::string{};
  const std::string messageText =
      transientStatus ? m_statusMessage : i18n::tr("settings.window.legacy-config-warning", "issue", issueDescription);

  return settings::makeSettingsStatusBanner({
      .message = messageText,
      .error = statusIsError,
      .scrollable = true,
      .scale = scale,
      .onDismiss = transientStatus ? std::function<void()>{[this] {
        clearStatusMessage();
        requestSceneRebuild();
      }}
                                   : std::function<void()>{},
  });
}

void SettingsWindow::applyBackgroundFill(Box& box) const {
  if (!m_glassSidebar) {
    box.setFill(colorSpecFromRole(ColorRole::SolidRegular));
    return;
  }
  box.setFill(Style::windowGlassFill());
}

void SettingsWindow::onGlassChanged() {
  if (!isOpen() || m_config == nullptr) {
    return;
  }
  const bool glassWindow = m_config->config().shell.settingsWindowTranslucent && !Style::reduceTransparency();
  if (glassWindow != m_glassSidebar || m_panelBackground == nullptr) {
    // Glass on or off changes the sidebar, header and card fills: rebuild.
    requestSceneRebuild();
    return;
  }
  // A slider drag sends many values: only the window fill follows, no rebuild.
  applyBackgroundFill(*m_panelBackground);
  requestRedraw();
}

std::unique_ptr<Flex> SettingsWindow::buildBody(
    float scale, const Config& cfg, const std::vector<const settings::SettingsPage*>& pages,
    const std::vector<std::string>& availableBars, const std::string& resetPageScope,
    std::vector<std::vector<std::string>> resetPagePaths
) {
  const auto requestRebuild = [this] { requestSceneRebuild(); };
  const auto createBar = [this](std::string name) { this->createBar(std::move(name)); };
  const auto clearTransientSettingsState = [this]() { this->clearTransientSettingsState(); };

  auto body = ui::row({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  using settings::metrics::SidebarMode;
  const bool rail = m_sidebarMode == SidebarMode::Rail;
  const bool stack = m_sidebarMode == SidebarMode::Stack;
  const bool showPage = !stack || stackShowsPage();
  // The rail and the stack have no room for the search field: it moves into the header (buildHeaderRow).
  std::unique_ptr<Node> sidebarSearch = rail || stack ? nullptr : buildSearchField(scale);

  auto sidebar = settings::buildSettingsSidebar(
      settings::SettingsSidebarContext{
          .pages = pages,
          .availableBars = availableBars,
          .scale = scale,
          .globalSearchActive = !m_searchQuery.empty(),
          .selectedPage = m_selectedSection,
          .selectedBarName = m_selectedBarName,
          .creatingBarName = m_creatingBarName,
          .moreExpanded = m_sidebarMoreExpanded,
          .searchField = std::move(sidebarSearch),
          .compact = rail,
          .fill = !showPage,
          .accountName = sessionDisplayName(),
          .accountAvatarPath = shell::avatarDisplayPath(m_accounts, cfg),
          .renderer = &m_surface->renderTarget().renderer(),
          .sidebarScrollState = m_sidebarScrollState,
          .clearTransientState = clearTransientSettingsState,
          .requestRebuild = requestRebuild,
          .navigate = [this](std::string page, std::string bar) { navigateTo(std::move(page), std::move(bar)); },
          .openAccount = [this] { navigateTo("users"); },
          .createBar = createBar,
          .scrollSidebarNodeIntoView = [this](const Node* node) { scrollSidebarNodeIntoView(node); },
          .outNav = &m_sidebarNav,
          .outScroll = &m_sidebarScrollView,
      }
  );

  if (m_glassSidebar) {
    sidebar->setFill(clearColorSpec());
  }
  // Stack mode shows one pane at a time: the list (filling the window) until a page is picked or a search runs.
  if (stack && showPage) {
    sidebar->setVisible(false);
    sidebar->setParticipatesInLayout(false);
  }
  m_moreIndex = nullptr;
  m_moreIndexScroll = nullptr;
  m_moreIndexRows.clear();
  std::unique_ptr<Flex> moreIndex;
  if (m_expertOpen && m_searchQuery.empty() && showPage) {
    moreIndex = buildMoreIndex(scale);
    if (m_morePlacement == settings::metrics::MorePlacement::InSidebar) {
      sidebar->setVisible(false);
      sidebar->setParticipatesInLayout(false);
    }
  }
  m_sidebarNode = sidebar.get();
  body->addChild(std::move(sidebar));
  if (moreIndex != nullptr) {
    body->addChild(std::move(moreIndex));
  }
  auto outer = ui::column({.align = FlexAlign::Stretch});
  m_headerRow = outer->addChild(buildHeaderRow(scale, resetPageScope, std::move(resetPagePaths)));
  if (!showPage) {
    outer->addChild(std::move(body));
    return outer;
  }

  // On glass the window is one surface: a content fill under the header would cut an L shape around the sidebar.
  auto contentColumn = ui::column(
      {.align = FlexAlign::Stretch,
       .fill = m_glassSidebar ? clearColorSpec() : colorSpecFromRole(ColorRole::Fill1),
       .flexGrow = 1.0F}
  );
  contentColumn->addChild(
      ui::row({
          .out = &m_groupJumpRow,
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .wrap = true,
          .gap = Style::spaceXs * scale,
          .fillWidth = true,
          .configure = [scale](Flex& flex) {
            flex.setPadding(0.0F, settings::metrics::kPagePadding * scale, Style::spaceSm * scale, settings::metrics::kPagePadding * scale);
          },
      })
  );
  if (auto status = buildStatusRow(scale)) {
    auto statusHost = ui::column({.align = FlexAlign::Stretch});
    statusHost->setPadding(0.0F, settings::metrics::kPagePadding * scale, Style::spaceSm * scale, settings::metrics::kPagePadding * scale);
    statusHost->addChild(std::move(status));
    contentColumn->addChild(std::move(statusHost));
  }

  auto scroll = ui::scrollView({
      .out = &m_contentScrollView,
      .state = &m_contentScrollState,
      .contentScale = scale,
      .scrollbarVisible = true,
      .scrollbarAutoHide = true,
      .viewportPaddingH = settings::metrics::kPagePadding * scale,
      .maxContentWidth = settings::metrics::liveContentWidth() * scale,
      .contentAlign = ScrollView::ContentAlign::Centre,
      .viewportPaddingV = Style::spaceXs * scale,
      .flexGrow = 1.0F,
      .onScrollChanged =
          [this](float /*offset*/) {
            dismissOpenSelectDropdown();
            markMoreIndexCurrent();
          },
      .configure =
          [](ScrollView& scrollView) {
            scrollView.clearFill();
            scrollView.clearBorder();
          },
  });

  auto* content = m_contentScrollView->content();
  m_contentContainer = content;
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Stretch);
  content->setGap(Style::spaceLg * scale);
  auto footer = ui::column({.out = &m_pageFooter, .align = FlexAlign::Stretch, .visible = false, .participatesInLayout = false});
  rebuildSettingsContent();

  contentColumn->addChild(std::move(scroll));
  contentColumn->addChild(std::move(footer));
  body->addChild(std::move(contentColumn));
  outer->addChild(std::move(body));
  return outer;
}

void SettingsWindow::refreshSettingsRegistry(const Config& cfg) {
  ensureCompositorSettings();
  ensureEnrollment();
  ensureSensors();
  SettingsProfileWatch phaseProfileWatch;

  const auto env = buildRegistryEnvironment();
  m_biometricPresence = {env.faceAvailable, env.fingerprintAvailable};
  logSettingsProfile("refreshRegistry registryEnvironment", phaseProfileWatch);
  phaseProfileWatch.reset();
  m_settingsRegistry = settings::buildSettingsRegistry(cfg, nullptr, nullptr, env);
  logSettingsProfile("refreshRegistry registry", phaseProfileWatch);
  phaseProfileWatch.reset();

  for (auto& entry : m_settingsRegistry) {
    if (entry.section == settings::SettingsSection::Appearance && entry.path.empty() && entry.group == "theme") {
      if (auto* button = std::get_if<settings::ButtonSetting>(&entry.control)) {
        button->action = [this] { DeferredCall::callLaterIfAlive(m_aliveGuard, [this] { openPaletteInspector(); }); };
      }
    }
  }

  if (m_calendarService != nullptr
      && (m_calendarService->credentialMigrationPending()
          || m_calendarService->credentialState() != calendar::CredentialState::Ready)) {
    std::string descriptionKey = "settings.schema.services.calendar-credentials.description-error";
    switch (m_calendarService->credentialState()) {
    case calendar::CredentialState::Opening:
      descriptionKey = "settings.schema.services.calendar-credentials.description-opening";
      break;
    case calendar::CredentialState::Unavailable:
      descriptionKey = "settings.schema.services.calendar-credentials.description-unavailable";
      break;
    case calendar::CredentialState::Cancelled:
      descriptionKey = "settings.schema.services.calendar-credentials.description-cancelled";
      break;
    case calendar::CredentialState::DeniedOrLocked:
      descriptionKey = "settings.schema.services.calendar-credentials.description-locked";
      break;
    case calendar::CredentialState::BackendError:
    case calendar::CredentialState::Ready:
      break;
    }
    if (m_calendarService->credentialMigrationPending()
        && (m_calendarService->credentialState() == calendar::CredentialState::Opening
            || m_calendarService->credentialState() == calendar::CredentialState::Ready)) {
      descriptionKey = "settings.schema.services.calendar-credentials.description-migration";
    }

    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& entry) {
      return entry.section == settings::SettingsSection::Calendar && entry.group == "general";
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry retry{
        .section = settings::SettingsSection::Calendar,
        .group = "general",
        .title = i18n::tr("settings.schema.services.calendar-credentials.label"),
        .subtitle = i18n::tr(descriptionKey),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.services.calendar-credentials.button"),
                .action = [this] { m_calendarService->retryCredentialMigration(); },
                .glyph = "refresh",
                .variant = ButtonVariant::Secondary,
            },
        .captionAlways = true,
        .searchText = "calendar credentials keyring secret service retry migration unlock",
    };
    m_settingsRegistry.insert(it, std::move(retry));
  }

  if (m_calendarService != nullptr
      && (m_calendarService->cacheMigrationPending()
          || m_calendarService->cachePersistenceState() != CalendarService::CachePersistenceState::Ready)) {
    std::string descriptionKey = "settings.schema.services.calendar-storage.description-error";
    switch (m_calendarService->cachePersistenceState()) {
    case CalendarService::CachePersistenceState::Opening:
      descriptionKey = "settings.schema.services.calendar-storage.description-opening";
      break;
    case CalendarService::CachePersistenceState::Unavailable:
      descriptionKey = "settings.schema.services.calendar-storage.description-unavailable";
      break;
    case CalendarService::CachePersistenceState::Cancelled:
      descriptionKey = "settings.schema.services.calendar-storage.description-cancelled";
      break;
    case CalendarService::CachePersistenceState::DeniedOrLocked:
      descriptionKey = "settings.schema.services.calendar-storage.description-locked";
      break;
    case CalendarService::CachePersistenceState::MissingKey:
      descriptionKey = "settings.schema.services.calendar-storage.description-missing-key";
      break;
    case CalendarService::CachePersistenceState::RecoveryRequired:
      descriptionKey = "settings.schema.services.calendar-storage.description-recovery";
      break;
    case CalendarService::CachePersistenceState::BackendError:
    case CalendarService::CachePersistenceState::Ready:
      break;
    }
    if (m_calendarService->cacheMigrationPending()
        && (m_calendarService->cachePersistenceState() == CalendarService::CachePersistenceState::Opening
            || m_calendarService->cachePersistenceState() == CalendarService::CachePersistenceState::Ready)) {
      descriptionKey = "settings.schema.services.calendar-storage.description-migration";
    }

    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& entry) {
      return entry.section == settings::SettingsSection::Calendar && entry.group == "general";
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry retry{
        .section = settings::SettingsSection::Calendar,
        .group = "general",
        .title = i18n::tr("settings.schema.services.calendar-storage.label"),
        .subtitle = i18n::tr(descriptionKey),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.services.calendar-storage.button"),
                .action = [this] { m_calendarService->retryCachePersistence(); },
                .glyph = "refresh",
                .variant = ButtonVariant::Secondary,
            },
        .captionAlways = true,
        .searchText = "calendar events cache encryption storage keyring retry migration unlock",
        .visibleWhen = [](const Config& config) { return config.calendar.enabled; },
    };
    m_settingsRegistry.insert(it, std::move(retry));
  }

  if (m_clipboardService != nullptr
      && (m_clipboardService->persistenceMigrationPending()
          || m_clipboardService->persistenceState() != ClipboardPersistenceState::Ready)) {
    std::string descriptionKey = "settings.schema.shell.clipboard-storage.description-error";
    switch (m_clipboardService->persistenceState()) {
    case ClipboardPersistenceState::Opening:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-opening";
      break;
    case ClipboardPersistenceState::Unavailable:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-unavailable";
      break;
    case ClipboardPersistenceState::Cancelled:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-cancelled";
      break;
    case ClipboardPersistenceState::DeniedOrLocked:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-locked";
      break;
    case ClipboardPersistenceState::MissingKey:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-missing-key";
      break;
    case ClipboardPersistenceState::RecoveryRequired:
      descriptionKey = "settings.schema.shell.clipboard-storage.description-recovery";
      break;
    case ClipboardPersistenceState::BackendError:
    case ClipboardPersistenceState::Ready:
      break;
    }
    if (m_clipboardService->persistenceMigrationPending()
        && (m_clipboardService->persistenceState() == ClipboardPersistenceState::Opening
            || m_clipboardService->persistenceState() == ClipboardPersistenceState::Ready)) {
      descriptionKey = "settings.schema.shell.clipboard-storage.description-migration";
    }

    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& entry) {
      return entry.section == settings::SettingsSection::Shell && entry.group == "clipboard";
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry retry{
        .section = settings::SettingsSection::Shell,
        .group = "clipboard",
        .title = i18n::tr("settings.schema.shell.clipboard-storage.label"),
        .subtitle = i18n::tr(descriptionKey),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.shell.clipboard-storage.button"),
                .action = [this] { m_clipboardService->retryPersistence(); },
                .glyph = "refresh",
            },
        .captionAlways = true,
        .searchText = "clipboard history encryption keyring secret service retry migration unlock",
        .visibleWhen = [](const Config& config) { return config.shell.clipboardEnabled; },
    };
    m_settingsRegistry.insert(it, std::move(retry));
  }

  if (m_notificationManager != nullptr && !m_notificationManager->historyPersistenceReady()) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& entry) {
      return entry.section == settings::SettingsSection::Notifications && entry.group == "general";
    });
    settings::SettingEntry retry{
        .section = settings::SettingsSection::Notifications,
        .group = "general",
        .title = i18n::tr("settings.schema.notifications.history-storage.label"),
        .subtitle = i18n::tr(
            m_notificationManager->historyNeedsRecovery()
                ? "settings.schema.notifications.history-storage.description-recovery"
                : "settings.schema.notifications.history-storage.description-unavailable"
        ),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.notifications.history-storage.button"),
                .action = [this]() { m_notificationManager->retryHistoryPersistence(); },
                .glyph = "refresh",
            },
        .captionAlways = true,
        .searchText = "notification history encryption keyring secret service retry migration unlock",
    };
    m_settingsRegistry.insert(it, std::move(retry));
  }

  const bool calendarStorageRecovery = m_calendarService != nullptr
      && (m_calendarService->cachePersistenceState() == CalendarService::CachePersistenceState::MissingKey
          || m_calendarService->cachePersistenceState() == CalendarService::CachePersistenceState::RecoveryRequired);
  const bool clipboardStorageRecovery = m_clipboardService != nullptr
      && (m_clipboardService->persistenceState() == ClipboardPersistenceState::MissingKey
          || m_clipboardService->persistenceState() == ClipboardPersistenceState::RecoveryRequired);
  const bool notificationStorageRecovery =
      m_notificationManager != nullptr && m_notificationManager->historyNeedsRecovery();
  if (!calendarStorageRecovery && !clipboardStorageRecovery && !notificationStorageRecovery) {
    m_pendingEncryptedStorageReset = false;
  }

  const auto insertStorageRecovery = [this](settings::SettingsSection section, std::string group) {
    auto it = std::ranges::find_if(m_settingsRegistry, [section, &group](const settings::SettingEntry& entry) {
      return entry.section == section && entry.group == group;
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    const bool pendingConfirmation = m_pendingEncryptedStorageReset;
    settings::SettingEntry recovery{
        .section = section,
        .group = std::move(group),
        .title = i18n::tr("settings.storage-recovery.label"),
        .subtitle = i18n::tr("settings.storage-recovery.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr(
                    pendingConfirmation ? "settings.storage-recovery.button-confirm"
                                        : "settings.storage-recovery.button"
                ),
                .action =
                    [this, pendingConfirmation] {
                      if (!pendingConfirmation) {
                        m_pendingEncryptedStorageReset = true;
                        onExternalOptionsChanged();
                        return;
                      }
                      m_pendingEncryptedStorageReset = false;
                      if (m_resetEncryptedStorage) {
                        m_resetEncryptedStorage();
                      }
                    },
                .glyph = pendingConfirmation ? "warning" : "trash",
                .variant = pendingConfirmation ? ButtonVariant::Destructive : ButtonVariant::Default,
            },
        .searchText = "reset recover encrypted private storage clipboard calendar key",
    };
    m_settingsRegistry.insert(it, std::move(recovery));
  };

  if (calendarStorageRecovery && m_resetEncryptedStorage) {
    insertStorageRecovery(settings::SettingsSection::Calendar, "general");
  }
  if (notificationStorageRecovery && m_resetEncryptedStorage) {
    insertStorageRecovery(settings::SettingsSection::Notifications, "general");
  }
  if (clipboardStorageRecovery && m_resetEncryptedStorage) {
    insertStorageRecovery(settings::SettingsSection::Shell, "clipboard");
  }

  if (m_syncGreeterAppearance && env.greeterSyncAvailable) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Security
          && e.group == "greeter"
          && e.path == std::vector<std::string>{"shell", "greeter_sync", "privilege_command"};
    });
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Security,
        .group = "greeter",
        .title = i18n::tr("settings.schema.shell.sync-greeter.label"),
        .subtitle = i18n::tr("settings.schema.shell.sync-greeter.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.shell.sync-greeter.button"),
                .action = m_syncGreeterAppearance,
                .glyph = {},
            },
        .searchText = "greeter login sync appearance wallpaper colors security",
    };
    auto insertedIt = m_settingsRegistry.insert(it, std::move(btn));
    ++insertedIt;
    settings::SettingEntry toggle{
        .section = settings::SettingsSection::Security,
        .group = "greeter",
        .title = i18n::tr("settings.schema.shell.greeter-sync-auto.label"),
        .subtitle = i18n::tr("settings.schema.shell.greeter-sync-auto.description"),
        .path = {"shell", "greeter_sync", "auto_sync"},
        .control = settings::ToggleSetting{cfg.shell.greeterSync.autoSync},
        .searchText = "greeter sync auto automatic",
    };
    m_settingsRegistry.insert(insertedIt, std::move(toggle));
  }

  if (m_resetLauncherUsage) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Launcher
          && e.group == "history"
          && e.path == std::vector<std::string>{"shell", "launcher", "sort_by_usage"};
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Launcher,
        .group = "history",
        .title = i18n::tr("settings.schema.panels.launcher-reset-usage.label"),
        .subtitle = i18n::tr("settings.schema.panels.launcher-reset-usage.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.panels.launcher-reset-usage.button"),
                .action = m_resetLauncherUsage,
                .glyph = "refresh",
            },
        .searchText = "launcher reset usage recently used launch count history clear",
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  if (m_resetScreenTime) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::System
          && e.group == "screen-time"
          && e.path == std::vector<std::string>{"shell", "screen_time_enabled"};
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry btn{
        .section = settings::SettingsSection::System,
        .group = "screen-time",
        .title = i18n::tr("settings.schema.shell.screen-time-reset.label"),
        .subtitle = i18n::tr("settings.schema.shell.screen-time-reset.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.shell.screen-time-reset.button"),
                .action = m_resetScreenTime,
                .glyph = "refresh",
            },
        .searchText = "screen time reset usage history clear tracking",
        .visibleWhen = [](const Config& c) { return c.shell.screenTimeEnabled; },
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  if (m_openWallpaperPanel) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Wallpaper
          && e.group == "general"
          && e.path == std::vector<std::string>{"wallpaper", "fill_mode"};
    });
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Wallpaper,
        .group = "general",
        .title = i18n::tr("settings.schema.wallpaper.panel.label"),
        .subtitle = i18n::tr("settings.schema.wallpaper.panel.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.wallpaper.panel.button"),
                .action = m_openWallpaperPanel,
                .glyph = "wallpaper-selector"
            },
        .searchText = "wallpaper panel open selector browse",
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  if (m_openDesktopWidgetEditor) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Desktop && e.group == "widgets";
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Desktop,
        .group = "widgets",
        .title = i18n::tr("settings.schema.desktop.widgets-editor.label"),
        .subtitle = i18n::tr("settings.schema.desktop.widgets-editor.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.desktop.widgets-editor.button"),
                .action = m_openDesktopWidgetEditor,
                .glyph = {}
            },
        .searchText = "desktop widgets editor edit",
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  // Faces and fingerprints are managed in Privacy and Security; the Lock Screen page links there.
  {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.path == std::vector<std::string>{"lockscreen", "face_on_request"};
    });
    if (it != m_settingsRegistry.end()) {
      settings::SettingEntry link{
          .section = settings::SettingsSection::Security,
          .group = "unlock",
          .title = i18n::tr("settings.privacy.manage-biometrics"),
          .subtitle = {},
          .path = {},
          .control =
              settings::ButtonSetting{
                  .label = i18n::tr("settings.privacy.manage-biometrics-button"),
                  .action = [this] { navigateTo("privacy"); },
                  .glyph = {}
              },
          .searchText = "face fingerprint enroll add remove manage biometric",
          .visibleWhen = [](const Config& c) { return c.lockscreen.enabled; },
      };
      m_settingsRegistry.insert(it + 1, std::move(link));
    }
  }

  if (m_openLockscreenWidgetEditor) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Security
          && e.group == "lock-screen"
          && e.path == std::vector<std::string>{"lockscreen_widgets", "enabled"};
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Security,
        .group = "~lock",
        .title = i18n::tr("settings.schema.lockscreen.widgets-editor.label"),
        .subtitle = i18n::tr("settings.schema.lockscreen.widgets-editor.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.lockscreen.widgets-editor.button"),
                .action = m_openLockscreenWidgetEditor,
                .glyph = {}
            },
        .searchText = "lockscreen widgets editor edit layout",
        .visibleWhen = [](const Config& c) { return c.lockscreen.enabled; },
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  if (m_config != nullptr) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.section == settings::SettingsSection::Calendar
          && e.group == "calendar-accounts"
          && e.path == std::vector<std::string>{"calendar", "refresh_minutes"};
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    const settings::SettingVisibility calendarOn = [](const Config& c) { return c.calendar.enabled; };
    settings::SettingEntry addBtn{
        .section = settings::SettingsSection::Calendar,
        .group = "calendar-accounts",
        .title = i18n::tr("settings.schema.services.calendar-add.label"),
        .subtitle = i18n::tr("settings.schema.services.calendar-add.description"),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr("settings.schema.services.calendar-add.button"),
                .action = [this] { openCalendarAccountEditor(std::nullopt); },
                .glyph = "plus",
            },
        .searchText = "calendar add account icloud caldav google ics ical subscription vdir vdirsyncer local",
    };
    it = m_settingsRegistry.insert(it, std::move(addBtn));
    ++it;

    for (const CalendarConfig::Account& account : cfg.calendar.accounts) {
      if (account.type != "google" && account.type != "caldav" && account.type != "ics" && account.type != "vdir") {
        continue;
      }
      using Action = CalendarService::AccountStatus::Action;
      const CalendarService::AccountStatus status =
          m_calendarService != nullptr ? m_calendarService->accountStatus(account) : CalendarService::AccountStatus{};
      const std::string subtitle = m_calendarService != nullptr ? m_calendarService->accountStatusText(account)
                                                                : i18n::tr("calendar.sync.not-synced");
      const Action action = status.action;
      settings::SettingEntry btn{
          .section = settings::SettingsSection::Calendar,
          .group = "calendar-accounts",
          .title = account.displayName.empty() ? account.id : account.displayName,
          .subtitle = subtitle,
          .path = {},
          .control =
              settings::ButtonSetting{
                  .label = i18n::tr(
                      action == Action::Retry           ? "settings.schema.services.calendar-edit.button-retry"
                          : action == Action::Reconnect ? "settings.schema.services.calendar-edit.button-reconnect"
                                                        : "settings.schema.services.calendar-edit.button"
                  ),
                  .action =
                      [this, id = account.id, action] {
                        if (action == Action::Retry) {
                          m_calendarService->requestRefresh();
                          return;
                        }
                        openCalendarAccountEditor(id);
                      },
                  .glyph = action == Action::Retry  ? "key"
                      : action == Action::Reconnect ? "brand-google"
                                                    : "edit",
                  .variant = action == Action::Retry ? ButtonVariant::Secondary : ButtonVariant::Default,
              },
          .searchText =
              "calendar account edit connect authorize caldav icloud google password ics ical subscription vdir local "
              + account.id,
          .visibleWhen = calendarOn,
      };
      it = m_settingsRegistry.insert(it, std::move(btn));
      ++it;
    }
  }
  logSettingsProfile("refreshRegistry injectedEntries", phaseProfileWatch);
}

std::vector<std::vector<std::string>> SettingsWindow::currentPageResetPaths() const {
  std::vector<std::vector<std::string>> resetPagePaths;
  if (m_config == nullptr) {
    return resetPagePaths;
  }
  for (const auto& entry : m_settingsRegistry) {
    if (!settings::settingEntryOnPage(entry, m_selectedSection, m_selectedBarName, m_selectedMonitorOverride)) {
      continue;
    }

    const auto appendIfOverridden = [this, &resetPagePaths](const std::vector<std::string>& path) {
      const auto compositorKey = settings::compositorSettingKey(path);
      const bool overridden = compositorKey.has_value()
          ? m_compositorSettings != nullptr && m_compositorSettings->customized(*compositorKey)
          : m_config->hasEffectiveOverride(path);
      if (!path.empty() && overridden && !containsPath(resetPagePaths, path)) {
        resetPagePaths.push_back(path);
      }
    };
    appendIfOverridden(entry.path);
    if (const auto* range = std::get_if<settings::RangeSliderSetting>(&entry.control)) {
      appendIfOverridden(range->highPath);
    }
    if (const auto* select = std::get_if<settings::SelectSetting>(&entry.control)) {
      appendIfOverridden(select->linkedPath);
    }
  }
  return resetPagePaths;
}

bool SettingsWindow::tryPatchSettingsRegistryValue(
    const std::vector<std::string>& path, const ConfigOverrideValue& value
) {
  std::vector<settings::SettingEntry> patchedRegistry = m_settingsRegistry;
  if (!patchSettingsRegistryValue(patchedRegistry, path, value)) {
    return false;
  }
  m_settingsRegistry = std::move(patchedRegistry);
  return true;
}

bool SettingsWindow::tryPatchSettingsRegistryOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides
) {
  std::vector<settings::SettingEntry> patchedRegistry = m_settingsRegistry;
  for (const auto& [path, value] : overrides) {
    if (!patchSettingsRegistryValue(patchedRegistry, path, value)) {
      return false;
    }
  }
  m_settingsRegistry = std::move(patchedRegistry);
  return true;
}

bool SettingsWindow::tryPatchSettingsRegistryResetValues(const std::vector<std::vector<std::string>>& paths) {
  if (m_config == nullptr) {
    return false;
  }

  std::vector<settings::SettingEntry> patchedRegistry = m_settingsRegistry;
  if (!patchSettingsRegistryResetValues(patchedRegistry, m_config->config(), paths)) {
    return false;
  }
  m_settingsRegistry = std::move(patchedRegistry);
  return true;
}

void SettingsWindow::requestResetPageConfirmation() {
  m_pendingResetPageScope = pageScopeKey(m_selectedSection, m_selectedBarName, m_selectedMonitorOverride);
  requestContentRebuild(/*refreshRegistry=*/false, /*refreshFilterRow=*/true);
}

void SettingsWindow::rebuildFilterRow(float scale) {
  if (m_headerRow == nullptr || m_headerRow->parent() == nullptr) {
    return;
  }

  auto* parent = static_cast<Flex*>(m_headerRow->parent());
  const auto& children = parent->children();
  auto it =
      std::ranges::find_if(children, [this](const std::unique_ptr<Node>& child) { return child.get() == m_headerRow; });
  if (it == children.end()) {
    return;
  }

  const auto index = static_cast<std::size_t>(std::distance(children.begin(), it));
  (void)parent->removeChild(m_headerRow);
  const std::string resetPageScope = pageScopeKey(m_selectedSection, m_selectedBarName, m_selectedMonitorOverride);
  m_headerRow = parent->insertChildAt(index, buildHeaderRow(scale, resetPageScope, currentPageResetPaths()));
}

void SettingsWindow::buildScene(std::uint32_t width, std::uint32_t height) {
  uiAssertNotRendering("SettingsWindow::buildScene");
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  SettingsProfileWatch totalProfileWatch;
  SettingsProfileWatch phaseProfileWatch;
  Renderer& renderer = m_surface->renderTarget().renderer();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const float scale = uiScale();
  m_actionsMenuButton = nullptr;
  m_groupJumpRow = nullptr;
  m_contentScrollView = nullptr;
  m_sidebarScrollView = nullptr;
  m_sidebarNav = nullptr;
  m_settingsSearchInput = nullptr;

  const Config fallbackCfg{};
  const Config& cfg = m_config != nullptr ? m_config->config() : fallbackCfg;
  const auto availableBars = settings::barNames(cfg);
  syncSelectedBarState(cfg, availableBars);

  logSettingsProfile("buildScene configSelection", phaseProfileWatch);
  phaseProfileWatch.reset();

  refreshSettingsRegistry(cfg);
  logSettingsProfile("buildScene refreshRegistry", phaseProfileWatch);
  phaseProfileWatch.reset();

  const auto sections = sectionKeys(m_settingsRegistry, m_compositorSettings != nullptr);
  // Compositor pages exist once its settings arrive; a request for one made before then waits for them.
  const bool awaitingCompositor = m_compositorSettings != nullptr && !m_compositorSettings->ready();
  const auto pageVisible = [&](const settings::SettingsPage& page) {
    if (page.sections.empty()) {
      return true;
    }
    return std::ranges::any_of(page.sections, [&](settings::SettingsSection section) {
      return section == settings::SettingsSection::Bar ? !availableBars.empty() : std::ranges::contains(sections, section);
    });
  };
  std::vector<const settings::SettingsPage*> pages;
  for (const auto& page : settings::settingsPages()) {
    if (page.inSidebar && pageVisible(page)) {
      pages.push_back(&page);
    }
  }
  const auto* selectedPage = settings::settingsPageFromId(m_selectedSection);
  const bool selectedUsable =
      selectedPage != nullptr && (!selectedPage->inSidebar || pageVisible(*selectedPage) || awaitingCompositor);
  if (!selectedUsable) {
    m_selectedSection.clear();
  }
  if (m_selectedSection.empty()) {
    m_selectedSection = "appearance";
    m_expertOpen = false;
  }
  if (m_navHistory.empty()) {
    m_navHistory.push_back(NavEntry{.page = m_selectedSection, .bar = m_selectedBarName, .expert = m_expertOpen});
    m_navIndex = 0;
  }

  const std::string resetPageScope = pageScopeKey(m_selectedSection, m_selectedBarName, m_selectedMonitorOverride);
  std::vector<std::vector<std::string>> resetPagePaths = currentPageResetPaths();
  if (m_pendingResetPageScope != resetPageScope) {
    m_pendingResetPageScope.clear();
  }
  logSettingsProfile("buildScene navigationState", phaseProfileWatch);
  phaseProfileWatch.reset();

  dismissOpenSelectDropdown();
  m_modalHost.detach();
  m_inputDispatcher.setSceneRoot(nullptr);
  m_mainContainer = nullptr;
  m_headerRow = nullptr;
  m_panelBackground = nullptr;
  m_sidebarNode = nullptr;
  m_sidebarBlurSent.reset();
  m_contentContainer = nullptr;
  m_pageFooter = nullptr;
  m_sceneRoot = ui::node({});
  m_sceneRoot->setSize(w, h);
  m_sceneRoot->setAnimationManager(&m_animations);
  if (m_surface != nullptr && m_renderContext != nullptr && m_wayland != nullptr) {
    m_selectPopup = std::make_unique<SelectDropdownPopup>(*m_wayland, *m_renderContext);
    m_selectPopup->setShadowConfig(cfg.shell.shadow);
    m_selectPopup->setParent(m_surface.get(), m_wayland->outputId(m_output));
    m_sceneRoot->setPopupContext(m_selectPopup.get());
  }

  m_glassSidebar = cfg.shell.settingsWindowTranslucent && !Style::reduceTransparency();
  settings::g_glassWindow = m_glassSidebar;

  auto bg = ui::box({
      .width = w,
      .height = h,
      .configure = [](Box& box) {
        box.setPanelStyle();
        box.setRadius(0.0F);
        box.setBorder(clearColor(), 0);
        box.setPosition(0.0F, 0.0F);
      },
  });
  applyBackgroundFill(*bg);
  m_panelBackground = static_cast<Box*>(m_sceneRoot->addChild(std::move(bg)));
  logSettingsProfile("buildScene sceneRoot", phaseProfileWatch);
  phaseProfileWatch.reset();

  auto main = buildBody(
      scale, cfg, pages, availableBars, resetPageScope, std::move(resetPagePaths)
  );
  main->setSize(w, h);
  logSettingsProfile("buildScene body", phaseProfileWatch);
  phaseProfileWatch.reset();

  main->setSize(w, h);
  main->layout(renderer);
  syncSidebarBlur();
  logSettingsProfile("buildScene layout", phaseProfileWatch);
  phaseProfileWatch.reset();
  applyPendingContentScrollTarget(Style::spaceMd * scale);
  logSettingsProfile("buildScene scrollTarget", phaseProfileWatch);
  phaseProfileWatch.reset();
  m_mainContainer = static_cast<Flex*>(m_sceneRoot->addChild(std::move(main)));
  m_modalHost.attach(*m_sceneRoot, m_mainContainer, renderer, w, h);

  m_inputDispatcher.setTextInputContext(m_surface.get(), m_wayland->textInputService());
  m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
    m_wayland->setCursorShape(serial, std::to_underlying(shape));
  });
  m_inputDispatcher.setHoverChangeCallback([this](InputArea* /*old*/, InputArea* next) {
    if (m_surface != nullptr) {
      wl_output* output = m_output;
      if (output == nullptr && m_wayland != nullptr) {
        output = m_wayland->outputForSurface(m_surface->wlSurface());
      }
      TooltipManager::instance().onHoverChange(next, m_surface.get(), m_wayland->outputId(output));
    }
  });
  m_inputDispatcher.setFocusChangeCallback([this](InputArea* /*old*/, InputArea* next) {
    if (!m_modalHost.isOpen()) {
      scrollFocusedAreaIntoView(next);
    }
  });
  m_inputDispatcher.setSceneRoot(m_sceneRoot.get());
  m_surface->setSceneRoot(m_sceneRoot.get());
  logSettingsProfile("buildScene input", phaseProfileWatch);
  logSettingsProfile("buildScene total", totalProfileWatch);
  if (noctalia::profiling::enabled()) {
    kLog.info(
        "profile buildScene registrySize={} sections={} selectedSection=\"{}\" size={}x{}", m_settingsRegistry.size(),
        sections.size(), m_selectedSection, width, height
    );
  }
}

std::unique_ptr<Flex> SettingsWindow::buildMoreIndex(float scale) {
  using settings::metrics::MorePlacement;
  const bool inSidebar = m_morePlacement == MorePlacement::InSidebar;
  // Beside the sidebar the index rows span kMoreIndexWidth, after a page-padding gap to the sidebar.
  const float padH = (inSidebar ? settings::metrics::kSidebarPaddingH : 0.0F) * scale;
  const float padStart = inSidebar ? padH : settings::metrics::kPagePadding * scale;
  const float width = inSidebar ? settings::metrics::kSidebarWidth * scale
                                : (settings::metrics::kMoreIndexWidth + settings::metrics::kPagePadding) * scale;
  auto column = ui::column({
      .align = FlexAlign::Stretch,
      .fill = inSidebar && !m_glassSidebar ? colorSpecFromRole(ColorRole::Fill2) : clearColorSpec(),
      .minWidth = width,
      .fillHeight = true,
      .width = width,
      .configure =
          [scale, padH, padStart](Flex& flex) {
            flex.setPadding(settings::metrics::kSidebarPaddingV * scale, padH, 0.0F, padStart);
          },
  });
  if (inSidebar) {
    const auto* page = settings::settingsPageFromId(m_selectedSection);
    column->addChild(ui::button({
        .text = page != nullptr ? i18n::tr(settings::settingsPageLabelKey(*page)) : std::string{},
        .glyph = "chevron-left",
        .fontSize = Style::fontSizeBody * scale,
        .glyphSize = Style::fontSizeBody * scale,
        .contentAlign = ButtonContentAlign::Start,
        .variant = ButtonVariant::Ghost,
        .minHeight = settings::metrics::kSidebarRowHeight * scale,
        .paddingV = 0.0F,
        .paddingH = settings::metrics::kSidebarRowPaddingH * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick =
            [this] { navigateTo(m_selectedSection, m_selectedBarName, false, {}, m_selectedMonitorOverride); },
    }));
  }
  auto scroll = ui::scrollView({
      .out = &m_moreIndexScroll,
      .state = &m_moreIndexScrollState,
      .contentScale = scale,
      .scrollbarVisible = true,
      .scrollbarAutoHide = true,
      .viewportPaddingH = 0.0F,
      .viewportPaddingV = 0.0F,
      .fill = clearColorSpec(),
      .flexGrow = 1.0F,
      .configure =
          [](ScrollView& scrollView) {
            scrollView.clearFill();
            scrollView.clearBorder();
          },
  });
  m_moreIndex = static_cast<Flex*>(scroll->content()->addChild(ui::column({.align = FlexAlign::Stretch})));
  column->addChild(std::move(scroll));
  return column;
}

void SettingsWindow::fillMoreIndex(float scale) {
  while (!m_moreIndex->children().empty()) {
    m_moreIndex->removeChild(m_moreIndex->children().back().get());
  }
  m_moreIndexRows.clear();
  const auto indexRow = [scale](std::string text, std::size_t count, bool dot, bool accent, std::function<void()> onClick) {
    return ui::button({
        .text = std::move(text),
        .fontSize = Style::fontSizeBody * scale,
        .contentAlign = ButtonContentAlign::Start,
        .variant = ButtonVariant::Tab,
        .minHeight = settings::metrics::kSidebarRowHeight * scale,
        .paddingV = 0.0F,
        .paddingH = settings::metrics::kSidebarRowPaddingH * scale,
        .gap = settings::metrics::kSidebarRowGap * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = std::move(onClick),
        .configure =
            [scale, count, dot, accent](Button& button) {
              button.setTabStop(false);
              if (Label* label = button.label(); label != nullptr) {
                label->setFlexGrow(1.0F);
                if (accent) {
                  label->setColor(colorSpecFromRole(ColorRole::Accent));
                }
              }
              const float dotSize = 6.0F * scale;
              button.insertChildAt(
                  0, ui::box({
                         .fill = dot ? colorSpecFromRole(ColorRole::Accent) : clearColorSpec(),
                         .radius = dotSize * 0.5F,
                         .width = dotSize,
                         .height = dotSize,
                     })
              );
              button.addChild(makeLabel(
                  std::to_string(count), Style::fontSizeCaption * scale, colorSpecFromRole(ColorRole::Label2),
                  FontWeight::Normal
              ));
            },
    });
  };
  std::size_t changed = 0;
  for (const auto& group : m_moreGroups) {
    changed += group.changed;
  }
  const bool changedOnly = m_moreFilter == settings::MoreFilter::Changed;
  auto changedRow = indexRow(i18n::tr("settings.expert.changed"), changed, false, true, [this, changedOnly] {
    m_moreFilter = changedOnly ? settings::MoreFilter::All : settings::MoreFilter::Changed;
    m_contentScrollState.offset = 0.0F;
    requestContentRebuild();
  });
  if (changedOnly) {
    changedRow->setCustomPalette(
        settings::selectedRowPalette(settings::selectionStyle().childFill, colorSpecFromRole(ColorRole::Accent))
    );
  }
  m_moreIndex->addChild(std::move(changedRow));
  m_moreIndex->addChild(ui::column(
      {.align = FlexAlign::Stretch, .paddingV = Style::spaceSm * scale, .paddingH = Style::spaceSm * scale},
      ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = settings::metrics::kRowSeparatorThickness * scale})
  ));
  for (const auto& group : m_moreGroups) {
    auto row = indexRow(
        group.label.empty() ? i18n::tr("settings.expert.row") : group.label, group.rows, group.changed > 0, false,
        [this, key = group.key] {
          if (m_moreFilter == settings::MoreFilter::Changed) {
            m_moreFilter = settings::MoreFilter::All;
            m_morePendingJump = key;
            requestContentRebuild();
            return;
          }
          if (const auto it = std::ranges::find(m_moreGroups, key, &settings::MoreGroup::key); it != m_moreGroups.end()) {
            scrollToMoreGroup(*it);
          }
        }
    );
    m_moreIndexRows.push_back(row.get());
    m_moreIndex->addChild(std::move(row));
  }
  if (m_moreCurrent >= m_moreIndexRows.size()) {
    m_moreCurrent = 0;
  }
  if (m_moreFilter == settings::MoreFilter::All) {
    styleMoreIndexRows();
  }
}

void SettingsWindow::markMoreIndexCurrent() {
  if (m_moreIndex == nullptr || m_contentScrollView == nullptr || m_moreFilter == settings::MoreFilter::Changed) {
    return;
  }
  // The current cluster is the last one whose card starts above the top of the view.
  std::size_t current = 0;
  float contentX = 0.0F;
  float contentY = 0.0F;
  Node::absolutePosition(m_contentScrollView->content(), contentX, contentY);
  const float top = m_contentScrollView->scrollOffset() + Tokens::spaceP48 * uiScale();
  for (std::size_t i = 0; i < m_moreGroups.size() && i < m_moreIndexRows.size(); ++i) {
    const Node* card = m_moreGroups[i].card;
    if (card == nullptr) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(card, x, y);
    if (y - contentY <= top) {
      current = i;
    }
  }
  if (current == m_moreCurrent) {
    return;
  }
  m_moreCurrent = current;
  styleMoreIndexRows();
  if (m_moreIndexScroll != nullptr && current < m_moreIndexRows.size()) {
    m_moreIndexScroll->requestScrollIntoView(m_moreIndexRows[current]);
  }
}

void SettingsWindow::styleMoreIndexRows() {
  for (std::size_t i = 0; i < m_moreIndexRows.size(); ++i) {
    m_moreIndexRows[i]->setCustomPalette(settings::selectedRowPalette(
        i == m_moreCurrent ? settings::selectionStyle().childFill : clearColorSpec(),
        colorSpecFromRole(i == m_moreCurrent ? ColorRole::Label1 : ColorRole::Label2)
    ));
  }
}

void SettingsWindow::scrollToMoreGroup(const settings::MoreGroup& group) {
  if (group.card == nullptr || m_contentScrollView == nullptr) {
    return;
  }
  // The card's caption sits above its body: one footnote line and the caption gap.
  scrollNodeToScrollViewTop(
      *m_contentScrollView, *group.card, (Tokens::typeFootnote.line + 2.0F * Style::spaceSm) * uiScale()
  );
}
