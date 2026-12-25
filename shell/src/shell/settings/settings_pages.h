#pragma once

#include "shell/settings/settings_registry.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace settings {

  enum class PageGroup : std::uint8_t { Connectivity, Personalize, Device, WindowsAndApps, System, More };

  // One sidebar page of the Settings window. A page shows the registry entries of its sections; a page with no
  // section has no content yet.
  struct SettingsPage {
    std::string_view id;
    PageGroup group;
    std::string_view glyph;
    std::span<const SettingsSection> sections;
    // False for pages reached from elsewhere, such as the account card.
    bool inSidebar = true;
    // A sub-page's sidebar entry, which shows as selected while the sub-page is open.
    std::string_view parent = {};
    // Words besides its name that find the page in the launcher.
    std::string_view keywords = {};
  };

  // A row as a page that picks its rows shows it: its card, its place on the page and its symbol.
  struct ListedRow {
    std::string_view group;
    std::size_t place = 0;
    std::string_view glyph;
  };
  // The listing of `entry` on such a page (Accessibility), for its own rows and for rows that stay on their page too.
  [[nodiscard]] std::optional<ListedRow> settingListedRow(const SettingEntry& entry, std::string_view pageId);

  [[nodiscard]] std::span<const SettingsPage> settingsPages();
  // Pages built by their own content code (no registry rows), such as Wi-Fi.
  [[nodiscard]] bool settingsPageHasOwnContent(std::string_view pageId);
  // Pages that draw pictures or charts use the wide column in a wide window.
  [[nodiscard]] bool settingsPageIsWide(std::string_view pageId);
  // Resolves a page id, a legacy section id or a merged-section alias to its page; null when unknown.
  [[nodiscard]] const SettingsPage* settingsPageFromId(std::string_view id);
  // The page that shows `section`; every section belongs to exactly one page.
  [[nodiscard]] const SettingsPage& settingsPageForSection(SettingsSection section);
  [[nodiscard]] bool settingsPageShowsSection(const SettingsPage& page, SettingsSection section);
  // True when `selectedPageId` names a page that shows the section with id `sectionId`.
  [[nodiscard]] bool selectedPageShows(std::string_view selectedPageId, std::string_view sectionId);
  [[nodiscard]] std::string settingsPageLabelKey(const SettingsPage& page);
  [[nodiscard]] std::string settingsPageGroupLabelKey(PageGroup group);

  // True when `entry` belongs on the page with id `selectedPageId` for the current bar and monitor selection.
  [[nodiscard]] bool settingEntryOnPage(
      const SettingEntry& entry, std::string_view selectedPageId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  );
  // Stable identity of a row: its config path, or section and title for a row without one.
  [[nodiscard]] std::string settingEntryKey(const SettingEntry& entry);
  // The page that shows `entry`: its section's page, unless a path rule moves it (night light to Displays).
  [[nodiscard]] const SettingsPage& settingsPageForEntry(const SettingEntry& entry);
  // The place of a row the row table in settings_pages.cpp does not list.
  inline constexpr std::size_t kUnplacedRow = static_cast<std::size_t>(-1);
  // The card group the row table gives `entry`, or empty to keep its own.
  [[nodiscard]] std::string_view settingRowGroup(const SettingEntry& entry);
  // The row's position in the row table, or kUnplacedRow.
  [[nodiscard]] std::size_t settingRowPlace(const SettingEntry& entry);
  // A listed row shows its caption only when the table says the label alone is ambiguous.
  [[nodiscard]] bool settingEntryShowsCaption(const SettingEntry& entry);
  // A row its page's hand-built content draws (Automation rules, the Date and Time Calendar card): the generated
  // rows skip it; it stays on its page for search, reset and filters.
  [[nodiscard]] bool settingEntryDrawnByPage(const SettingEntry& entry);

} // namespace settings
