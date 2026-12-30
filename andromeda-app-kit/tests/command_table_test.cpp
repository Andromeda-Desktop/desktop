#include "app/command_table.h"
#include "core/input/key_modifiers.h"
#include "tests/test_main.h"

#include <print>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "command_table_test: {}", what);
      ++g_failures;
    }
  }
} // namespace

TEST_MAIN(command_table) {
  CommandTable table;
  int undo = 0;
  int redo = 0;
  bool canRedo = false;
  table.add({.id = "edit.undo", .label = "Undo", .shortcut = KeyChord{XKB_KEY_z, KeyMod::Ctrl}, .run = [&] { ++undo; }});
  table.add({
      .id = "edit.redo",
      .label = "Redo",
      .shortcut = KeyChord{XKB_KEY_Z, KeyMod::Ctrl | KeyMod::Shift},
      .enabled = [&] { return canRedo; },
      .run = [&] { ++redo; },
  });

  expect(table.handleKey(XKB_KEY_z, KeyMod::Ctrl) && undo == 1, "Ctrl+Z runs undo");
  expect(!table.handleKey(XKB_KEY_z, KeyMod::Alt), "Alt+Z matches nothing");
  // With Shift held the keysym arrives as "Z" or "z" depending on the layout path; both are the same chord.
  expect(!table.handleKey(XKB_KEY_Z, KeyMod::Ctrl | KeyMod::Shift) && redo == 0, "a disabled command takes no key");
  canRedo = true;
  expect(table.handleKey(XKB_KEY_z, KeyMod::Ctrl | KeyMod::Shift) && redo == 1, "Ctrl+Shift+z runs redo");
  expect(!table.handleKey(XKB_KEY_z, KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt), "extra modifiers do not match");

  table.add({.id = "file.zap", .label = "Zap", .shortcut = KeyChord{XKB_KEY_Z, KeyMod::Ctrl}, .run = [] {}});
  expect(table.find("file.zap") != nullptr && !table.find("file.zap")->shortcut.has_value(),
         "a chord already held is dropped from the later command");
  expect(table.handleKey(XKB_KEY_z, KeyMod::Ctrl) && undo == 2, "the first owner keeps the chord");

  table.add({.id = "edit.undo", .label = "Undo Typing", .shortcut = KeyChord{XKB_KEY_z, KeyMod::Ctrl}, .run = [&] { undo += 10; }});
  expect(table.find("edit.undo")->label == "Undo Typing", "same id replaces the command");
  expect(table.handleKey(XKB_KEY_z, KeyMod::Ctrl) && undo == 12, "the replacement owns its chord again");

  int zoom = 0;
  table.add({.id = "view.zoom-in", .label = "Zoom In", .shortcut = KeyChord{XKB_KEY_plus, KeyMod::Ctrl},
             .run = [&] { ++zoom; }, .alternate = KeyChord{XKB_KEY_equal, KeyMod::Ctrl}});
  expect(table.handleKey(XKB_KEY_plus, KeyMod::Ctrl | KeyMod::Shift) && zoom == 1, "Ctrl+plus typed with Shift runs");
  expect(table.handleKey(XKB_KEY_equal, KeyMod::Ctrl) && zoom == 2, "the alternate chord runs");
  expect(!table.handleKey(XKB_KEY_equal, KeyMod::Ctrl | KeyMod::Shift | KeyMod::Alt), "Alt still blocks a symbol chord");
  canRedo = false;
  expect(!table.handleKey(XKB_KEY_Z, KeyMod::Ctrl | KeyMod::Shift), "Shift on a letter is never dropped");

  expect(!table.run("missing"), "an unknown id does not run");
  canRedo = false;
  expect(!table.run("edit.redo") && !table.isEnabled("edit.redo"), "run() honours enabled");

  CommandTable keys;
  int find = 0;
  int save = 0;
  const KeyChord ctrlF{XKB_KEY_f, KeyMod::Ctrl};
  const KeyChord ctrlS{XKB_KEY_s, KeyMod::Ctrl};
  const KeyChord ctrlG{XKB_KEY_g, KeyMod::Ctrl};
  const auto addFind = [&] {
    keys.add({.id = "edit.find", .label = "Find", .shortcut = ctrlF, .run = [&] { ++find; }});
  };
  addFind();
  keys.add({.id = "file.save", .label = "Save", .shortcut = ctrlS, .run = [&] { ++save; }});
  keys.add({.id = "view.zoom-in", .label = "Zoom In", .shortcut = KeyChord{XKB_KEY_plus, KeyMod::Ctrl}, .run = [] {},
            .alternate = KeyChord{XKB_KEY_equal, KeyMod::Ctrl}});

  expect(keys.holder(ctrlF) == keys.find("edit.find"), "holder() names the command holding a chord");
  expect(keys.holder(KeyChord{XKB_KEY_F, KeyMod::Ctrl}) == keys.find("edit.find"), "holder() ignores the case of a letter");
  expect(keys.holder(KeyChord{XKB_KEY_f, KeyMod::Ctrl | KeyMod::Shift}) == nullptr, "holder() needs the same modifiers");
  expect(keys.holder(ctrlG) == nullptr, "holder() of a free chord is null");
  expect(keys.holder(KeyChord{XKB_KEY_equal, KeyMod::Ctrl}) == keys.find("view.zoom-in"), "holder() sees an alternate chord");

  expect(keys.setShortcut("edit.find", ctrlG), "a free chord can be taken");
  expect(!keys.handleKey(XKB_KEY_f, KeyMod::Ctrl), "the old chord no longer runs the command");
  expect(keys.handleKey(XKB_KEY_g, KeyMod::Ctrl) && find == 1, "the new chord runs the command");
  expect(keys.find("edit.find")->shortcut == ctrlG, "the table shows the new shortcut");

  expect(!keys.setShortcut("edit.find", ctrlS), "a chord another command holds is refused");
  expect(keys.find("edit.find")->shortcut == ctrlG && keys.find("file.save")->shortcut == ctrlS,
         "a refused rebind changes nothing");
  expect(keys.setShortcut("edit.find", ctrlG), "setting the chord a command already holds succeeds");

  expect(keys.setShortcut("file.save", std::nullopt), "a command can be unbound");
  expect(!keys.find("file.save")->shortcut.has_value() && !keys.handleKey(XKB_KEY_s, KeyMod::Ctrl) && save == 0,
         "an unbound command takes no key");
  expect(keys.setShortcut("edit.find", ctrlS), "a chord freed by unbinding can be taken");
  expect(keys.handleKey(XKB_KEY_s, KeyMod::Ctrl) && find == 2 && save == 0, "the freed chord runs the new owner");

  addFind();
  expect(keys.find("edit.find")->shortcut == ctrlS, "a user's shortcut survives add() of the same id");
  keys.add({.id = "file.save", .label = "Save", .shortcut = ctrlG, .run = [&] { ++save; }});
  expect(!keys.find("file.save")->shortcut.has_value(), "an unbound command's default is not restored by add()");
  keys.add({.id = "file.open", .label = "Open", .shortcut = ctrlF, .run = [] {}});
  expect(keys.setShortcut("file.later", ctrlF) == false, "a chord held by a command is refused for an id not added yet");
  expect(keys.setShortcut("file.later", KeyChord{XKB_KEY_l, KeyMod::Ctrl}), "an override can be set before the command exists");
  keys.add({.id = "file.later", .label = "Later", .shortcut = ctrlS, .run = [] {}});
  expect(keys.find("file.later")->shortcut == KeyChord{XKB_KEY_l, KeyMod::Ctrl}, "an override applies to a command added later");

  keys.resetShortcut("file.save");
  expect(keys.find("file.save")->shortcut == ctrlG && keys.handleKey(XKB_KEY_g, KeyMod::Ctrl) && save == 1,
         "reset restores the shortcut add() gave, over an unbinding");
  keys.add({.id = "file.save", .label = "Save", .shortcut = ctrlG, .run = [&] { ++save; }});
  expect(keys.find("file.save")->shortcut == ctrlG, "a reset command takes no override on the next add()");
  keys.resetShortcut("edit.find");
  expect(!keys.find("edit.find")->shortcut.has_value() && keys.find("file.open")->shortcut == ctrlF,
         "reset leaves a default unbound when another command holds the chord");
  keys.resetShortcut("missing");

  const KeyChord ctrlPlus{XKB_KEY_plus, KeyMod::Ctrl};
  const KeyChord ctrlEqual{XKB_KEY_equal, KeyMod::Ctrl};
  expect(keys.setShortcut("view.zoom-in", std::nullopt), "a command with an alternate can be unbound");
  expect(!keys.find("view.zoom-in")->alternate.has_value() && keys.holder(ctrlEqual) == nullptr &&
             !keys.handleKey(XKB_KEY_equal, KeyMod::Ctrl),
         "unbinding drops the alternate chord too");
  expect(keys.setShortcut("file.later", ctrlEqual), "a chord freed by dropping an alternate can be taken");
  expect(keys.setShortcut("file.later", std::nullopt), "file.later is unbound again");
  keys.add({.id = "view.zoom-in", .label = "Zoom In", .shortcut = ctrlPlus, .run = [] {}, .alternate = ctrlEqual});
  expect(!keys.find("view.zoom-in")->shortcut.has_value() && !keys.find("view.zoom-in")->alternate.has_value(),
         "an override still owns both slots after add()");
  keys.resetShortcut("view.zoom-in");
  expect(keys.find("view.zoom-in")->shortcut == ctrlPlus && keys.find("view.zoom-in")->alternate == ctrlEqual,
         "reset restores the shortcut and the alternate");
  expect(keys.setShortcut("view.zoom-in", ctrlEqual) && !keys.find("view.zoom-in")->alternate.has_value() &&
             keys.find("view.zoom-in")->shortcut == ctrlEqual,
         "a user's chord replaces the alternate");

  const KeyChord f5{XKB_KEY_F5, 0};
  keys.add({.id = "copy.other", .label = "Copy to Other Pane", .shortcut = f5, .enabled = [] { return false; }, .run = [] {}});
  keys.add({.id = "view.reload", .label = "Reload", .shortcut = f5, .enabled = [] { return true; }, .run = [] {}});
  expect(keys.setShortcut("copy.other", std::nullopt), "one of two commands that share a chord can be unbound");
  keys.resetShortcut("copy.other");
  expect(keys.find("copy.other")->shortcut == f5 && keys.find("view.reload")->shortcut == f5,
         "reset gives back a chord that enabled rules share");

  int previous = 0;
  table.add({.id = "view.previous", .label = "Previous", .shortcut = KeyChord{XKB_KEY_Tab, KeyMod::Ctrl | KeyMod::Shift},
             .run = [&] { ++previous; }});
  expect(table.handleKey(XKB_KEY_ISO_Left_Tab, KeyMod::Ctrl | KeyMod::Shift) && previous == 1,
         "Shift+Tab arrives as ISO_Left_Tab and matches a Tab chord");
  expect(table.holder(KeyChord{XKB_KEY_ISO_Left_Tab, KeyMod::Ctrl | KeyMod::Shift}) == table.find("view.previous"),
         "holder() treats ISO_Left_Tab as Tab");

  return g_failures == 0 ? 0 : 1;
}
