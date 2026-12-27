#include "compositors/settings_control.h"
#include "compositors/shell_wayland_connection.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "dbus/andromeda/software_update_service.h"
#include "dbus/bluetooth/bluetooth_service.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/upower/upower_service.h"
#include "i18n/i18n.h"
#include "shell/desktop_layout/desktop_layout.h"
#include "notification/notification_manager.h"
#include "pipewire/pipewire_service.h"
#include "render/core/renderer.h"
#include "render/render_context.h"
#include "shell/profile/avatar_path.h"
#include "shell/settings/bar_shown_lanes.h"
#include "shell/settings/printers_model.h"
#include "shell/settings/settings_content_changes.h"
#include "shell/settings/settings_home.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_window.h"
#include "shell/settings/vpn_page.h"
#include "system/default_apps.h"
#include "system/desktop_entry.h"
#include "system/distro_info.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/label.h"
#include "ui/controls/roving_list_nav.h"
#include "ui/scroll_into_view.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

// The first screen, and the ways between it and the pages: the back button, the sidebar, search.

namespace {

  std::string homeText(std::string_view key) { return i18n::tr("settings.home." + std::string(key)); }

  std::string percent(double value) { return std::format("{}%", static_cast<int>(std::lround(value))); }

  std::string minutesText(double seconds) {
    const auto minutes = static_cast<std::int64_t>(std::lround(seconds / 60.0));
    return i18n::trp("settings.home.after-minutes", minutes);
  }

  // "Kathmandu" for "Asia/Kathmandu".
  std::string zoneCity() {
    try {
      std::string name(std::chrono::current_zone()->name());
      name = name.substr(name.rfind('/') + 1);
      std::ranges::replace(name, '_', ' ');
      return name;
    } catch (const std::exception&) {
      return {};
    }
  }

  std::string joined(std::string first, const std::string& second) {
    if (first.empty() || second.empty()) {
      return first + second;
    }
    return std::move(first) + ", " + second;
  }

} // namespace

std::string SettingsWindow::shownSetting(const std::vector<std::string>& path) const {
  const auto entry = std::ranges::find(m_settingsRegistry, path, &settings::SettingEntry::path);
  return entry != m_settingsRegistry.end() ? settings::settingShownText(*entry) : std::string{};
}

std::string SettingsWindow::homeValue(std::string_view page) const {
  if (m_config == nullptr) {
    return {};
  }
  const Config& cfg = m_config->config();
  if (page == "appearance") {
    return shownSetting({"theme", "mode"});
  }
  if (page == "wallpaper") {
    const std::string path = m_config->getWallpaperPath({});
    std::string name = path.starts_with("color:") ? std::string{} : std::filesystem::path(path).stem().string();
    std::ranges::replace(name, '_', ' ');
    std::ranges::replace(name, '-', ' ');
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') {
      name[0] = static_cast<char>(name[0] - 'a' + 'A');
    }
    return name;
  }
  if (page == "desktop-layout") {
    const std::string current = desktop_layout::current(cfg, m_compositorSettings.get());
    // Empty while the compositor's settings are not known.
    return current.empty()                  ? std::string{}
        : current == desktop_layout::kCustom ? i18n::tr("settings.desktop-layout.custom")
                                             : i18n::tr("settings.desktop-layout.options." + current);
  }
  if (page == "lock-screen") {
    const auto lock = std::ranges::find_if(cfg.idle.behaviors, [](const IdleBehaviorConfig& behavior) {
      return behavior.enabled
          && behavior.timeoutSeconds > 0.0
          && (behavior.action == "lock" || behavior.action == "lock_and_suspend");
    });
    return lock != cfg.idle.behaviors.end() ? minutesText(lock->timeoutSeconds) : homeText("no-lock");
  }
  if (page == "notifications") {
    if (m_notificationManager != nullptr && m_notificationManager->doNotDisturb()) {
      return homeText("do-not-disturb");
    }
    const auto quiet = std::ranges::count_if(cfg.notification.filters, [](const NotificationFilterConfig& filter) {
      return filter.enabled && !filter.showToast;
    });
    return quiet > 0 ? i18n::trp("settings.home.quiet-apps", quiet) : homeText("every-app");
  }
  if (page == "displays") {
    return i18n::trp("settings.home.screens", static_cast<std::int64_t>(availableOutputs().size()));
  }
  if (page == "sound") {
    const PipeWireService* audio = m_audioProvider ? m_audioProvider() : nullptr;
    const AudioNode* sink = audio != nullptr ? audio->defaultSink() : nullptr;
    if (sink == nullptr) {
      return {};
    }
    return joined(sink->description, sink->muted ? homeText("muted") : percent(sink->volume * 100.0));
  }
  if (page == "power") {
    if (const UPowerDeviceInfo* battery = m_upower != nullptr ? m_upower->defaultSystemBattery() : nullptr;
        battery != nullptr) {
      return percent(battery->state.percentage);
    }
    return {};
  }
  if (page == "keyboard-mouse") {
    std::string layouts;
    for (const auto& name : m_wayland != nullptr ? m_wayland->keyboardLayoutNames() : std::vector<std::string>{}) {
      layouts = joined(std::move(layouts), name);
    }
    return layouts;
  }
  if (page == "wifi") {
    const INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr;
    if (network == nullptr) {
      return {};
    }
    const NetworkState& state = network->state();
    return !state.wirelessEnabled                ? homeText("off")
        : state.connected && !state.ssid.empty() ? state.ssid
                                                 : i18n::tr("settings.wifi.not-connected");
  }
  if (page == "bluetooth") {
    const BluetoothService* bluetooth = m_bluetoothProvider ? m_bluetoothProvider() : nullptr;
    if (bluetooth == nullptr || !bluetooth->state().adapterPresent) {
      return {};
    }
    if (!bluetooth->state().powered) {
      return homeText("off");
    }
    const auto& devices = bluetooth->devices();
    const auto connected =
        std::ranges::find_if(devices, [](const BluetoothDeviceInfo& device) { return device.connected; });
    return connected != devices.end() ? connected->alias : i18n::tr("settings.wifi.not-connected");
  }
  if (page == "network") {
    const INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr;
    if (network == nullptr) {
      return {};
    }
    const NetworkState& state = network->state();
    return state.connected && state.ssid.empty() ? homeText("cable")
                                                 : homeText(state.vpn == VpnState::Off ? "vpn-off" : "vpn-on");
  }
  if (page == "launcher") {
    const auto layout = cfg.shell.launcher.layout;
    return homeText(
        layout == ShellConfig::LauncherLayout::Start        ? "launcher-start"
            : layout == ShellConfig::LauncherLayout::Simple ? "launcher-simple"
                                                            : "launcher-full"
    );
  }
  if (page == "apps-tools") {
    const auto entries = desktopEntriesSnapshot();
    const auto name = [&entries](default_apps::Category category) {
      const std::string id = default_apps::effectiveDefault(category);
      const auto entry = std::ranges::find(*entries, id, &DesktopEntry::id);
      return entry != entries->end() ? entry->name : std::string{};
    };
    return joined(name(default_apps::Category::WebBrowser), name(default_apps::Category::Mail));
  }
  if (page == "users-password") {
    return sessionDisplayName();
  }
  if (page == "date-language") {
    return joined(zoneCity(), homeText(formatIs24Hour(cfg.shell.timeFormat) ? "24-hour" : "12-hour"));
  }
  if (page == "updates-about") {
    const SoftwareUpdateService* updates = m_softwareUpdateProvider ? m_softwareUpdateProvider() : nullptr;
    if (updates != nullptr && updates->restartNeeded()) {
      return homeText("restart-needed");
    }
    if (updates == nullptr || !updates->available()) {
      return {};
    }
    return updates->updates().empty()
        ? homeText("up-to-date")
        : i18n::trp("settings.home.updates", static_cast<std::int64_t>(updates->updates().size()));
  }
  return {};
}

void SettingsWindow::addHomeContent(float scale) {
  const Config fallbackCfg{};
  const Config& cfg = m_config != nullptr ? m_config->config() : fallbackCfg;
  forgetHome();
  std::vector<settings::HomeGroup> groups;
  for (const auto* page : m_pages) {
    if (groups.empty() || groups.back().group != page->group) {
      groups.push_back({.group = page->group, .places = {}});
    }
    settings::HomePlace place{.page = page, .value = homeValue(page->id), .on = homeSwitch(page->id), .setOn = {}};
    if (place.on.has_value()) {
      place.setOn = [this, id = page->id](bool on) { setHomeSwitch(id, on); };
    }
    m_homeShown.push_back({.page = page, .value = place.value, .on = place.on});
    groups.back().places.push_back(std::move(place));
  }

  std::string wallpaper = m_config != nullptr ? m_config->getWallpaperPath({}) : std::string{};
  if (wallpaper.starts_with("color:")) {
    wallpaper.clear();
  }
  settings::addSettingsHome(
      *m_contentContainer,
      settings::SettingsHomeContext{
          .scale = scale,
          .width = settings::metrics::homeWidthFor(static_cast<float>(m_surface->width()) / scale),
          .height = static_cast<float>(m_surface->height()) / scale - settings::metrics::kTitleBarHeight,
          .layout = m_homeLayout,
          .groups = std::move(groups),
          .picture =
              settings::HomePictureContext{
                  .renderer = &m_surface->renderTarget().renderer(),
                  .wallpaper = std::move(wallpaper),
                  .dockEdge = cfg.dock.position,
                  .dockShown = cfg.dock.enabled,
                  .open = {},
                  .avatar = shell::avatarDisplayPath(m_accounts, cfg),
                  .initial = StringUtils::truncateUtf8CodePoints(sessionDisplayName(), 1),
              },
          .open = [this](std::string page) { navigateTo(std::move(page)); },
          .scrollIntoView =
              [this](const Node* node) {
                if (node != nullptr && m_contentScrollView != nullptr) {
                  scrollNodeToView(*node);
                }
              },
          .outColumns = &m_homeColumns,
          .outValues = &m_homeValues,
      }
  );
}

std::string SettingsWindow::pageBadge(const settings::SettingsPage& page) const {
  if (page.id != "updates-about") {
    return {};
  }
  const SoftwareUpdateService* updates = m_softwareUpdateProvider ? m_softwareUpdateProvider() : nullptr;
  const std::size_t count = updates != nullptr && updates->available() ? updates->updates().size() : 0;
  return count > 0 ? std::to_string(count) : std::string{};
}

void SettingsWindow::scrollSidebarTo(const Node* node) {
  if (node != nullptr && m_sidebarScroll != nullptr) {
    scrollNodeIntoScrollView(*m_sidebarScroll, &m_sidebarScrollState, *node, Style::spaceSm * uiScale());
  }
}

// Services report far more than this screen shows (each Wi-Fi strength, each sound that starts), so only a value that
// reads differently changes its label, and only a switch or a value that comes or goes builds the screen again.
void SettingsWindow::onHomeValuesChanged() {
  if (!isOpen() || m_selectedSection != settings::kSettingsHome || !m_searchQuery.empty()) {
    return;
  }
  bool written = false;
  for (HomeShown& shown : m_homeShown) {
    // The apps come from files, and no service reports them.
    if (shown.page->id == "apps-tools") {
      continue;
    }
    std::string value = homeValue(shown.page->id);
    if (homeSwitch(shown.page->id) != shown.on || value.empty() != shown.value.empty()) {
      requestContentRebuild();
      return;
    }
    if (value == shown.value) {
      continue;
    }
    if (const auto label = m_homeValues.find(shown.page); label != m_homeValues.end()) {
      label->second->setText(value);
      written = true;
    }
    shown.value = std::move(value);
  }
  if (written) {
    m_surface->requestLayout();
  }
}

std::optional<bool> SettingsWindow::homeSwitch(std::string_view page) const {
  if (page == "wifi") {
    const INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr;
    return network != nullptr ? std::optional(network->wirelessWanted()) : std::nullopt;
  }
  if (page == "bluetooth") {
    const BluetoothService* bluetooth = m_bluetoothProvider ? m_bluetoothProvider() : nullptr;
    return bluetooth != nullptr && bluetooth->state().adapterPresent ? std::optional(bluetooth->powerWanted())
                                                                     : std::nullopt;
  }
  return std::nullopt;
}

void SettingsWindow::setHomeSwitch(std::string_view page, bool on) {
  // The switch already stands where it was put: a service that refuses then reads differently, and it goes back.
  if (const auto shown = std::ranges::find(m_homeShown, page, [](const HomeShown& it) { return it.page->id; });
      shown != m_homeShown.end()) {
    shown->on = on;
  }
  if (page == "wifi") {
    if (INetworkService* network = m_networkProvider ? m_networkProvider() : nullptr; network != nullptr) {
      network->setWirelessEnabled(on);
    }
  } else if (BluetoothService* bluetooth = m_bluetoothProvider ? m_bluetoothProvider() : nullptr; bluetooth != nullptr) {
    bluetooth->setPowered(on);
  }
}

void SettingsWindow::forgetHome() {
  m_homeColumns.clear();
  m_homeShown.clear();
  m_homeValues.clear();
}

std::string SettingsWindow::sidebarPageId() const {
  const auto* page = settings::settingsPageFromId(m_selectedSection);
  return page != nullptr && !page->parent.empty() ? std::string(page->parent) : m_selectedSection;
}

std::string SettingsWindow::pageTitle() const {
  const auto* page = settings::settingsPageFromId(m_selectedSection);
  const std::string label = page != nullptr ? i18n::tr(settings::settingsPageLabelKey(*page)) : std::string{};
  if (m_detail.empty()) {
    return label;
  }
  if (m_detail == settings::VpnPage::kAddDetail) {
    return i18n::tr("settings.vpn.add-title");
  }
  if (m_detail == "hotspot") {
    return i18n::tr("settings.wifi.hotspot");
  }
  if (m_detail == "wifi-scan") {
    return i18n::tr("control-center.detail.wifi.join-with-qr");
  }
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
  return name.empty() ? label : name;
}

bool SettingsWindow::changedInThisWindow() const {
  return m_config != nullptr && std::ranges::any_of(m_config->changeJournal().records(), [this](const auto& record) {
           return record.time >= m_openedAt;
         });
}

void SettingsWindow::goBack() {
  if (!m_searchQuery.empty() || m_searchOpen) {
    m_searchQuery.clear();
    m_searchDebounceTimer.stop();
    m_searchOpen = false;
    requestSceneRebuild();
    return;
  }
  if (!navigateUp() && m_selectedSection != settings::kSettingsHome) {
    navigateTo(std::string(settings::kSettingsHome));
  }
}

void SettingsWindow::openSearch(std::string text) {
  m_searchOpen = true;
  if (!text.empty()) {
    m_searchQuery = std::move(text);
  }
  m_focusSearchOnRebuild = true;
  requestSceneRebuild();
}

bool SettingsWindow::moveBetweenColumns(std::uint32_t sym) {
  if (sym != XKB_KEY_Left && sym != XKB_KEY_Right) {
    return false;
  }
  const auto& columns = m_homeColumns;
  const InputArea* focused = m_inputDispatcher.focusedArea();
  const auto at = std::ranges::find_if(columns, [focused](const RovingListNavHost* column) {
    return focused != nullptr && column->focusArea() == focused;
  });
  if (at == columns.end()) {
    return false;
  }
  const auto index = at - columns.begin() + ((sym == XKB_KEY_Right) != Style::rtl() ? 1 : -1);
  if (index >= 0 && index < std::ssize(columns)) {
    m_inputDispatcher.setFocus(columns[static_cast<std::size_t>(index)]->focusArea());
  }
  return true;
}

void SettingsWindow::openNeighbourPage(int delta) {
  if (m_pages.empty()) {
    return;
  }
  const auto* open = settings::settingsPageFromId(sidebarPageId());
  const std::string_view id = open == nullptr ? std::string_view{} : open->id;
  const auto at = std::ranges::find(m_pages, id, &settings::SettingsPage::id);
  const auto count = std::ssize(m_pages);
  const auto from = at != m_pages.end() ? at - m_pages.begin() : (delta > 0 ? -1 : count);
  navigateTo(std::string(m_pages[static_cast<std::size_t>((from + delta + count) % count)]->id));
}

std::unique_ptr<Flex> SettingsWindow::resetPageControl(float scale) {
  auto paths = currentPageResetPaths();
  if (paths.empty()) {
    return nullptr;
  }
  const std::string scope = resetPageScope();
  const auto button = [scale](std::string text, ButtonVariant variant, std::function<void()> onClick) {
    return ui::button({
        .text = std::move(text),
        .fontSize = Style::fontSizeBody * scale,
        .variant = variant,
        .minHeight = Style::controlHeight * scale,
        .paddingV = Style::spaceXs * scale,
        .paddingH = Tokens::spaceP12 * scale,
        .radius = Style::scaledRadiusMd(scale),
        .onClick = std::move(onClick),
    });
  };
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale});
  if (m_pendingResetPageScope == scope) {
    row->addChild(button(
        i18n::tr("settings.window.reset-page-confirm"), ButtonVariant::Destructive,
        [this, paths = std::move(paths)]() mutable { clearSettingOverrides(std::move(paths)); }
    ));
    row->addChild(button(i18n::tr("common.actions.cancel"), ButtonVariant::Ghost, [this] {
      m_pendingResetPageScope.clear();
      requestContentRebuild();
    }));
  } else {
    row->addChild(button(i18n::tr("settings.window.reset-page"), ButtonVariant::Ghost, [this] {
      requestResetPageConfirmation();
    }));
  }
  return row;
}

void SettingsWindow::addResetPageRow(float scale) {
  // Updates and about keeps it in its own card, with the support report.
  if (m_selectedSection == "updates-about") {
    return;
  }
  if (auto row = resetPageControl(scale); row != nullptr) {
    m_contentContainer->addChild(std::move(row));
  }
}

void SettingsWindow::addSupportContent(float scale) {
  if (m_buildPart != "support" || !m_detail.empty()) {
    return;
  }
  auto card = settings::group::card(scale);
  card->addChild(settings::group::row(
      i18n::tr("settings.window.support-report"),
      settings::group::button(
          i18n::tr("settings.window.support-save"), ButtonVariant::Default, scale, [this] { saveSupportReport(); }
      ),
      scale
  ));
  card->addChild(settings::group::row(
      i18n::tr("settings.window.export-config"),
      settings::group::button(
          i18n::tr("settings.window.support-export"), ButtonVariant::Default, scale,
          [this] { openConfigExportDialog(); }
      ),
      scale
  ));
  if (auto reset = resetPageControl(scale); reset != nullptr) {
    card->addChild(settings::group::row(i18n::tr("settings.window.reset-page"), std::move(reset), scale));
  }
  settings::group::rule(*card, scale);
  m_contentContainer->addChild(std::move(card));
}
