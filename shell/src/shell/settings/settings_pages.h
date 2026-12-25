#pragma once

#include "shell/settings/settings_registry.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace settings {

  enum class PageGroup : std::uint8_t { Desktop, Devices, Connections, WindowsAndApps, Computer };
  inline constexpr std::size_t kPageGroupCount = 5;
  // The first screen, which lists every page. It is no page itself: settingsPageFromId does not know it.
  inline constexpr std::string_view kSettingsHome = "home";

  // One name in the sidebar and on the first screen.
  struct SettingsPage {
    std::string_view id;
    PageGroup group;
    std::string_view glyph;
    // False for pages reached from another page or a button.
    bool listed = true;
    // Words besides its name that find the page in the launcher.
    std::string_view keywords = {};
  };

  // A page is made of one or more parts, drawn one under the other: "Keyboard" and "Mouse and Touchpad" make "Keyboard
  // and mouse". A part shows the registry entries of its sections, then what its own content code draws.
  struct SettingsPart {
    std::string_view id;
    std::string_view page;
    std::span<const SettingsSection> sections = {};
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
  [[nodiscard]] std::span<const SettingsPart> settingsParts();
  // The parts of a page, top to bottom.
  [[nodiscard]] std::vector<const SettingsPart*> settingsPartsOf(std::string_view pageId);
  // Parts built by their own content code (no registry rows), such as Wi-Fi.
  [[nodiscard]] bool settingsPartHasOwnContent(std::string_view partId);
  // Resolves a page id, or anything settingsPartFromId knows, to its page; null when unknown.
  [[nodiscard]] const SettingsPage* settingsPageFromId(std::string_view id);
  // Resolves a part id, a legacy section id or a merged-section alias; null for a page of several parts.
  [[nodiscard]] const SettingsPart* settingsPartFromId(std::string_view id);
  // The part that shows `section`; every section belongs to exactly one.
  [[nodiscard]] const SettingsPart& settingsPartForSection(SettingsSection section);
  [[nodiscard]] bool settingsPageHasPart(std::string_view pageId, std::string_view partId);
  // True when the part shows the section with id `sectionId`.
  [[nodiscard]] bool settingsPartShows(std::string_view partId, std::string_view sectionId);
  [[nodiscard]] std::string settingsPageLabelKey(const SettingsPage& page);
  // The heading over a part of a page with several.
  [[nodiscard]] std::string settingsPartLabelKey(const SettingsPart& part);
  // The part's heading, or its page's name where it is the whole page.
  [[nodiscard]] std::string settingsPartTitleKey(const SettingsPart& part);
  [[nodiscard]] std::string settingsPageGroupLabelKey(PageGroup group);

  // True when `entry` belongs on that part or page for the current bar and monitor selection.
  [[nodiscard]] bool settingEntryOnPart(
      const SettingEntry& entry, std::string_view partId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  );
  [[nodiscard]] bool settingEntryOnPage(
      const SettingEntry& entry, std::string_view pageId, std::string_view selectedBarName,
      std::string_view selectedMonitorOverride
  );
  // Stable identity of a row: its config path, or section and title for a row without one.
  [[nodiscard]] std::string settingEntryKey(const SettingEntry& entry);
  // The row's config path without the bar's name and without the display a bar or dock change is for.
  [[nodiscard]] std::string settingRowKey(const SettingEntry& entry);
  // The part that shows `entry`: its section's part, unless a path rule moves it (night light to Displays).
  [[nodiscard]] const SettingsPart& settingsPartForEntry(const SettingEntry& entry);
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
