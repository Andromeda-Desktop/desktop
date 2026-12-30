#include "app_catalog/desktop_entry.h"
#include "shell/settings/duration_choices.h"
#include "shell/settings/notification_apps.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <array>
#include <cctype>
#include <string>
#include <vector>

namespace {

  constexpr std::array<double, 5> kRetentionHours{0, 24, 72, 168, 720};

  std::vector<std::string> values(const settings::SelectSetting& select) {
    std::vector<std::string> out;
    for (const auto& option : select.options) {
      out.push_back(option.value);
    }
    return out;
  }

  // An offered value adds nothing; a stored one the list lacks is shown, in order, and stays selected.
  void testStoredValueIsKept() {
    const auto offered = settings::durationSelect(kRetentionHours, 168, 3600, "Forever");
    TEST_CHECK((values(offered) == std::vector<std::string>{"0", "24", "72", "168", "720"}));
    TEST_CHECK(offered.selectedValue == "168");
    TEST_CHECK(offered.options.front().label == "Forever");

    const auto stored = settings::durationSelect(kRetentionHours, 36, 3600, "Forever");
    TEST_CHECK((values(stored) == std::vector<std::string>{"0", "24", "36", "72", "168", "720"}));
    TEST_CHECK(stored.selectedValue == "36");
  }

  void testUnits() {
    const auto is = [](std::int64_t seconds, std::string_view key, long count) {
      const auto unit = settings::durationUnit(seconds);
      return unit.first == key && unit.second == count;
    };
    TEST_CHECK(is(45, "time.units.second", 45));
    TEST_CHECK(is(60, "time.units.minute", 1));
    TEST_CHECK(is(90, "time.units.second", 90));
    TEST_CHECK(is(36 * 3600, "time.units.hour", 36));
    TEST_CHECK(is(72 * 3600, "time.units.day", 3));
    TEST_CHECK(is(168 * 3600, "time.units.week", 1));
    TEST_CHECK(is(720 * 3600, "time.units.month", 1));
  }

  DesktopEntry app(std::string id, std::string name) {
    DesktopEntry entry;
    entry.id = id;
    entry.idLower = id;
    entry.name = name;
    entry.nameLower = name;
    for (char& ch : entry.idLower) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    for (char& ch : entry.nameLower) {
      ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return entry;
  }

  // A rule for a picked app is shown as that app; a hand-written one that names no app keeps its own name.
  void testRuleNames() {
    const std::vector<DesktopEntry> entries{app("org.example.Chat", "Example Chat")};
    const auto picked = settings::notification_apps::ruleFor(entries.front());
    TEST_CHECK(settings::notification_apps::appOf(entries, picked) == &entries.front());
    TEST_CHECK(settings::notification_apps::title(entries, picked) == "Example Chat");

    NotificationFilter byName;
    byName.match = "example chat";
    TEST_CHECK(settings::notification_apps::appOf(entries, byName) == &entries.front());

    NotificationFilter other;
    other.name = "no-promos";
    other.matchContent = "sale";
    TEST_CHECK(settings::notification_apps::appOf(entries, other) == nullptr);
    TEST_CHECK(settings::notification_apps::title(entries, other) == "no-promos");
  }

} // namespace

TEST_MAIN(settings_duration_choices) {
  testStoredValueIsKept();
  testUnits();
  testRuleNames();
  return 0;
}
