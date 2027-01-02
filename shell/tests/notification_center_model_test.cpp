#include "shell/notification_center/notification_center_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <random>
#include <set>
#include <string>

namespace nc = notification_center;

namespace {

  // Random add / remove / toggle / clear sequences; every reachable state keeps the group invariants.
  void testRandomSequencesKeepInvariants() {
    std::mt19937 rng(7);
    const std::string apps[] = {"Messages", "Mail", "Calendar", "Files"};
    std::deque<NotificationHistoryEntry> history;
    std::set<std::string> openKeys;
    std::uint32_t nextId = 1;
    for (int step = 0; step < 4000; ++step) {
      const int event = static_cast<int>(rng() % 10);
      if (event < 5) {
        NotificationHistoryEntry entry{};
        entry.notification.id = nextId++;
        entry.notification.appName = apps[rng() % 4];
        static constexpr const char* kCategories[] = {"im.received", "event", "transfer"};
        entry.notification.category = kCategories[rng() % 3];
        history.push_back(std::move(entry));
      } else if (event < 7 && !history.empty()) {
        history.erase(history.begin() + static_cast<long>(rng() % history.size()));
      } else if (event < 9 && !history.empty()) {
        const std::string key = nc::groupKeyOf(history[rng() % history.size()].notification);
        if (!openKeys.erase(key)) {
          openKeys.insert(key);
        }
      } else if (rng() % 8 == 0) {
        history.clear();
      }

      const std::uint32_t shownId = !history.empty() && rng() % 2 == 0 ? history[rng() % history.size()].notification.id : 0;
      const auto groups = nc::buildGroups(history, openKeys, shownId);
      bool shownLaidOut = shownId == 0;
      std::size_t total = 0;
      std::set<std::string> keys;
      for (std::size_t g = 0; g < groups.size(); ++g) {
        const nc::Group& group = groups[g];
        TEST_CHECK(!group.items.empty());
        TEST_CHECK(keys.insert(group.key).second);
        total += group.items.size();
        for (std::size_t i = 1; i < group.items.size(); ++i) {
          TEST_CHECK(group.items[i - 1]->id > group.items[i]->id);
        }
        // Sections in order; one app's messages and its quiet ones are two groups.
        TEST_CHECK(std::ranges::all_of(group.items, [&](const Notification* n) { return notificationKind(*n) == group.kind; }));
        if (g > 0) {
          const nc::Group& before = groups[g - 1];
          TEST_CHECK(before.kind < group.kind || (before.kind == group.kind && before.items.front()->id > group.items.front()->id));
        }
        const nc::GroupView view = nc::viewOf(group, 3);
        if (group.items.size() == 1) {
          TEST_CHECK(view.cards == 1 && view.peeks == 0 && !view.footer);
        } else if (group.open) {
          TEST_CHECK(view.cards == group.items.size() && view.peeks == 0 && view.footer);
        } else {
          TEST_CHECK(view.cards == 1 && view.peeks == std::min<std::size_t>(group.items.size() - 1, 2) && view.footer);
        }
        for (std::size_t i = 0; i < view.cards; ++i) {
          shownLaidOut = shownLaidOut || group.items[i]->id == shownId;
        }
      }
      TEST_CHECK(shownLaidOut);
      TEST_CHECK(total == history.size());
      for (const std::string& key : openKeys) {
        TEST_CHECK(keys.contains(key));
      }
    }
  }

} // namespace

TEST_MAIN(notification_center_model) {
  // A cleared id is out of every group.
  {
    std::deque<NotificationHistoryEntry> history;
    for (std::uint32_t id = 1; id <= 3; ++id) {
      NotificationHistoryEntry entry{};
      entry.notification.id = id;
      entry.notification.appName = id == 3 ? "Mail" : "Chat";
      history.push_back(std::move(entry));
    }
    std::set<std::string> open;
    const auto groups = nc::buildGroups(history, open, 0, {2, 3});
    TEST_CHECK(groups.size() == 1 && groups[0].items.size() == 1 && groups[0].items[0]->id == 1);
  }

  testRandomSequencesKeepInvariants();
  return 0;
}
