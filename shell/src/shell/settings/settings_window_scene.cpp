#include "alerts/battery_warning_monitor.h"
#include "app_catalog/desktop_entry.h"
#include "auth/biometric_enrollment.h"
#include "bar/widget_action.h"
#include "calendar/calendar_service.h"
#include "clipboard/clipboard_service.h"
#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "compositors/settings_writes.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "config/schema/config_schema.h"
#include "config/schema/engine.h"
#include "clipboard/clipboard_settings.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "config/shadow_settings.h"
#include "system/screen_time_settings.h"
#include "config/theme_settings_schema.h"
#include "core/deferred_call.h"
#include "core/input/cursor_shape.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/ui_phase.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/power/power_profiles_service.h"
#include "alerts/battery_settings_schema.h"
#include "dbus/bluetooth/bluetooth_settings_schema.h"
#include "dbus/upower/upower_service.h"
#include "lockscreen/lockscreen_settings.h"
#include "pipewire/audio_settings_schema.h"
#include "system/system_settings_schema.h"
#include "system/brightness_settings_schema.h"
#include "system/location_settings_schema.h"
#include "system/night_light_settings_schema.h"
#include "system/weather_settings_schema.h"
#include "dock/dock_panel.h"
#include "dock/dock_settings_schema.h"
#include "i18n/i18n.h"
#include "idle/idle_settings_schema.h"
#include "calendar/calendar_settings_schema.h"
#include "hooks/hook_settings_schema.h"
#include "control_center/control_center_settings_schema.h"
#include "lockscreen/lockscreen_settings_schema.h"
#include "ipc/ipc_service.h"
#include "notification/notification_manager.h"
#include "notification/notification_settings_schema.h"
#include "picture_text/picture_text_models.h"
#include "pipewire/pipewire_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "scripting/plugins_config.h"
#include "session/session_settings.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "shell/greeter/greeter_sync_settings.h"
#include "lockscreen/lock_wallpaper.h"
#include "shell/lockscreen/lock_thumbnail.h"
#include "shell/hot_corners/hot_corners_settings_schema.h"
#include "shell/osd/osd_settings_schema.h"
#include "shell/osk/osk_settings_schema.h"
#include "shell/profile/avatar_path.h"
#include "shell/settings/android_model.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/proxy_page.h"
#include "shell/settings/settings_alert.h"
#include "shell/settings/settings_away_line.h"
#include "shell/settings/settings_bar_management.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_accessibility.h"
#include "shell/settings/settings_content_android.h"
#include "shell/settings/settings_content_appearance.h"
#include "shell/settings/settings_content_bar.h"
#include "shell/settings/settings_content_common.h"
#include "shell/settings/settings_content_desktop_layout.h"
#include "shell/settings/settings_content_dock.h"
#include "shell/settings/settings_content_launcher.h"
#include "shell/settings/settings_content_lock.h"
#include "shell/settings/settings_content_notifications.h"
#include "shell/settings/settings_content_plugins.h"
#include "shell/settings/settings_content_screenshot.h"
#include "shell/settings/settings_content_windows.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_sidebar.h"
#include "shell/settings/agents_model.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/speaker_tuning.h"
#include "shell/settings/vpn_page.h"
#include "shell/tooltip/tooltip_manager.h"
#include "speech/speech_models.h"
#include "system/dependency_service.h"
#include "system/distro_info.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/control_motion.h"
#include "ui/controls/select_dropdown_popup.h"
#include "ui/controls/window_buttons.h"
#include "ui/palette.h"
#include "ui/scroll_into_view.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "util/sys_utils.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings_schema.h"
#include "wayland/toplevel_surface.h"
#include "widgets/font_family_catalog.h"
#include "widgets/placed_widgets.h"
#include "tokens/search_highlight.h"
#include "tokens/settings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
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

  // The title bar's row. Its search field stands in the middle, or as near as what is beside it allows.
  class HeaderRow : public Flex {
  public:
    void setMiddle(Node* middle) { m_middle = middle; }

  protected:
    void doLayout(Renderer& renderer) override {
      Flex::doLayout(renderer);
      placeMiddle();
    }
    void doArrange(Renderer& renderer, const LayoutRect& rect) override {
      Flex::doArrange(renderer, rect);
      placeMiddle();
    }

  private:
    void placeMiddle() {
      if (m_middle == nullptr) {
        return;
      }
      float low = 0.0F;
      float high = width();
      const float middle = m_middle->x() + m_middle->width() * 0.5F;
      for (const auto& child : children()) {
        if (child.get() == m_middle || !child->participatesInLayout() || child->flexGrow() > 0.0F) {
          continue;
        }
        if (child->x() + child->width() * 0.5F < middle) {
          low = std::max(low, child->x() + child->width() + gap());
        } else {
          high = std::min(high, child->x() - gap());
        }
      }
      const float x = (width() - m_middle->width()) * 0.5F;
      m_middle->setPosition(std::round(std::clamp(x, low, std::max(low, high - m_middle->width()))), m_middle->y());
    }

    Node* m_middle = nullptr;
  };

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
      settings::SettingEntry& entry, const Config& cfg, const std::vector<std::string>& path,
      const ConfigOverrideValue& value
  ) {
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
    // Rows are not read back from the value: the committed config holds them.
    if (auto* sessionActions = std::get_if<settings::SessionPanelActionsSetting>(&entry.control)) {
      if (!std::holds_alternative<OverrideRows>(value)) {
        return false;
      }
      sessionActions->items = sessionSettings(cfg).actions;
      return true;
    }
    if (auto* filters = std::get_if<settings::NotificationFiltersSetting>(&entry.control)) {
      if (!std::holds_alternative<OverrideRows>(value)) {
        return false;
      }
      filters->items = notificationSettings(cfg).filters;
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
      std::vector<settings::SettingEntry>& registry, const Config& cfg, const std::vector<std::string>& path,
      const ConfigOverrideValue& value
  ) {
    if (settingPathMayReshapeRegistry(path)) {
      return false;
    }

    bool patched = false;
    for (auto& entry : registry) {
      if (entry.path != path) {
        continue;
      }
      if (!patchSettingEntryValue(entry, cfg, path, value)) {
        return false;
      }
      patched = true;
    }
    return patched;
  }

  std::optional<toml::table> configSectionTable(const Config& cfg, std::string_view section) {
    namespace schema = andromeda::config::schema;

    if (section == "audio") {
      return schema::writeTable(audioSettings(cfg), audioSettingsSchema());
    }
    if (section == "battery") {
      return schema::writeTable(batterySettings(cfg), batterySettingsSchema());
    }
    if (section == "bluetooth") {
      return schema::writeTable(bluetoothSettings(cfg), bluetoothSettingsSchema());
    }
    if (section == "brightness") {
      return schema::writeTable(brightnessSettings(cfg), brightnessSettingsSchema());
    }
    if (section == "calendar") {
      return schema::writeTable(calendarSettings(cfg), calendarSettingsSchema());
    }
    if (section == "control_center") {
      return schema::writeTable(controlCenterSettings(cfg), controlCenterSettingsSchema());
    }
    if (section == "dock") {
      return schema::writeTable(dockSettings(cfg), dockSettingsSchema());
    }
    if (section == "desktop_widgets") {
      return schema::writeTable(cfg.features.get<DesktopWidgetsConfig>(), widgets::desktopWidgetsSchema());
    }
    if (section == "hooks") {
      return schema::writeTable(hooksSettings(cfg), hooksSettingsSchema());
    }
    if (section == "hot_corners") {
      return schema::writeTable(hotCornersSettings(cfg), hotCornersSettingsSchema());
    }
    if (section == "on_screen_keyboard") {
      return schema::writeTable(onScreenKeyboardSettings(cfg), onScreenKeyboardSettingsSchema());
    }
    if (section == "idle") {
      return schema::writeTable(idleSettings(cfg), idleSettingsSchema());
    }
    if (section == "location") {
      return schema::writeTable(locationSettings(cfg), locationSettingsSchema());
    }
    if (section == "lockscreen") {
      return schema::writeTable(lockscreenSettings(cfg), lockscreenSettingsSchema());
    }
    if (section == "lockscreen_widgets") {
      return schema::writeTable(cfg.features.get<LockscreenWidgetsConfig>(), widgets::lockscreenWidgetsSchema());
    }
    if (section == "nightlight") {
      return schema::writeTable(nightLightSettings(cfg), nightLightSettingsSchema());
    }
    if (section == "notification") {
      return schema::writeTable(notificationSettings(cfg), notificationSettingsSchema());
    }
    if (section == "osd") {
      return schema::writeTable(osdSettings(cfg), osdSettingsSchema());
    }
    if (section == "plugins") {
      return schema::writeTable(cfg.features.get<PluginsConfig>(), scripting::pluginsSchema());
    }
    if (section == "shell") {
      return schema::writeTable(cfg.shell, schema::shellSchema());
    }
    if (section == "system") {
      return schema::writeTable(systemSettings(cfg), systemSettingsSchema());
    }
    if (section == "theme") {
      return schema::writeTable(themeSettings(cfg), themeSettingsSchema());
    }
    if (section == "wallpaper") {
      return schema::writeTable(wallpaperSettings(cfg), wallpaperSettingsSchema());
    }
    if (section == "weather") {
      return schema::writeTable(weatherSettings(cfg), weatherSettingsSchema());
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
      if (!value.has_value() || !patchSettingsRegistryValue(registry, cfg, path, *value)) {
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
  // Until the compositor's first settings the page is shorter; they build it again, with the target in its place.
  if (!m_scrollToPendingContentTarget || (m_compositorSettings != nullptr && !m_compositorPagesShown)) {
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
}

settings::RegistryEnvironment SettingsWindow::buildRegistryEnvironment(bool triggerWallpaperAccent) const {
  settings::RegistryEnvironment env;
  if (m_config != nullptr) {
    env.shellAvatarPath = shell::resolvedAvatarPath(m_accounts, m_config->config());
    env.layoutBarStashed = m_config->hasStash(desktop_layout::kBarStash);
    env.layoutGlassStashed = m_config->hasStash(desktop_layout::kGlassStash);
  }
  if (m_compositorSettings != nullptr && m_compositorSettings->ready()) {
    env.compositorSettings = m_compositorSettings.get();
  }
  if (triggerWallpaperAccent && m_wallpaperAccent) {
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
  if (const PipeWireService* audio = m_audioProvider ? m_audioProvider() : nullptr) {
    env.monoAudio = audio->monoAudio();
    env.setMonoAudio = [provider = m_audioProvider](bool on) {
      if (PipeWireService* service = provider()) {
        service->setMonoAudio(on);
      }
    };
  }
  env.speech = m_speechModels ? m_speechModels() : nullptr;
  env.pictureText = m_pictureTextModels ? m_pictureTextModels() : nullptr;
  if (const PowerProfilesService* profiles = m_powerProfilesProvider ? m_powerProfilesProvider() : nullptr) {
    env.powerProfiles = profiles->profiles();
  }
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
  env.openPage = [window = const_cast<SettingsWindow*>(this)](std::string page, std::string highlight) {
    window->navigateTo(std::move(page), {}, std::move(highlight), {});
  };
  env.greeterSyncAvailable = m_greeterSyncAvailable && m_greeterSyncAvailable();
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
          option.value,
          batteryWarningThresholdForSelector(batterySettings(m_config->config()), m_upower, option.value)
      );
    }
  }
  env.keyboardLayoutNames = m_wayland != nullptr ? m_wayland->keyboardLayoutNames() : std::vector<std::string>{};
  env.availableOutputs = availableOutputs();
  if (m_config != nullptr && m_config->hasEffectiveOverride({"idle", "behavior"})) {
    if (const auto baseline = m_config->configWithoutOverride({"idle", "behavior"}); baseline.has_value()) {
      env.idleBaseline = idleSettings(*baseline).behaviors;
    }
  }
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
    if (settings::findDockMonitorOverride(dockSettings(cfg), m_selectedMonitorOverride) == nullptr) {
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
            // From a widget's gesture this command already targets that widget.
            .argsSpec = handler.command == "settings-open-widget" ? std::string{} : std::string(handler.args),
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
      .part = m_buildPart,
      .selectedBar = selectedBar,
      .selectedMonitorOverride = m_selectedSection == "bar" && selectedMonitorOverride != nullptr
          ? std::string_view(selectedMonitorOverride->match)
          : std::string_view(m_selectedMonitorOverride),
      .detail = m_detail,
      .highlightKey = m_highlightKey,
      .scrollSection = m_scrollSection,
      .batteryDeviceOptions = batteryDeviceOptions(),
      .editingWidgetName = m_editingWidgetName,
      .editingCapsuleGroupId = m_editingCapsuleGroupId,
      .pendingDeleteWidgetSettingPath = m_pendingDeleteWidgetSettingPath,
      .renamingWidgetName = m_renamingWidgetName,
      .pendingGestureKey = m_pendingGestureKey,
      .pendingGestureVerb = m_pendingGestureVerb,
      .actionsExpandedFor = m_actionsExpandedFor,
      .expandedGroupsByPage = m_expandedSettingGroups,
      .actionCatalog = gestureActionCatalog(),
      .openSearchResult = [this](const settings::SettingEntry& entry) { openSearchResult(entry); },
      .openPlace = [this](const settings::SettingsPlace& place) { openPlace(place); },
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
          [this](Flex& row, const ColorSpec& rest) {
            const Color fill = resolveColorSpec(row.fill());
            // Out of nothing the colour stays and only its strength goes.
            Color end = resolveColorSpec(rest);
            if (end.a <= 0.0F) {
              end = withAlpha(fill, 0.0F);
            }
            m_animations.animateTimer(
                0.0F, 1.0F, static_cast<float>(Tokens::componentSearchHighlightHoldMs), Easing::Linear, [](float) {},
                [this, &row, fill, end] {
                  m_animations.animateSpring(
                      1.0F, 0.0F, Style::spring(Tokens::springFadeOut),
                      [&row, fill, end](float v) { row.setFill(fixedColorSpec(lerpColor(end, fill, v))); }, {}, &row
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
      .openNotificationFilterEntryEditor =
          [this](std::size_t entryIndex) { openNotificationFilterEntryEditor(entryIndex); },
      .appIcon = [this](const DesktopEntry& entry, float size) { return appIcon(entry, size); },
      .openWidgetInspectorEditor = [this](
                                       std::vector<std::string> laneListPath, std::string widgetName
                                   ) { openWidgetInspectorEditor(std::move(laneListPath), std::move(widgetName)); },
      .openCapsuleGroupEditor = [this](
                                    std::vector<std::string> laneListPath, std::string groupId
                                ) { openCapsuleGroupEditor(std::move(laneListPath), std::move(groupId)); },
      .registerSessionActionSummaryLabel =
          [this](std::size_t index, Label* label) {
            if (index >= m_sessionActionSummaryLabels.size()) {
              m_sessionActionSummaryLabels.resize(index + 1, nullptr);
            }
            m_sessionActionSummaryLabels[index] = label;
          },
      .bindSessionActionsEditState = [this](
                                         std::shared_ptr<std::vector<SessionAction>> state
                                     ) { m_sessionActionsEditState = std::move(state); },
      .closeHostedEditor = {},
      .confirmDelete =
          [this](std::string title, std::string body, std::string action, std::function<void()> onConfirm) {
            showDeleteAlert(std::move(title), std::move(body), std::move(action), std::move(onConfirm));
          },
      .supportsTaskbarWorkspaceGrouping = m_platform != nullptr && m_platform->supportsTaskbarWorkspaceGrouping(),
  };
}

void SettingsWindow::syncSessionActionInlineSummary(std::size_t index, const SessionAction& row) {
  if (index >= m_sessionActionSummaryLabels.size()) {
    return;
  }
  Label* label = m_sessionActionSummaryLabels[index];
  if (label == nullptr) {
    return;
  }
  label->setText(settings::sessionActionDisplayTitle(row));
}

bool SettingsWindow::pageHasPart(std::string_view part) const {
  return settings::settingsPageHasPart(m_selectedSection, part);
}

bool SettingsWindow::partVisible(const settings::SettingsPart& part) const {
  if (part.id == "android") {
    return AndroidModel::available();
  }
  return part.sections.empty() || std::ranges::any_of(part.sections, [this](settings::SettingsSection section) {
           return section == settings::SettingsSection::Bar ? m_config != nullptr && !bars(m_config->config()).empty()
                                                            : std::ranges::contains(m_sections, section);
         });
}

void SettingsWindow::releaseHiddenParts() {
  if (!pageHasPart("wifi")) {
    m_wifiSearch.stop();
  }
  if (!pageHasPart("bluetooth")) {
    m_bluetoothSearch.stop();
  }
  if (!pageHasPart("services")) {
    m_servicesRequested = false;
  }
  if (!pageHasPart("changes")) {
    m_defaultsRegistry.clear();
  }
  if (!pageHasPart("date-time")) {
    m_timeDateService.reset();
  }
  if (!pageHasPart("default-apps") && m_mimeAppsWatchId >= 0) {
    m_fileWatcher->unwatch(std::exchange(m_mimeAppsWatchId, -1));
  }
  if (!pageHasPart("displays") && !pageHasPart("games") && !displaysInUse()) {
    m_outputManagement.reset();
    m_mirrorControl.reset();
    m_displayEdits.clear();
    m_displayBaseline.clear();
  }
  if (!pageHasPart("keyboard")) {
    if (m_compositorSettings != nullptr && m_compositorSettings->capturing()) {
      m_compositorSettings->cancelCapture();
    }
    m_recordingShortcutRow.clear();
  }
  if (!pageHasPart("language")) {
    m_localeService.reset();
  }
  if (!pageHasPart("keyboard") && !pageHasPart("mouse") && !pageHasPart("language")) {
    m_xkbCatalog.reset();
  }
  if (!pageHasPart("network") && m_vpnPage != nullptr) {
    m_vpnPage->hide();
  }
  if (!pageHasPart("network") && m_proxyPage != nullptr) {
    m_proxyPage->hide();
  }
  if (!pageHasPart("agents") && m_agents != nullptr) {
    m_agents->hide();
  }
  if (!pageHasPart("problems")) {
    m_crashRecords.reset();
  }
  if (!pageHasPart("software-update")) {
    m_softwareUpdateRead = false;
    m_softwareUpdateDetails.clear();
  }
  if (!pageHasPart("sound") && m_speakerTuning != nullptr) {
    m_speakerTuning->leave();
  }
  if (!pageHasPart("about")) {
    m_hostnameProxy.reset();
    m_aboutRequested = false;
  }
  if (!pageHasPart("privacy")) {
    leavePrivacy();
  }
  if (!pageHasPart("sign-in")) {
    leaveSignIn();
  }
}

std::optional<SettingsWindow::PageSwitch> SettingsWindow::pageSwitch() {
  if (m_selectedSection == "wifi") {
    INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr;
    if (network == nullptr || !network->available()) {
      return std::nullopt;
    }
    return PageSwitch{
        .name = i18n::tr("settings.window.on"),
        .on = network->wirelessWanted(),
        .set = [network](bool on) { network->setWirelessEnabled(on); },
    };
  }
  if (m_selectedSection == "bluetooth") {
    BluetoothService* bluetooth = m_bluetoothProvider ? m_bluetoothProvider() : nullptr;
    if (bluetooth == nullptr || !bluetooth->state().adapterPresent) {
      return std::nullopt;
    }
    return PageSwitch{
        .name = i18n::tr("settings.window.on"),
        .on = bluetooth->powerWanted(),
        .set = [bluetooth](bool on) { bluetooth->setPowered(on); },
    };
  }
  for (const auto& entry : m_settingsRegistry) {
    const std::string key = settings::settingRowKey(entry);
    const bool lock = m_selectedSection == "lock-screen" && key == "lockscreen.enabled";
    if ((lock
         || (m_selectedSection == "desktop-dock" && key == "dock.enabled")
         || (m_selectedSection == "bar" && key == "bar.enabled")
         || (m_selectedSection == "notifications" && key == "notification.enable_daemon"))
        && settings::settingEntryOnPage(entry, m_selectedSection, m_selectedBarName, m_selectedMonitorOverride)) {
      return PageSwitch{
          .name = i18n::tr(lock ? "settings.window.on" : "settings.window.shown"),
          .on = std::get<settings::ToggleSetting>(entry.control).checked,
          .set = [this, path = entry.path](bool on) { setSettingOverride(path, on); },
      };
    }
  }
  return std::nullopt;
}

void SettingsWindow::addPageTitle(float scale) {
  auto row = ui::row({
      .align = FlexAlign::Center,
      .gap = Style::spaceSm * scale,
      .minHeight = Tokens::sizeRow * scale,
      .fillWidth = true,
  });
  const bool android = settings::android_page::owns(m_detail) && m_config != nullptr;
  if (android) {
    if (auto icon = settings::androidTitleIcon(androidContext(scale)); icon != nullptr) {
      row->addChild(std::move(icon));
    }
  }
  row->addChild(makeLabel(
      pageTitle(), Tokens::typeTitle1.size * scale, colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold
  ));
  if (const auto shown = pageSwitch(); shown.has_value() && m_detail.empty()) {
    row->addChild(ui::spacer());
    row->addChild(
        makeLabel(shown->name, Style::fontSizeBody * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Medium)
    );
    row->addChild(ui::toggle({.checked = shown->on, .scale = scale, .onChange = shown->set}));
  }
  // The rest of how the desktop looks is one page over.
  if (m_selectedSection == "appearance" && m_detail.empty()) {
    const std::string name = i18n::tr("settings.appearance-page.desktop-layout");
    row->addChild(ui::spacer());
    row->addChild(settings::group::more(name, name, scale, [this] { navigateTo("desktop-layout"); }));
  }
  if (android) {
    if (auto actions = settings::androidTitleActions(androidContext(scale)); actions != nullptr) {
      row->addChild(ui::spacer());
      row->addChild(std::move(actions));
    }
  }
  m_contentContainer->addChild(std::move(row));
}

void SettingsWindow::addDockContent(
    float scale, const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "desktop-dock" || m_config == nullptr) {
    return;
  }
  const Config& cfg = m_config->config();
  const DockSettings& dock = dockSettings(cfg);
  settings::SettingsDockContext ctx{.scale = scale, .rows = {}, .dock = dock};
  for (const auto& entry : m_settingsRegistry) {
    if (settings::settingEntryOnPart(entry, m_buildPart, {}, m_selectedMonitorOverride)
        && (!entry.visibleWhen || entry.visibleWhen(cfg))) {
      ctx.rows.push_back(&entry);
    }
  }
  if (const auto* override = settings::findDockMonitorOverride(dock, m_selectedMonitorOverride);
      override != nullptr) {
    ctx.dock = resolveDockMonitorOverride(dock, *override);
  }
  const BarConfig* panel = dock_panel::barShowing(ctx.dock, bars(cfg));
  ctx.inPanel = panel != nullptr;
  if (panel == nullptr) {
    const auto it = std::ranges::find_if(bars(cfg), dock_panel::canHold);
    panel = it != bars(cfg).end() ? &*it : nullptr;
  }
  ctx.panelAtTop = panel != nullptr && panel->position == "top";
  settings::SettingsControlFactory factory(contentContext());
  ctx.factory = &factory;
  ctx.renderer = &m_surface->renderTarget().renderer();
  ctx.wallpaper = pictureWallpaper();
  ctx.appIcon = [this](const DesktopEntry& entry, float size) { return appIcon(entry, size); };
  ctx.screens = settings::dockScreens(dock, availableOutputs().size());
  ctx.screen = m_selectedMonitorOverride;
  ctx.selectScreen = [this](std::string table) {
    m_selectedMonitorOverride = std::move(table);
    m_contentScrollState.offset = 0.0F;
    requestSceneRebuild();
  };
  ctx.addScreen = [this] { openMonitorOverrideCreateDialog(std::nullopt); };
  const std::string screen =
      settings::findDockMonitorOverride(dockSettings(cfg), m_selectedMonitorOverride) != nullptr ? m_selectedMonitorOverride
                                                                                        : std::string{};
  ctx.pinnedPath = screen.empty() ? std::vector<std::string>{"dock", "pinned"}
                                  : std::vector<std::string>{"dock", "monitor", screen, "pinned"};
  ctx.pinned = [this, screen] {
    const DockSettings& dock = dockSettings(m_config->config());
    const auto* override = settings::findDockMonitorOverride(dock, screen);
    return override != nullptr ? resolveDockMonitorOverride(dock, *override).pinned : dock.pinned;
  };
  ctx.page = &m_dockPage;
  ctx.highlight = m_highlightKey;
  ctx.rebuild = [this] { requestContentRebuild(); };
  ctx.openBar = [this] { navigateTo("bar"); };
  settings::addSettingsDock(*m_contentContainer, ctx);
}

bool SettingsWindow::lockVideoBroken(const std::string& file) {
  if (lock_wallpaper::liveType(file) != "video") {
    return false;
  }
  if (file != m_lockVideoFile) {
    m_lockVideoFile = file;
    m_lockVideoBroken = false;
    const auto redraw = [this, alive = std::weak_ptr<void>(m_aliveGuard), file] {
      if (!alive.expired() && m_lockVideoFile == file && isOpen()) {
        requestContentRebuild();
      }
    };
    // The still for the preview, and whether this machine can decode the video at all.
    lock_thumbnail::request(file, redraw);
    lock_thumbnail::checkDecoder(
        file, [this, alive = std::weak_ptr<void>(m_aliveGuard), file, redraw](lock_thumbnail::Decoder decoder) {
          if (!alive.expired() && m_lockVideoFile == file && decoder == lock_thumbnail::Decoder::Unknown) {
            m_lockVideoBroken = true;
            redraw();
          }
        }
    );
  }
  return m_lockVideoBroken;
}

void SettingsWindow::addLockContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "lock-screen" || m_config == nullptr) {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::SettingsLockContext ctx{
      .rows = shownRows(),
      .factory = &factory,
      .renderer = &m_surface->renderTarget().renderer(),
      .wallpaper = pictureWallpaper(),
      .lock = lockscreenSettings(m_config->config()),
      .parts = openParts(),
      .animations = &m_animations,
      .h24 = formatIs24Hour(localeSettings(m_config->config()).timeFormat),
      .videoBroken = lockVideoBroken(lockscreenSettings(m_config->config()).wallpaper),
  };
  for (const auto* row : ctx.rows) {
    if (row->path.empty() && row->group == "~lock") {
      ctx.edit = row;
    }
  }
  ctx.openUnlock = [this] { navigateTo("sign-in"); };
  const bool onBattery = m_upower != nullptr && m_upower->state().onBattery;
  ctx.locks = settings::locksText(
      awayTimes(onBattery ? settings::idle_times::Source::Battery : settings::idle_times::Source::Ac)
  );
  ctx.openTimes = [this] { navigateTo("power", {}, "idle.behavior.lock"); };
  ctx.openWallpaper = m_openLockWallpaper;
  settings::addSettingsLock(*m_contentContainer, ctx);
}

void SettingsWindow::addBarContent(
    const std::function<settings::SettingsContentContext()>& contentContext,
    settings::SettingsBarManagementContext management
) {
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsBar(
      *m_contentContainer,
      settings::SettingsBarContext{
          .rows = shownRows(),
          .factory = &factory,
          .management = std::move(management),
          .more = &m_barMore,
          .rebuild = [this] { requestContentRebuild(); },
          .renderer = &m_surface->renderTarget().renderer(),
          .removed = &m_barRemoval,
      }
  );
}

void SettingsWindow::addLauncherContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "launcher") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  std::vector<const DesktopEntry*> listed;
  const auto entries = desktopEntriesSnapshot();
  for (const auto& entry : *entries) {
    if (!entry.noDisplay && !entry.hidden && !entry.icon.empty()) {
      listed.push_back(&entry);
    }
  }
  std::ranges::sort(listed, {}, &DesktopEntry::nameLower);
  std::vector<settings::SettingsLauncherContext::App> apps;
  for (const DesktopEntry* entry : listed | std::views::take(8)) {
    apps.push_back({.name = entry->name, .icon = [this, entries, entry](float size) { return appIcon(*entry, size); }});
  }
  settings::addSettingsLauncher(
      *m_contentContainer,
      settings::SettingsLauncherContext{
          .apps = std::move(apps),
          .rows = shownRows(),
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .parts = openParts(),
      }
  );
}

void SettingsWindow::addDesktopLayoutContent(
    const std::function<settings::SettingsContentContext()>& contentContext
) {
  if (m_buildPart != "desktop-layout" || m_config == nullptr) {
    return;
  }
  const Config& cfg = m_config->config();
  settings::SettingsControlFactory factory(contentContext());
  settings::SettingsDesktopLayoutContext ctx{
      .rows = {},
      .factory = &factory,
      .renderer = &m_surface->renderTarget().renderer(),
      .wallpaper = pictureWallpaper(),
      .dockApps = dockSettings(cfg).pinned.size(),
      .open =
          [this](std::string page, std::string highlight) {
            navigateTo(std::move(page), {}, std::move(highlight));
          },
  };
  for (const auto& entry : m_settingsRegistry) {
    const bool shown = std::ranges::any_of(
        std::array<std::string_view, 4>{"desktop-layout", "bar", "desktop-dock", "windows"},
        [&](std::string_view part) {
          return settings::settingEntryOnPart(entry, part, m_selectedBarName, {});
        }
    );
    if (shown && (!entry.visibleWhen || entry.visibleWhen(cfg))) {
      ctx.rows.push_back(&entry);
    }
  }
  if (const BarConfig* bar = settings::findBar(cfg, m_selectedBarName); bar != nullptr) {
    ctx.barItems = settings::shownWidgetCount(*bar);
  }
  settings::addSettingsDesktopLayout(*m_contentContainer, ctx);
}

settings::OpenPart SettingsWindow::openParts() {
  return {
      .open = &m_openPart,
      .highlight = m_highlightKey,
      .rebuild = [this] {
        m_highlightKey.clear();
        requestContentRebuild();
      },
  };
}

void SettingsWindow::addWindowsContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "windows") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsWindows(
      *m_contentContainer,
      settings::SettingsWindowsContext{
          .rows = shownRows(),
          .factory = &factory,
          .renderer = &m_surface->renderTarget().renderer(),
          .wallpaper = pictureWallpaper(),
          .parts = openParts(),
      }
  );
}

void SettingsWindow::addNotificationsContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "notifications") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::SettingsNotificationsContext ctx{
      .rows = shownRows(),
      .factory = &factory,
      .detail = m_detail,
      .parts = openParts(),
      .openPage = [this](std::string page) { navigateTo(std::move(page)); },
  };
  if (NotificationManager* manager = m_notificationManager; manager != nullptr) {
    m_shownFocusRevision = manager->doNotDisturbRevision();
    const auto& active = manager->focus().active();
    ctx.focusOn = manager->doNotDisturb() && active.has_value() ? active->focusId : std::string{};
    ctx.setFocus = [this, manager](const std::string& id) {
      if (id.empty()) {
        manager->endFocus();
      } else {
        (void)manager->startFocus(id, std::nullopt, "user");
      }
      requestContentRebuild();
    };
  }
  settings::addSettingsNotifications(*m_contentContainer, std::move(ctx));
}

void SettingsWindow::onNotificationStateChanged() {
  if (isOpen()
      && pageHasPart("notifications")
      && m_notificationManager != nullptr
      && m_notificationManager->doNotDisturbRevision() != m_shownFocusRevision) {
    requestContentRebuild();
  }
}

void SettingsWindow::addAccessibilityContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "accessibility") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  const auto textSize = std::ranges::find(
      m_settingsRegistry, std::vector<std::string>{"accessibility", "text_scale"}, &settings::SettingEntry::path
  );
  settings::addSettingsAccessibility(
      *m_contentContainer,
      settings::SettingsAccessibilityContext{
          .rows = shownRows(),
          .textSize = textSize != m_settingsRegistry.end() ? &*textSize : nullptr,
          .factory = &factory,
          .pointerSize =
              m_compositorSettings != nullptr ? m_compositorSettings->value("input.cursor.size") : std::string{},
          .setPointerSize = [this](const std::string& px) { setCompositorSetting("input.cursor.size", px); },
          .parts = openParts(),
          .door = &m_accessDoor,
      }
  );
}

void SettingsWindow::addScreenshotContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "screenshot") {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::addSettingsScreenshot(*m_contentContainer, shownRows(), factory);
}

std::vector<const settings::SettingEntry*> SettingsWindow::shownRows() const {
  std::vector<const settings::SettingEntry*> rows;
  for (const auto& entry : m_settingsRegistry) {
    if (settings::settingEntryOnPart(entry, m_buildPart, m_selectedBarName, m_selectedMonitorOverride)
        && (!entry.visibleWhen || (m_config != nullptr && entry.visibleWhen(m_config->config())))) {
      rows.push_back(&entry);
    }
  }
  return rows;
}

std::string SettingsWindow::pictureWallpaper() const {
  std::string path = m_config != nullptr ? wallpaperChoices(*m_config).getWallpaperPath({}) : std::string{};
  return path.starts_with("color:") ? std::string{} : path;
}

void SettingsWindow::addAppearanceContent(const std::function<settings::SettingsContentContext()>& contentContext) {
  if (m_buildPart != "appearance" || m_config == nullptr) {
    return;
  }
  settings::SettingsControlFactory factory(contentContext());
  settings::SettingsAppearanceContext ctx{
      .rows = shownRows(),
      .factory = &factory,
      .renderer = &m_surface->renderTarget().renderer(),
      .wallpaper = pictureWallpaper(),
      .parts = openParts(),
  };
  settings::addSettingsAppearance(*m_contentContainer, ctx);
}

void SettingsWindow::addPartHeading(const settings::SettingsPart& part, float scale) {
  auto row = ui::row({.align = FlexAlign::End, .minHeight = Tokens::sizeRow * scale, .fillWidth = true});
  row->addChild(makeLabel(
      i18n::tr(settings::settingsPartLabelKey(part)), Tokens::typeTitle3.size * scale,
      colorSpecFromRole(ColorRole::Label1), FontWeight::SemiBold
  ));
  Node* heading = m_contentContainer->addChild(std::move(row));
  if (m_scrollSection == part.id) {
    m_pendingContentScrollTarget = heading;
    m_scrollToPendingContentTarget = true;
  }
}

void SettingsWindow::rebuildSettingsContent() {
  uiAssertNotRendering("SettingsWindow::rebuildSettingsContent");
  if (m_contentContainer == nullptr) {
    return;
  }
  syncPageHolds();
  if (SpeechModels* models = m_speechModels ? m_speechModels() : nullptr) {
    models->setWatched(m_selectedSection == "accessibility");
  }
  if (PictureTextModels* models = m_pictureTextModels ? m_pictureTextModels() : nullptr) {
    models->setWatched(m_selectedSection == "apps-tools"); // under its screenshots
  }
  SettingsProfileWatch totalProfileWatch;
  SettingsProfileWatch phaseProfileWatch;

  m_pendingContentScrollTarget = nullptr;
  // Every pointer into the content goes before the content does, whatever is built next: a search builds no page.
  forgetHome();
  m_displayConfirmLabel = nullptr;
  m_displayBrightness = nullptr;
  m_soundOutputSlider = nullptr;
  m_soundInputSlider = nullptr;
  m_soundProgramSliders.clear();
  m_sessionActionSummaryLabels.clear();
  m_sessionActionsEditState.reset();
  ControlMotion controlMotion;
  controlMotion.capture(*m_contentContainer);
  releaseHostedContent(m_searchQuery.empty() && m_selectedSection == "wifi");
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
    selectedDockMonitorOverride = settings::findDockMonitorOverride(dockSettings(cfg), m_selectedMonitorOverride);
  }

  logSettingsProfile("rebuildContent setup", phaseProfileWatch);
  phaseProfileWatch.reset();

  const bool detailOpen = m_searchQuery.empty() && !m_detail.empty();
  const bool pageRows = m_searchQuery.empty() && !detailOpen;

  if (!m_searchQuery.empty()) {
    if (m_agents != nullptr) {
      m_agents->hide();
    }
    m_contentContainer->addChild(makeLabel(
        i18n::tr("settings.window.search-results"), Style::fontSizeHeader * scale, colorSpecFromRole(ColorRole::Label1),
        FontWeight::Bold
    ));
  } else {
    releaseHiddenParts();
  }
  if (m_searchQuery.empty() && m_selectedSection == settings::kSettingsHome) {
    addHomeContent(scale);
    settings::SettingsControlFactory::bindRowClicks(*m_contentContainer);
    return;
  }
  const auto content = [&] { return makeContentContext(cfg, selectedBar, selectedMonitorOverride); };
  std::size_t visibleEntries = 0;
  if (!m_searchQuery.empty()) {
    visibleEntries = settings::addSettingsContentSections(*m_contentContainer, m_settingsRegistry, content());
  } else {
    addPageTitle(scale);
  }
  const auto parts = m_searchQuery.empty() ? settings::settingsPartsOf(m_selectedSection)
                                           : std::vector<const settings::SettingsPart*>{};
  Flex* partRows = nullptr;
  for (const settings::SettingsPart* part : parts) {
    if (!partVisible(*part) && parts.size() > 1) {
      continue;
    }
    m_buildPart = part->id;
    const bool fromRow = pageRows && !part->rowGlyph.empty();
    if (fromRow && !addPartRow(*part, partRows, scale)) {
      continue;
    }
    // Users and password names its own groups, and its two parts interleave.
    if (pageRows && !fromRow && parts.size() > 1 && m_selectedSection != "users-password"
        && m_selectedSection != "date-language") {
      addPartHeading(*part, scale);
    }
    if (pageRows) {
      settings::SettingsBarManagementContext management{
          .config = cfg,
          .configService = m_config,
          .scale = scale,
          .searchQuery = m_searchQuery,
          .part = m_buildPart,
          .selectedBar = selectedBar,
          .selectedMonitorOverride = selectedMonitorOverride,
          .selectedDockMonitorOverride = selectedDockMonitorOverride,
          .renamingBarName = m_renamingBarName,
          .renamingMonitorOverrideBarName = m_renamingMonitorOverrideBarName,
          .renamingMonitorOverrideMatch = m_renamingMonitorOverrideMatch,
          .renamingDockMonitorOverride = m_renamingDockMonitorOverride,
          .barNames = settings::barNames(cfg),
          .creatingBarName = m_creatingBarName,
          .selectBar = [this](std::string name) { navigateTo("bar", std::move(name)); },
          .createBar = [this](std::string name) { createBar(std::move(name)); },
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
      };
      if (part->id == "bar") {
        addBarContent(content, std::move(management));
      } else {
        settings::addSettingsBarManagement(*m_contentContainer, std::move(management));
      }
    }
    if (pageRows) {
      addDisplaysContent(scale, content);
      addDesktopLayoutContent(content);
      addAppearanceContent(content);
      addLockContent(content);
      addLoginScreenContent(scale);
      addDockContent(scale, content);
      addLauncherContent(content);
      addGamesContent(scale, content);
      addWindowsContent(content);
      addScreenshotContent(content);
      addAccessibilityContent(content);
      addDateTimeContent(scale, content);
    }
    // Hand-built parts lead with their hero card; the part's registry rows follow.
    if (pageRows || detailOpen) {
      addNotificationsContent(content);
      addWifiContent(scale);
      addBluetoothContent(scale, content);
      addNetworkContent(scale, content);
      addPrintersContent(scale);
      addSoundContent(scale, content);
      addPrivacyContent(scale, content);
      addUsersContent(scale, content);
      addPowerContent(scale, content);
      addWallpaperContent(content);
      addAboutContent(scale);
      addAutomationContent(scale);
      addServicesContent(scale, content);
      addAndroidContent(scale);
      addAgentsContent(scale);
      if (detailOpen) {
        addWorkspacesContent(scale);
      }
      addProblemsContent(scale, content);
      addChangesContent(scale);
      addSoftwareUpdateContent(scale);
      addSupportContent(scale);
      addSetupContent(scale);
    }
    const bool detailRows = std::ranges::contains(m_settingsRegistry, m_detail, &settings::SettingEntry::detail);
    if (!detailOpen || detailRows) {
      visibleEntries += settings::addSettingsContentSections(*m_contentContainer, m_settingsRegistry, content());
    }

    if (pageRows) {
      addInputContent(scale, content);
      addShortcutsContent(scale, content);
      addLanguageContent(scale, content);
      addDefaultAppsContent(scale);
      addDevicesContent(scale);
      addWindowRulesContent(scale);
    }

    if (pageRows && m_buildPart == "plugins" && m_pluginManager != nullptr) {
      refreshPluginListIfNeeded();
      settings::addSettingsPlugins(
          *m_contentContainer,
          settings::SettingsPluginsContext{
              .scale = scale,
              .part = m_buildPart,
              .plugins = m_pluginList,
              .sources = cfg.features.get<PluginsConfig>().sources,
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
              .autoUpdateMode = cfg.features.get<PluginsConfig>().autoUpdate,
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
  }
  m_buildPart = {};
  logSettingsProfile("rebuildContent parts", phaseProfileWatch);
  phaseProfileWatch.reset();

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
  if (pageRows) {
    addResetPageRow(scale);
  }
  settings::SettingsControlFactory::bindRowClicks(*m_contentContainer);
  if ((pageRows || settings::android_page::owns(m_detail)) && (m_highlightKey.starts_with("place:") || m_highlightKey.starts_with("andromeda.input."))) {
    highlightPlace(content());
  }
  controlMotion.resume(*m_contentContainer);
  logSettingsProfile("rebuildContent plugins", phaseProfileWatch);
  logSettingsProfile("rebuildContent total", totalProfileWatch);
  if (noctalia::profiling::enabled()) {
    kLog.info(
        "profile rebuildContent visibleEntries={} registrySize={} selectedSection=\"{}\" searchActive={}",
        visibleEntries, m_settingsRegistry.size(), m_selectedSection, !m_searchQuery.empty()
    );
  }
}

std::string SettingsWindow::resetPageScope() const {
  return pageScopeKey(m_selectedSection, m_selectedBarName, m_selectedMonitorOverride);
}

void SettingsWindow::scrollNodeToView(const Node& node) {
  if (m_contentScrollView != nullptr) {
    scrollNodeIntoScrollView(*m_contentScrollView, &m_contentScrollState, node, Style::spaceMd * uiScale());
  }
}

std::unique_ptr<Flex> SettingsWindow::buildSearchField(float scale, float height) {
  Input* searchInputPtr = nullptr;
  auto input = ui::input({
      .out = &searchInputPtr,
      .value = m_searchQuery,
      .placeholder = i18n::tr("settings.window.search-placeholder"),
      .fontSize = Style::fontSizeBody * scale,
      .controlHeight = height * scale,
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
          // Toggling between empty/non-empty changes the header and the page, and recreates the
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
      .onSubmit = [this](const std::string&) { openFirstSearchResult(); },
  });
  m_settingsSearchInput = searchInputPtr;
  if (searchInputPtr != nullptr && searchInputPtr->inputArea() != nullptr) {
    searchInputPtr->inputArea()->setTabFocusKey("settings.search");
  }
  auto field = ui::row(
      {.align = FlexAlign::Center,
       .gap = Style::spaceSm * scale,
       .paddingH = (m_sidebarBuilt ? Tokens::spaceP12 : Tokens::spaceP8) * scale,
       .fill = pageInBox() ? colorSpecFromRole(ColorRole::Fill1) : colorSpecFromRole(ColorRole::SolidRegular, 0.6F),
       .radius = height * 0.5F * scale,
       .minHeight = height * scale,
       .flexGrow = 1.0F},
      ui::glyph({
          .glyph = "search",
          .glyphSize = Style::fontSizeBody * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      }),
      std::move(input)
  );
  // The narrowest window has no room for the key hint beside the placeholder.
  if (static_cast<float>(m_surface->width()) / scale >= settings::metrics::kHomeListBreak) {
    field->addChild(ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::Center,
         .paddingH = Style::spaceXs * scale,
         .radius = Style::spaceXs * scale,
         .minWidth = settings::metrics::kKeycapHeight * scale,
         .minHeight = settings::metrics::kKeycapHeight * scale},
        makeLabel("/", Style::fontSizeMini * scale, colorSpecFromRole(ColorRole::Label2), FontWeight::Medium)
    ));
  }
  return field;
}

std::unique_ptr<Flex> SettingsWindow::buildHeaderRow(float scale) {
  const bool searching = !m_searchQuery.empty();
  const bool home = !pageInBox();
  const float windowWidth = static_cast<float>(m_surface->width()) / scale;
  const bool narrow = windowWidth < (home ? settings::metrics::kHomeListBreak : settings::metrics::kPageFieldBreak);
  // Beside the sidebar the field stands there.
  const bool searchHere = !m_sidebarBuilt;
  const bool field = searchHere && (home || searching || m_searchOpen || !narrow);

  auto row = std::make_unique<HeaderRow>();
  row->setDirection(FlexDirection::Horizontal);
  row->setAlign(FlexAlign::Center);
  row->setGap(Style::spaceSm * scale);
  row->setMinHeight((home ? settings::metrics::kTitleBarHeight : settings::metrics::kPageTitleBarHeight) * scale);
  row->setFillWidth(true);
  row->setPadding(0.0F, (home ? Tokens::spaceP24 : Tokens::spaceP16) * scale);
  const auto windowButtons = [&] {
    row->addChild(
        std::make_unique<WindowButtons>(WindowButtons::Spec{
            .scale = scale,
            .ghost = true,
            .maximized = m_surface->state().maximized,
            .active = m_surface->state().activated,
            .activeChanged = &m_activeChanged,
            .close = Style::closeButtonsEnabled() ? std::function<void()>{[this] { close(); }} : std::function<void()>{},
            .minimize = [this] { m_surface->setMinimized(); },
            .maximize = [this] { m_surface->setMaximized(!m_surface->state().maximized); },
        })
    );
  };
  // A round button that is only its symbol.
  const auto iconButton = [scale](std::string_view glyph, std::string_view tooltip, std::function<void()> onClick) {
    return ui::button({
        .glyph = std::string(glyph),
        .glyphSize = Tokens::sizeSymbol * scale,
        .variant = ButtonVariant::Ghost,
        .tooltip = i18n::tr(tooltip),
        .minWidth = Tokens::sizeControlM * scale,
        .minHeight = Tokens::sizeControlM * scale,
        .padding = 0.0F,
        .radius = Tokens::sizeControlM * 0.5F * scale,
        .onClick = std::move(onClick),
    });
  };

  if (Style::windowButtonsLeft()) {
    windowButtons();
  }
  if (!home) {
    // The one way out of a page's box: from search to the page, from a detail to its page, from a page to every page
    // where no sidebar lists them.
    const auto* page = settings::settingsPageFromId(m_selectedSection);
    const auto* parent =
        page != nullptr && !page->parent.empty() ? settings::settingsPageFromId(page->parent) : nullptr;
    const std::string target = searching      ? i18n::tr("settings.window.back")
        : m_detail.empty() && parent != nullptr ? i18n::tr(settings::settingsPageLabelKey(*parent))
        : m_detail.empty() || page == nullptr ? i18n::tr("settings.window.all-settings")
        : !settings::android_page::parentOf(m_detail).empty() ? i18n::tr("settings.android.title")
                                              : i18n::tr(settings::settingsPageLabelKey(*page));
    if (narrow && field) {
      row->addChild(iconButton(Style::rtl() ? "chevron-right" : "chevron-left", "settings.window.back", [this] {
        goBack();
      }));
    } else if (!m_sidebarBuilt || searching || parent != nullptr || !m_detail.empty()) {
      row->addChild(
          ui::button({
              .text = target,
              .glyph = Style::rtl() ? "chevron-right" : "chevron-left",
              .fontSize = Style::fontSizeBody * scale,
              .glyphSize = Tokens::sizeSymbol * scale,
              .variant = ButtonVariant::Ghost,
              .minHeight = Tokens::sizeControlM * scale,
              .paddingV = 0.0F,
              .paddingH = Tokens::spaceP8 * scale,
              .gap = Tokens::spaceP4 * scale,
              .radius = Tokens::sizeControlM * 0.5F * scale,
              .onClick = [this] { goBack(); },
              .configure = [](Button& button) { button.label()->setFontWeight(FontWeight::Medium); },
          })
      );
    }
  } else if (searching) {
    row->addChild(iconButton(Style::rtl() ? "arrow-right" : "arrow-left", "settings.window.all-settings", [this] {
      goBack();
    }));
  } else if (!narrow) {
    auto title = ui::row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP8 * scale});
    title->addChild(makeLabel(
        i18n::tr("settings.window.title"), Tokens::typeTitle2.size * scale, colorSpecFromRole(ColorRole::Label1),
        FontWeight::Bold
    ));
    row->addChild(std::move(title));
  }

  row->addChild(ui::spacer());
  if (home) {
    // Room beside the field: the back button or the title, and the buttons at the end.
    const int buttons = Style::closeButtonsEnabled() ? 3 : 2;
    const float wider = WindowButtons::width(Style::windowButtonStyle(), buttons, 1.0F)
        - WindowButtons::width(Style::WindowButtonStyle::Andromeda, buttons, 1.0F);
    const float beside = (narrow ? 252.0F : 460.0F) + wider;
    const float width = std::min(settings::metrics::kSearchFieldWidth, windowWidth - beside);
    row->setMiddle(row->addChild(ui::row(
        {.width = std::max(width, Tokens::componentSettingsSearchMin) * scale},
        buildSearchField(scale, settings::metrics::kSearchFieldHeight)
    )));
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
                i18n::Service::instance().setLanguage(localeSettings(m_config->config()).lang);
              requestSceneRebuild();
            },
        })
    );
  }

  // The first screen always leads to Your Changes; a page shows the way once something changed in this window.
  const auto openChanges = [this] { navigateTo("changes"); };
  if (home ? !narrow : m_sidebarBuilt && m_selectedSection != "changes") {
    row->addChild(
        ui::button({
            .text = i18n::tr("settings.pages.changes"),
            .glyph = "history",
            .fontSize = Style::fontSizeBody * scale,
            .glyphSize = Tokens::sizeSymbol * scale,
            .variant = ButtonVariant::Ghost,
            .minHeight = Tokens::sizeControlM * scale,
            .paddingV = 0.0F,
            .paddingH = Tokens::spaceP12 * scale,
            .gap = Tokens::spaceP8 * scale,
            .radius = Tokens::sizeControlM * 0.5F * scale,
            .onClick = openChanges,
        })
    );
  } else if (home || (changedInThisWindow() && m_selectedSection != "changes")) {
    row->addChild(iconButton("history", "settings.changes.tooltip", openChanges));
  }
  if (!home && field) {
    row->addChild(ui::row(
        {.width = settings::metrics::kPageSearchFieldWidth * scale},
        buildSearchField(scale, settings::metrics::kSearchFieldHeight)
    ));
  } else if (!home && searchHere) {
    row->addChild(iconButton("search", "settings.window.search", [this] { openSearch({}); }));
  }
  // A page's menu holds the sidebar's switch too, so it stands wherever there is room for a sidebar.
  if (home || windowWidth >= settings::metrics::kSidebarBreak) {
    auto menu = iconButton("more-vertical", "settings.window.more", [this] { openActionsMenu(); });
    m_actionsMenuButton = menu.get();
    row->addChild(std::move(menu));
  }
  if (!Style::windowButtonsLeft()) {
    windowButtons();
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
  if (!m_glassWindow) {
    // Around a page's box the window is the other apps' solid sidebar.
    box.setFill(colorSpecFromRole(pageInBox() ? ColorRole::SolidThin : ColorRole::SolidRegular));
    return;
  }
  box.setFill(Style::windowGlassFill());
}

void SettingsWindow::onGlassChanged() {
  if (!isOpen() || m_config == nullptr) {
    return;
  }
  const bool glassWindow = lookSettings(m_config->config()).settingsWindowTranslucent && !Style::reduceTransparency();
  if (glassWindow != m_glassWindow || m_panelBackground == nullptr) {
    // Glass on or off changes the card fills: rebuild.
    requestSceneRebuild();
    return;
  }
  // A slider drag sends many values: only the window fill follows, no rebuild.
  applyBackgroundFill(*m_panelBackground);
  requestRedraw();
}

void SettingsWindow::applyPageLayout(float scale) {
  const bool home = !pageInBox() && m_searchQuery.empty();
  if (m_contentScrollView != nullptr) {
    // The first screen's rows reach past its columns by their padding.
    const float homeWidth = settings::metrics::homeWidthFor(static_cast<float>(m_surface->width()) / scale)
        + 2.0F * settings::metrics::kHomeRowPaddingH;
    m_contentScrollView->setMaxContentWidth(
        (home ? homeWidth : settings::metrics::livePageColumn()) * scale, ScrollView::ContentAlign::Centre
    );
  }
}

bool SettingsWindow::pageInBox() const { return m_selectedSection != settings::kSettingsHome; }

bool SettingsWindow::sidebarShown() const {
  return !m_sidebarHidden
      && m_surface != nullptr
      && static_cast<float>(m_surface->width()) / uiScale() >= settings::metrics::kSidebarBreak;
}

void SettingsWindow::fitSidebar(float windowHeight) {
  if (m_sidebarScroll != nullptr) {
    const float scale = uiScale();
    settings::fitSettingsSidebar(
        *m_sidebarScroll, windowHeight - settings::metrics::sidebarChromeHeight() * scale, scale
    );
  }
}

std::unique_ptr<Flex> SettingsWindow::buildBody(float scale) {
  const bool box = pageInBox();
  m_sidebarBuilt = sidebarShown();
  auto outer = ui::row({.align = FlexAlign::Stretch});
  auto main = ui::column({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
  if (m_sidebarBuilt) {
    const Config fallbackCfg{};
    const Config& cfg = m_config != nullptr ? m_config->config() : fallbackCfg;
    const Node* selected = nullptr;
    ScrollView* list = nullptr;
    outer->addChild(
        settings::buildSettingsSidebar({
            .scale = scale,
            .pages = m_pages,
            .selected = m_searchQuery.empty() ? sidebarPageId() : std::string{},
            .badge = [this](const settings::SettingsPage& page) { return pageBadge(page); },
            .search = buildSearchField(scale, settings::metrics::kSidebarSearchHeight),
            .renderer = &m_surface->renderTarget().renderer(),
            .userName = sessionDisplayName(),
            .userCaption = i18n::tr("settings.window.profile-caption"),
            .avatar = shell::avatarDisplayPath(m_accounts, cfg),
            .scrollState = m_sidebarScrollState,
            .open = [this](std::string page) { navigateTo(std::move(page)); },
            .scrollIntoView = [this](const Node* node) { scrollSidebarTo(node); },
            .outScroll = &list,
            .outSelected = &selected,
        })
    );
    m_sidebarScroll = list;
    m_sidebarSelected = selected;
    outer->addChild(ui::box({
        .width = settings::metrics::kSidebarRuleWidth * scale,
        .configure = [](Box& rule) { rule.setFill(colorSpecFromRole(ColorRole::Stroke)); },
    }));
  }
  m_headerRow = main->addChild(buildHeaderRow(scale));

  // On glass and on a page the content takes no fill of its own.
  auto contentColumn = ui::column(
      {.align = FlexAlign::Stretch,
       .fill = m_glassWindow || box ? clearColorSpec() : colorSpecFromRole(ColorRole::Fill1),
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
      .viewportPaddingH = settings::metrics::kPagePadding * scale,
      .contentAlign = ScrollView::ContentAlign::Centre,
      // A page's title stands right under the top row; its own bottom margin scrolls with it.
      .viewportPaddingV = box ? 0.0F : settings::metrics::kPagePadding * scale,
      .flexGrow = 1.0F,
      .onScrollChanged = [this](float /*offset*/) { dismissOpenSelectDropdown(); },
      .configure =
          [](ScrollView& scrollView) {
            scrollView.clearFill();
            scrollView.clearBorder();
          },
  });

  auto* content = m_contentScrollView->content();
  content->setDirection(FlexDirection::Vertical);
  content->setAlign(FlexAlign::Stretch);
  if (box) {
    content->setPadding(Tokens::spaceP4 * scale, 0.0F, settings::metrics::kPagePadding * scale, 0.0F);
  }
  auto column = ui::column({.align = FlexAlign::Stretch, .gap = (box ? Tokens::spaceP16 : Tokens::spaceP24) * scale});
  m_contentContainer = column.get();
  content->addChild(std::move(column));
  applyPageLayout(scale);
  auto footer = ui::column({.out = &m_pageFooter, .align = FlexAlign::Stretch, .visible = false, .participatesInLayout = false});
  rebuildSettingsContent();

  contentColumn->addChild(std::move(scroll));
  contentColumn->addChild(std::move(footer));
  main->addChild(std::move(contentColumn));
  outer->addChild(std::move(main));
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
        .visibleWhen = [](const Config& config) { return calendarSettings(config).enabled; },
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
        .visibleWhen = [](const Config& config) { return clipboardSettings(config).enabled; },
    };
    m_settingsRegistry.insert(it, std::move(retry));
  }

  if (m_notificationManager != nullptr && !m_notificationManager->historyPersistenceReady()) {
    const bool damaged = m_notificationManager->historyNeedsRecovery();
    const bool locked = !damaged && m_notificationManager->historyKeyLocked();
    settings::SettingEntry retry{
        .section = settings::SettingsSection::Notifications,
        .group = "history",
        .title = i18n::tr(
            damaged ? "settings.schema.notifications.history-storage.label-recovery"
                    : "settings.schema.notifications.history-storage.label"
        ),
        .subtitle = i18n::tr(
            damaged ? "settings.schema.notifications.history-storage.description-recovery"
                    : "settings.schema.notifications.history-storage.description-unavailable"
        ),
        .path = {},
        .control =
            settings::ButtonSetting{
                .label = i18n::tr(
                    locked ? "settings.schema.notifications.history-storage.unlock"
                           : "settings.schema.notifications.history-storage.button"
                ),
                .action = [this]() { m_notificationManager->retryHistoryPersistence(); },
                .glyph = locked ? "lock-open" : "refresh",
            },
        .captionAlways = true,
        .searchText = "notification history storage encryption keyring secret service retry migration unlock",
    };
    m_settingsRegistry.push_back(std::move(retry));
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
    insertStorageRecovery(settings::SettingsSection::Notifications, "history");
  }
  if (clipboardStorageRecovery && m_resetEncryptedStorage) {
    insertStorageRecovery(settings::SettingsSection::Shell, "clipboard");
  }

  if (m_syncGreeterAppearance && env.greeterSyncAvailable) {
    m_settingsRegistry.push_back({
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
    });
    m_settingsRegistry.push_back({
        .section = settings::SettingsSection::Security,
        .group = "greeter",
        .title = i18n::tr("settings.schema.shell.greeter-sync-auto.label"),
        .subtitle = i18n::tr("settings.schema.shell.greeter-sync-auto.description"),
        .path = {"shell", "greeter_sync", "auto_sync"},
        .control = settings::ToggleSetting{greeterSyncSettings(cfg).autoSync},
        .searchText = "greeter sync auto automatic",
    });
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
        .visibleWhen = [](const Config& c) { return screenTimeEnabled(c); },
    };
    m_settingsRegistry.insert(it, std::move(btn));
  }

  if (m_openDesktopWidgetEditor) {
    auto it = std::ranges::find_if(m_settingsRegistry, [](const settings::SettingEntry& e) {
      return e.path == std::vector<std::string>{"desktop_widgets", "enabled"};
    });
    if (it != m_settingsRegistry.end()) {
      ++it;
    }
    settings::SettingEntry btn{
        .section = settings::SettingsSection::Desktop,
        .group = "desktop",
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

  // Your Setup has no setting of its own; this row lets search find the page.
  m_settingsRegistry.push_back({
      .section = settings::SettingsSection::Setup,
      .group = "setup",
      .title = i18n::tr("settings.setup.entry.title"),
      .subtitle = {},
      .path = {},
      .control =
          settings::ButtonSetting{
              .label = i18n::tr("settings.setup.entry.button"),
              .action = [this] { navigateTo("your-setup"); },
              .glyph = {}
          },
      .searchText = "your setup export import backup settings transfer",
  });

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
        .searchText = "lockscreen widgets editor edit layout clock size seconds",
        .visibleWhen = [](const Config& c) { return lockscreenSettings(c).enabled; },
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
    const settings::SettingVisibility calendarOn = [](const Config& c) { return calendarSettings(c).enabled; };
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
        .searchText = "calendar add account icloud caldav ics ical subscription vdir vdirsyncer local",
    };
    it = m_settingsRegistry.insert(it, std::move(addBtn));
    ++it;

    for (const CalendarConfig::Account& account : calendarSettings(cfg).accounts) {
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
    // The commands of Automation are the user's own work, not settings with a default.
    if (entry.section == settings::SettingsSection::Hooks
        || !settings::settingEntryOnPage(entry, m_selectedSection, m_selectedBarName, m_selectedMonitorOverride)) {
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
    for (const auto& path : entry.linkedPaths) {
      appendIfOverridden(path);
    }
  }
  return resetPagePaths;
}

bool SettingsWindow::tryPatchSettingsRegistryValue(
    const std::vector<std::string>& path, const ConfigOverrideValue& value
) {
  if (m_config == nullptr) {
    return false;
  }

  std::vector<settings::SettingEntry> patchedRegistry = m_settingsRegistry;
  if (!patchSettingsRegistryValue(patchedRegistry, m_config->config(), path, value)) {
    return false;
  }
  m_settingsRegistry = std::move(patchedRegistry);
  return true;
}

bool SettingsWindow::tryPatchSettingsRegistryOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides
) {
  if (m_config == nullptr) {
    return false;
  }

  std::vector<settings::SettingEntry> patchedRegistry = m_settingsRegistry;
  for (const auto& [path, value] : overrides) {
    if (!patchSettingsRegistryValue(patchedRegistry, m_config->config(), path, value)) {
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
  m_pendingResetPageScope = resetPageScope();
  requestContentRebuild();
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
  m_headerRow = parent->insertChildAt(index, buildHeaderRow(scale));
}

void SettingsWindow::buildScene(std::uint32_t width, std::uint32_t height) {
  uiAssertNotRendering("SettingsWindow::buildScene");
  if (m_renderContext == nullptr || m_surface == nullptr) {
    return;
  }
  m_sceneLanguage = i18n::Service::instance().language();
  SettingsProfileWatch totalProfileWatch;
  SettingsProfileWatch phaseProfileWatch;
  Renderer& renderer = m_surface->renderTarget().renderer();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const float scale = uiScale();
  m_builtScale = scale;
  m_actionsMenuButton = nullptr;
  m_groupJumpRow = nullptr;
  m_contentScrollView = nullptr;
  forgetHome();
  m_sidebarScroll = nullptr;
  m_sidebarSelected = nullptr;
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

  m_sections = sectionKeys(m_settingsRegistry, m_compositorSettings != nullptr);
  // Compositor pages exist once its settings arrive; a request for one made before then waits for them.
  const bool awaitingCompositor = m_compositorSettings != nullptr && !m_compositorSettings->ready();
  const auto pageVisible = [&](const settings::SettingsPage& page) {
    return std::ranges::any_of(settings::settingsPartsOf(page.id), [&](const auto* part) {
      return partVisible(*part);
    });
  };
  m_pages.clear();
  for (const auto& page : settings::settingsPages()) {
    if (page.listed && pageVisible(page)) {
      m_pages.push_back(&page);
    }
  }
  const auto* selectedPage = settings::settingsPageFromId(m_selectedSection);
  const bool selectedUsable = m_selectedSection == settings::kSettingsHome
      || (selectedPage != nullptr && (!selectedPage->listed || pageVisible(*selectedPage) || awaitingCompositor));
  if (!selectedUsable) {
    m_selectedSection.clear();
  }
  if (m_selectedSection.empty()) {
    m_selectedSection = settings::kFirstSettingsPage;
  }
  keepLastPage();
  if (m_navHistory.empty()) {
    m_navHistory.push_back({.entry = {.page = m_selectedSection, .bar = m_selectedBarName}});
    m_navIndex = 0;
  }

  if (m_pendingResetPageScope != resetPageScope()) {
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
  m_blurSent.reset();
  m_contentContainer = nullptr;
  m_pageFooter = nullptr;
  m_sceneRoot = ui::node({});
  m_sceneRoot->setSize(w, h);
  m_sceneRoot->setAnimationManager(&m_animations);
  if (m_surface != nullptr && m_renderContext != nullptr && m_wayland != nullptr) {
    m_selectPopup = std::make_unique<SelectDropdownPopup>(*m_wayland, *m_renderContext);
    m_selectPopup->setShadowConfig(shadowSettings(cfg));
    m_selectPopup->setOnClosed([this] {
      if (std::exchange(m_rebuildHeld, false)) {
        scheduleDeferredRebuild();
      }
    });
    m_selectPopup->setParent(m_surface.get(), m_wayland->outputId(m_output));
    m_sceneRoot->setPopupContext(m_selectPopup.get());
  }

  m_glassWindow = lookSettings(cfg).settingsWindowTranslucent && !Style::reduceTransparency();
  settings::g_glassWindow = m_glassWindow;
  settings::g_pageBox = pageInBox();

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

  auto main = buildBody(scale);
  main->setSize(w, h);
  logSettingsProfile("buildScene body", phaseProfileWatch);
  phaseProfileWatch.reset();

  main->setSize(w, h);
  fitSidebar(h);
  main->layout(renderer);
  syncBlur();
  logSettingsProfile("buildScene layout", phaseProfileWatch);
  phaseProfileWatch.reset();
  applyPendingContentScrollTarget(Style::spaceMd * scale);
  logSettingsProfile("buildScene scrollTarget", phaseProfileWatch);
  phaseProfileWatch.reset();
  m_mainContainer = static_cast<Flex*>(m_sceneRoot->addChild(std::move(main)));
  if (m_sidebarSelected != nullptr) {
    scrollSidebarTo(m_sidebarSelected);
  }
  // The way between the first screen and a page is a plain fade; nothing moves.
  if (const bool home = !pageInBox(); std::exchange(m_sceneWasHome, home) != home) {
    m_mainContainer->setOpacity(0.0F);
    m_animations.animateSpring(
        0.0F, 1.0F, Style::spring(Tokens::springFade), [main = m_mainContainer](float v) { main->setOpacity(v); }, {},
        m_mainContainer
    );
  }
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
        m_sections.size(), m_selectedSection, width, height
    );
  }
}
