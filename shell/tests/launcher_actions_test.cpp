#include "core/input/key_modifiers.h"
#include "launcher/launcher_actions.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace launcher_actions;
using namespace std::chrono_literals;

namespace {

  std::vector<LauncherAction> fileActions() {
    LauncherAction with{.id = "open-with", .title = "Open With"};
    with.children = {{.id = "open-with:evince", .title = "Document Viewer"}, {.id = "open-with:gimp", .title = "GIMP"}};
    return {
        {.id = "open", .title = "Open"},
        {.id = "reveal", .title = "Reveal in Files"},
        {.id = "quick-look", .title = "Quick Look", .key = LauncherActionKey::QuickLook},
        with,
        {.id = "copy-path", .title = "Copy Path", .key = LauncherActionKey::Copy},
        {.id = "trash", .title = "Move to Trash", .key = LauncherActionKey::Delete, .danger = true},
    };
  }

  void checkKeys() {
    const auto actions = fileActions();
    TEST_CHECK(keyText(actions, 0) == "↩");
    TEST_CHECK(keyText(actions, 1) == "Ctrl ↩");
    TEST_CHECK(keyText(actions, 2) == "Ctrl Y");
    TEST_CHECK(keyText(actions, 3).empty()); // a submenu has no key
    TEST_CHECK(keyText(actions, 5) == "Ctrl Del");
    TEST_CHECK(keyText(actions, 9).empty());

    TEST_CHECK(keyFor(XKB_KEY_c, KeyMod::Ctrl, {}) == LauncherActionKey::Copy);
    TEST_CHECK(keyFor(XKB_KEY_c, 0, {}) == LauncherActionKey::None);
    TEST_CHECK(keyFor(XKB_KEY_c, KeyMod::Ctrl | KeyMod::Shift, {}) == LauncherActionKey::None);
    TEST_CHECK(keyFor(XKB_KEY_Y, KeyMod::Ctrl | KeyMod::Shift, {}) == LauncherActionKey::QuickLook);
    TEST_CHECK(keyFor(XKB_KEY_period, KeyMod::Ctrl, {}) == LauncherActionKey::Pin);
    TEST_CHECK(keyFor(XKB_KEY_Delete, KeyMod::Ctrl, {}) == LauncherActionKey::Delete);
    // In a menu of the same actions each key picks the row that shows it; Enter alone takes the selected row.
    TEST_CHECK(rowForKey(actions, XKB_KEY_Return, KeyMod::Ctrl) == 1U);
    TEST_CHECK(rowForKey(actions, XKB_KEY_y, KeyMod::Ctrl) == 2U);
    TEST_CHECK(rowForKey(actions, XKB_KEY_Delete, KeyMod::Ctrl) == 5U);
    TEST_CHECK(!rowForKey(actions, XKB_KEY_Return, 0).has_value());
    TEST_CHECK(!rowForKey({actions.front()}, XKB_KEY_Return, KeyMod::Ctrl).has_value());
    // The search text keeps its own Ctrl+C and Ctrl+Delete.
    TEST_CHECK(keyFor(XKB_KEY_c, KeyMod::Ctrl, {.selection = true}) == LauncherActionKey::None);
    TEST_CHECK(keyFor(XKB_KEY_Delete, KeyMod::Ctrl, {.selection = true}) == LauncherActionKey::None);
    TEST_CHECK(keyFor(XKB_KEY_Delete, KeyMod::Ctrl, {.caretAtEnd = false}) == LauncherActionKey::None);
  }

  void checkFind() {
    const auto actions = fileActions();
    TEST_CHECK(find(actions, "open-with:gimp") != nullptr);
    TEST_CHECK(find(actions, "nothing") == nullptr);
    const auto* copy = findKey(actions, LauncherActionKey::Copy);
    TEST_CHECK(copy != nullptr && copy->id == "copy-path");
    TEST_CHECK(findKey(actions, LauncherActionKey::Pin) == nullptr);
    TEST_CHECK(findKey(actions, LauncherActionKey::None) == nullptr);
  }

  void checkFilter() {
    const auto actions = fileActions();
    TEST_CHECK(filter(actions, "").size() == actions.size());
    TEST_CHECK(filter(actions, "  ").size() == actions.size());
    const auto trash = filter(actions, "tra");
    TEST_CHECK(trash.size() == 1 && trash.front().id == "trash");
    TEST_CHECK(filter(actions, "ath").empty()); // only word starts match
    const auto gimp = filter(actions, "open gi");
    TEST_CHECK(gimp.size() == 1 && gimp.front().id == "open-with:gimp" && gimp.front().title == "Open With: GIMP");
    TEST_CHECK(filter(actions, "OPEN").size() == 3);
  }

  void checkFirstPick() {
    const std::vector<LauncherAction> move{{.id = "move", .title = "Move to Workspace", .children = {
        {.id = "1", .title = "Workspace 1"}, {.id = "2", .title = "Workspace 2", .checked = true},
        {.id = "3", .title = "Workspace 3"}}}};
    TEST_CHECK(firstPick(move.front().children, false) == 1); // the plain list starts on the one in use
    TEST_CHECK(firstPick(filter(move, "workspace"), true) == 0);
    const std::vector<LauncherAction> here{{.id = "a", .title = "Bottom", .checked = true}, {.id = "b", .title = "Bar"}};
    TEST_CHECK(firstPick(here, true) == 1);
    TEST_CHECK(firstPick({here.front()}, true) == 0); // nothing else to change
    TEST_CHECK(firstPick({}, true) == 0 && firstPick({}, false) == 0);
  }

  void checkConfirm() {
    Confirm confirm;
    const Confirm::Clock::time_point t{};
    TEST_CHECK(!confirm.pick("restart", t));
    TEST_CHECK(confirm.armed());
    // A held key repeats without a release.
    TEST_CHECK(!confirm.pick("restart", t + 600ms));
    TEST_CHECK(!confirm.pick("restart", t + 1200ms));
    // A double press is too fast.
    confirm.keyReleased();
    TEST_CHECK(!confirm.pick("restart", t + 1300ms));
    TEST_CHECK(confirm.pick("restart", t + 1800ms));
    TEST_CHECK(!confirm.armed());
    // Another action asks for itself.
    TEST_CHECK(!confirm.pick("restart", t + 3s));
    confirm.keyReleased();
    TEST_CHECK(!confirm.pick("shutdown", t + 5s));
    confirm.keyReleased();
    TEST_CHECK(confirm.pick("shutdown", t + 6s));
  }

} // namespace

TEST_MAIN(launcher_actions) {
  checkKeys();
  checkFind();
  checkFilter();
  checkFirstPick();
  checkConfirm();
  return 0;
}
