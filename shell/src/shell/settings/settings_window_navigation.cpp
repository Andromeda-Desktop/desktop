#include "config/config_service.h"
#include "scripting/plugin_manager.h"
#include "capture/screenshot_settings.h"
#include "config/config_types.h"
#include "dbus/andromeda/system_health_service.h"
#include "dbus/logind/power_config_service.h"
#include "hooks/hook_settings.h"
#include "i18n/i18n.h"
#include "shell/settings/android_model.h"
#include "shell/settings/settings_content_problems.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_content_android.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_row_pieces.h"
#include "shell/settings/settings_search.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_window.h"
#include "util/file_utils.h"
#include "system/easyeffects_service.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <variant>

void SettingsWindow::applyNavEntry(const NavEntry& entry) {
  clearTransientSettingsState();
  // A chord capture belongs to the page row that asked for it, and that page's state must end with it. The page's
  // leave handler does not run when the entry is a search or a detail view, so every navigation ends it.
  if (std::holds_alternative<settings::global_shortcuts::Recording>(m_globalShortcuts.edit)) {
    leaveGlobalShortcuts();
  } else if (!m_recordingShortcutRow.empty() && m_compositorSettings != nullptr && m_compositorSettings->capturing()) {
    m_compositorSettings->cancelCapture();
  }
  m_recordingShortcutRow.clear();
  m_searchQuery.clear();
  m_searchOpen = false;
  m_searchDebounceTimer.stop();
  if (entry.page != m_selectedSection) {
    m_openPagePart.clear();
  }
  m_selectedSection = entry.page;
  if (!entry.bar.empty()) {
    m_selectedBarName = entry.bar;
  }
  m_selectedMonitorOverride = entry.monitor;
  m_detail = entry.detail;
  m_wifiJoin.close();
  closeSignIn();
  if (entry.page != "wifi") {
    m_wifiPage.reset();
  }
  m_wifiPage.forget.clear();
  if (entry.page != "bluetooth") {
    m_bluetoothPage.reset();
  }
  m_bluetoothPage.forget.clear();
  if (entry.page != "displays") {
    m_displaysPage = {};
  }
  if (entry.page != "desktop-dock") {
    m_dockPage = {};
  }
  if (entry.page != "bar") {
    m_barMore = false;
    m_barRemoval.reset();
  }
  m_openPart.clear();
  if (entry.page != "sound") {
    m_soundPage.reset();
  } else if (m_effectsProvider != nullptr && m_effectsProvider() != nullptr) {
    m_effectsProvider()->refreshAsync();
  }
  m_contentScrollState.offset = 0.0F;
  m_scrollSection.clear();
  // Swap, initramfs and logind can change outside Settings; the page shows them as they are now.
  if (m_selectedSection == "power" && m_powerConfigProvider) {
    if (PowerConfigService* config = m_powerConfigProvider(); config != nullptr) {
      config->refresh();
    }
  }
  if (m_selectedSection == "power" && m_systemHealthProvider) {
    if (SystemHealthService* health = m_systemHealthProvider(); health != nullptr) {
      health->refresh();
    }
  }
}

void SettingsWindow::navigateTo(
    std::string page, std::string bar, std::string highlight, std::string monitor
) {
  // A part or section id opens the page that holds it, scrolled there unless it leads the page.
  std::string section;
  if (const auto* target = settings::settingsPageFromId(page); target != nullptr && target->id != page) {
    if (const auto* part = settings::settingsPartFromId(page); part != settings::settingsPartsOf(target->id).front()) {
      section = part->id;
    } else if (settings::settingsSectionFromId(page).has_value() && page != part->id) {
      section = page;
    }
    page = target->id;
  }
  NavEntry next{.page = std::move(page), .bar = std::move(bar), .monitor = std::move(monitor)};
  keepNavScroll();
  applyNavEntry(next);
  // The part a search hit or a link lands in stands open.
  if (const auto* part = settings::settingsPartForTarget(highlight, section, m_settingsRegistry); part != nullptr) {
    m_openPagePart = part->id;
  }
  m_scrollSection = highlight.empty() ? std::move(section) : std::string{};
  m_highlightKey = std::move(highlight);
  pushNavEntry(std::move(next));
}

bool SettingsWindow::addPartRow(const settings::SettingsPart& part, Flex*& card, float scale) {
  const bool open = m_openPagePart == part.id;
  // Rows that follow each other stand in one card; an open part's content ends it.
  if (card == nullptr || m_contentContainer->children().back().get() != card) {
    card = static_cast<Flex*>(m_contentContainer->addChild(settings::group::card(scale)));
  } else {
    card->addChild(
        ui::separator(
            {.thickness = settings::metrics::kRowSeparatorThickness * scale, .spacing = 0.0F, .gradientEdges = false}
        )
    );
  }
  std::string value;
  if (part.id == "screenshot" && m_config != nullptr) {
    const auto& shot = screenshotSettings(m_config->config());
    value = i18n::tr(
        shot.copyToClipboard && shot.saveToFile ? "settings.window.shot-copy-save"
            : shot.copyToClipboard              ? "settings.window.shot-copy"
            : shot.saveToFile                   ? "settings.window.shot-save"
                                                : "settings.window.shot-neither"
    );
  } else if (part.id == "update-options") {
    std::error_code error;
    const bool off = std::filesystem::exists(
        FileUtils::expandXdgBaseDir("$XDG_CONFIG_HOME/andromeda/update-check-off"), error
    );
    value = i18n::tr(off ? "settings.window.check-off-value" : "settings.window.check-daily-value");
  } else if (part.id == "problems") {
    loadCrashRecords();
    if (m_crashRecords.has_value() && !m_crashRecordsLoading) {
      value = m_crashRecords->empty()
          ? i18n::tr("settings.window.none")
          : i18n::trp("settings.window.report-count", static_cast<long>(m_crashRecords->size()));
    }
  } else if (part.id == "your-setup") {
    value = i18n::tr("settings.window.export-or-import");
  } else if (part.id == "services") {
    loadBackgroundGrants();
    if (m_backgroundLoaded) {
      const int apps = backgroundAppCount();
      value = apps == 0 ? i18n::tr("settings.window.none") : i18n::trp("settings.window.app-count", apps);
    }
  } else if (part.id == "android") {
    androidModel().show();
    value = settings::androidValue(androidModel());
  } else if (part.id == "plugins") {
    refreshPluginListIfNeeded();
    if (m_pluginManager != nullptr && !m_pluginListDirty) {
      const auto updates = std::ranges::count_if(m_pluginList, [](const auto& p) { return p.updateAvailable; });
      value = updates == 0 ? i18n::tr("settings.window.up-to-date")
                           : i18n::trp("settings.window.plugin-updates", static_cast<long>(updates));
    }
  } else if (part.id == "automation" && m_config != nullptr) {
    std::size_t rules = 0;
    for (const auto& commands : hooksSettings(m_config->config()).commands) {
      rules += commands.size();
    }
    value = rules == 0 ? i18n::tr("settings.window.none")
                       : i18n::trp("settings.window.rule-count", static_cast<long>(rules));
  }
  auto row = settings::group::link(
      i18n::tr(settings::settingsPartLabelKey(part)), std::move(value), scale,
      [this, id = std::string(part.id)] {
        // Android is a page of its own, not a part that opens in place.
        if (id == "android") {
          openDetail(settings::android_page::mainDetail());
          return;
        }
        m_openPagePart = m_openPagePart == id ? std::string{} : id;
        requestContentRebuild();
      }
  );
  settings::lead(*row, part.rowGlyph, scale);
  Node* added = card->addChild(std::move(row));
  if (m_scrollSection == part.id) {
    m_pendingContentScrollTarget = added;
    m_scrollToPendingContentTarget = true;
  }
  return open;
}

void SettingsWindow::openDetail(std::string detail) {
  NavEntry next{
      .page = m_selectedSection, .bar = m_selectedBarName, .monitor = m_selectedMonitorOverride, .detail = std::move(detail)
  };
  keepNavScroll();
  applyNavEntry(next);
  m_highlightKey.clear();
  pushNavEntry(std::move(next));
}

void SettingsWindow::pushNavEntry(NavEntry entry) {
  if (m_navHistory.empty() || m_navHistory[m_navIndex].entry != entry) {
    m_navHistory.resize(m_navHistory.empty() ? 0 : m_navIndex + 1);
    m_navHistory.push_back({.entry = std::move(entry)});
    m_navIndex = m_navHistory.size() - 1;
  }
  if (isOpen()) {
    requestSceneRebuild();
  }
}

void SettingsWindow::navigateHistory(int delta) {
  const auto target = static_cast<std::ptrdiff_t>(m_navIndex) + delta;
  if (target < 0 || target >= static_cast<std::ptrdiff_t>(m_navHistory.size())) {
    return;
  }
  keepNavScroll();
  m_navIndex = static_cast<std::size_t>(target);
  applyNavEntry(m_navHistory[m_navIndex].entry);
  m_contentScrollState.offset = m_navHistory[m_navIndex].scroll;
  m_highlightKey.clear();
  requestSceneRebuild();
}

void SettingsWindow::keepNavScroll() {
  if (m_navIndex < m_navHistory.size() && m_searchQuery.empty()) {
    m_navHistory[m_navIndex].scroll = m_contentScrollState.offset;
  }
}

bool SettingsWindow::navigateUp() {
  // A detail leads up to its page, a subpage to the page that holds it.
  if (m_detail.empty() && sidebarPageId() == m_selectedSection) {
    return false;
  }
  const NavEntry up = m_detail.empty()
      ? NavEntry{.page = sidebarPageId()}
      : NavEntry{
            .page = m_selectedSection, .bar = m_selectedBarName, .monitor = m_selectedMonitorOverride,
            .detail = settings::android_page::parentOf(m_detail)
        };
  if (m_navIndex > 0 && m_navIndex < m_navHistory.size() && m_navHistory[m_navIndex - 1].entry == up) {
    navigateHistory(-1);
  } else if (!up.detail.empty()) {
    openDetail(up.detail);
  } else {
    navigateTo(up.page, up.bar, {}, up.monitor);
  }
  return true;
}

void SettingsWindow::openSearchResult(const settings::SettingEntry& entry) {
  std::string bar;
  std::string monitor;
  if (entry.section == settings::SettingsSection::Bar && entry.path.size() >= 2) {
    bar = entry.path[1];
    if (settings::isBarMonitorOverrideSettingPath(entry.path)) {
      monitor = entry.path[3];
    }
  } else if (settings::isDockMonitorOverrideSettingPath(entry.path)) {
    monitor = entry.path[2];
  }
  navigateTo(
      std::string(settings::settingsPageForEntry(entry).id), std::move(bar),
      settings::settingEntryKey(entry), std::move(monitor)
  );
  if (!entry.detail.empty()) {
    openDetail(entry.detail);
    m_highlightKey = settings::settingEntryKey(entry);
  }
}

void SettingsWindow::openPlace(const settings::SettingsPlace& place) {
  const std::string row = place.label.empty() ? std::string{} : settings::settingsPlaceId(place);
  if (place.page.empty()) {
    navigateTo(std::string(place.part), {}, row);
    return;
  }
  navigateTo(std::string(place.part));
  openDetail(settings::android_page::mainDetail());
  m_highlightKey = row;
}

void SettingsWindow::openFirstSearchResult() {
  if (m_searchQuery.empty() || m_config == nullptr) {
    return;
  }
  const auto results = settings::searchSettings(m_settingsRegistry, m_config->config(), m_searchQuery);
  if (results.empty()) {
    return;
  }
  if (const auto* place = std::get_if<settings::PlaceHit>(&results.front())) {
    openPlace(*place->place);
  } else {
    openSearchResult(*std::get<settings::SearchHit>(results.front()).entry);
  }
}

void SettingsWindow::highlightPlace(const settings::SettingsContentContext& ctx) {
  const auto* place = settings::settingsPlaceFromId(m_highlightKey);
  const auto entry = std::ranges::find(m_settingsRegistry, m_highlightKey, settings::settingEntryKey);
  if ((place == nullptr && entry == m_settingsRegistry.end()) || m_contentContainer == nullptr) {
    return;
  }
  const std::string title = place != nullptr ? settings::settingsPlaceTitle(*place) : entry->title;
  const auto labelOf = [&title](this const auto& self, Node& node) -> Label* {
    if (auto* label = dynamic_cast<Label*>(&node); label != nullptr && label->text() == title) {
      return label;
    }
    for (const auto& child : node.children()) {
      if (Label* found = self(*child); found != nullptr) {
        return found;
      }
    }
    return nullptr;
  };
  Label* label = nullptr;
  const auto& blocks = m_contentContainer->children();
  for (std::size_t i = 0; i < blocks.size() && label == nullptr; ++i) {
    label = labelOf(*blocks[i]);
  }
  if (label == nullptr) {
    return; // hidden on this computer
  }
  Flex* row = nullptr;
  for (Node* node = label->parent(); node != nullptr && node != m_contentContainer; node = node->parent()) {
    if (auto* flex = dynamic_cast<Flex*>(node); flex != nullptr
        && (dynamic_cast<settings::pieces::Piece*>(node) != nullptr
            || dynamic_cast<settings::pieces::Heading*>(node) != nullptr
            || (flex->direction() == FlexDirection::Horizontal && flex->hasCover()))) {
      row = flex;
      break;
    }
  }
  ctx.setScrollTarget(row != nullptr ? static_cast<Node*>(row) : label);
  if (dynamic_cast<settings::pieces::Heading*>(row) != nullptr) {
    m_scrollSection = m_highlightKey; // to the top, or what it heads stays below the edge
  }
  if (row != nullptr) {
    const ColorSpec rest = row->fill();
    row->setFill(settings::selectionStyle().highlightFill);
    if (dynamic_cast<settings::pieces::Piece*>(row) == nullptr) {
      row->setRadius(Style::scaledRadiusMd(ctx.scale));
    }
    ctx.fadeHighlight(*row, rest);
  }
}
