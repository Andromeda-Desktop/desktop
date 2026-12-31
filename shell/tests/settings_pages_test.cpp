// Every settings section sits on exactly one part of a page, every part on one page, and every legacy id still opens
// the page that holds what it named.
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_places.h"
#include "shell/settings/settings_sidebar.h"
#include "tests/test_main.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
  using namespace settings;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what.c_str());
      std::exit(1);
    }
  }
} // namespace

TEST_MAIN(settings_pages) {
  for (const auto& descriptor : settingsSectionDescriptors()) {
    int parts = 0;
    for (const auto& part : settingsParts()) {
      parts += settingsPartShows(part.id, descriptor.id) ? 1 : 0;
    }
    // A section that a hand-built page draws has no part of its own: its name leads to that page.
    check(parts <= 1, std::string(descriptor.id) + " is on " + std::to_string(parts) + " parts");
    const auto* part = settingsPartFromId(descriptor.id);
    check(part != nullptr, std::string(descriptor.id) + " does not open a page");
    check(
        part == &settingsPartForSection(descriptor.section),
        std::string(descriptor.id) + " opens another part than the one that shows it"
    );
  }
  std::size_t listed = 0;
  for (const auto& page : settingsPages()) {
    const auto parts = settingsPartsOf(page.id);
    check(!parts.empty(), std::string(page.id) + " has no part");
    check(
        parts.size() > 1 || parts.front()->id == page.id, "a page of one part shares its id: " + std::string(page.id)
    );
    listed += page.listed ? 1 : 0;
  }
  // The sidebar shows every name without scrolling at the window's first size (922 high, 142 of it over and under the
  // list). Users and password is not among them: the user's picture opens it.
  std::set<PageGroup> groups;
  for (const auto& page : settingsPages()) {
    groups.insert(page.group);
  }
  const std::size_t names = listed - 1;
  check(sidebarRows(names, groups.size(), 780.0F).row == 34.0F, "the first size closes the sidebar's rows up");
  check(sidebarRows(names, groups.size(), 600.0F).row < 34.0F, "a short window does not make the rows lower");
  check(sidebarRows(names, groups.size(), 300.0F).row == 24.0F, "a sidebar row is too low to hit");
  for (const auto& part : settingsParts()) {
    const auto* page = settingsPageFromId(part.id);
    check(page != nullptr && page->id == part.page, std::string(part.id) + " is on no page");
  }
  struct Legacy {
    std::string_view id;
    std::string_view page;
  };
  for (const Legacy legacy : {
           Legacy{"templates", "appearance"},
           Legacy{"osd", "notifications"},
           Legacy{"andromeda", "windows"},
           Legacy{"dock", "desktop-dock"},
           Legacy{"desktop", "wallpaper"},
           Legacy{"panels", "bar"},
           Legacy{"control-center", "bar"},
           Legacy{"keybinds", "keyboard-mouse"},
           Legacy{"shortcuts", "keyboard-mouse"},
           Legacy{"input", "keyboard-mouse"},
           Legacy{"security", "privacy"},
           Legacy{"location", "privacy"},
           Legacy{"system", "updates-about"},
           Legacy{"hooks", "apps-tools"},
           Legacy{"mouse", "keyboard-mouse"},
           Legacy{"printers", "phone-printers"},
           Legacy{"language", "date-language"},
           Legacy{"about", "updates-about"},
           Legacy{"software-update", "updates-about"},
           Legacy{"problems", "updates-about"},
           Legacy{"users", "users-password"},
           Legacy{"plugins", "apps-tools"},
           Legacy{"accessibility", "accessibility"},
           Legacy{"hover-click", "accessibility"},
           Legacy{"live-captions", "accessibility"},
           Legacy{"text-in-pictures", "apps-tools"},
       }) {
    const auto* page = settingsPageFromId(legacy.id);
    check(page != nullptr && page->id == legacy.page, std::string(legacy.id) + " does not open " + std::string(legacy.page));
  }
  // The bar and dock pages are reached from Desktop layout, which the sidebar lists in their place.
  for (const std::string_view id : {"bar", "desktop-dock"}) {
    const auto* page = settingsPageFromId(id);
    check(page != nullptr && !page->listed, std::string(id) + " is still listed");
    const auto* parent = settingsPageFromId(page->parent);
    check(parent != nullptr && parent->listed && parent->id == "desktop-layout", std::string(id) + " leads nowhere");
  }
  // Windows is a page of its own in the sidebar and on the first screen; Back does not lead to Desktop layout.
  const auto* windows = settingsPageFromId("windows");
  check(
      windows != nullptr && windows->listed && windows->parent.empty() && windows->group == PageGroup::WindowsAndApps,
      "Windows is not a page of its own in the sidebar"
  );
  // Page reset uses settingEntryOnPage: every section of a page must count as on that page.
  for (const auto& part : settingsParts()) {
    for (const auto section : part.sections) {
      SettingEntry entry;
      entry.section = section;
      entry.path = {section == SettingsSection::Dock ? "dock" : "x"};
      if (section == SettingsSection::Bar) {
        continue;
      }
      check(
          settingEntryOnPart(entry, part.id, "", "") && settingEntryOnPage(entry, part.page, "", ""),
          std::string(settingsSectionId(section)) + " is not on page " + std::string(part.page)
      );
    }
  }
  // Every section has a page, by its part or by its name.
  for (const auto& section : settingsSectionDescriptors()) {
    check(!settingsPartForSection(section.section).page.empty(), std::string(section.id) + " has no page");
  }
  // Rows that stand with another part than their section's.
  for (const auto& [path, part] : std::initializer_list<std::pair<std::vector<std::string>, std::string_view>>{
           {{"shell", "desktop_layout"}, "desktop-layout"},
           {{"andromeda", "screen_corners", "enabled"}, "appearance"},
           {{"shell", "offline_mode"}, "network"},
           {{"shell", "password_style"}, "sign-in"},
           {{"weather", "enabled"}, "date-time"},
           {{"andromeda", "appearance", "increase_contrast"}, "accessibility"},
           {{"andromeda", "appearance", "reduce_motion"}, "accessibility"},
           {{"accessibility", "high_contrast"}, "accessibility"},
           {{"shell", "automount_drives"}, "services"},
       }) {
    SettingEntry entry;
    entry.section = SettingsSection::Security;
    entry.path = path;
    check(settingsPartForEntry(entry).id == part, path.back() + " is not on " + std::string(part));
  }
  SettingEntry face;
  face.section = SettingsSection::Security;
  face.group = "unlock";
  face.path = {"lockscreen", "face"};
  check(settingEntryOnPage(face, "users-password", "", ""), "ways to unlock are not on Users and password");
  check(!settingEntryOnPage(face, "privacy", "", ""), "ways to unlock are still on the Privacy page");
  SettingEntry motion;
  motion.section = SettingsSection::Appearance;
  motion.path = {"andromeda", "appearance", "reduce_motion"};
  check(settingEntryOnPage(motion, "accessibility", "", ""), "Reduce Motion is not on the Accessibility page");
  check(settingsPageFromId("unknown-page") == nullptr, "an unknown id opened a page");
  // A search hit or a link opens the part its row is in, though that part is closed until then.
  const auto opens = [](const std::string& highlight, std::string_view section, std::span<const SettingEntry> rows) {
    const auto* part = settingsPartForTarget(highlight, section, rows);
    return part != nullptr ? part->id : std::string_view{};
  };
  SettingEntry drives;
  drives.section = SettingsSection::Security;
  drives.path = {"shell", "automount_drives"};
  const std::vector<SettingEntry> rows{drives};
  check(opens(settingEntryKey(drives), "", rows) == "services", "a row's hit does not open its part");
  for (const auto& place : settingsPlaces()) {
    check(opens(settingsPlaceId(place), "", rows) == place.part, std::string(place.words) + ": hit opens no part");
  }
  check(opens("", "plugins", rows) == "plugins", "a link to a part does not open it");
  check(opens("", "", rows).empty(), "a link to a page opened a part");
  return 0;
}
