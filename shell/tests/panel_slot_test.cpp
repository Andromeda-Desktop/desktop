#include "shell/panel/panel.h"
#include "shell/panel/panel_manager.h"
#include "shell/panel/panel_slot.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <memory>

namespace {

  struct Made {
    int number = 0;
  };
  using Slot = PanelSlot<Made>;

  void builtOnceByTheFirstBuild() {
    int calls = 0;
    Slot slot(Slot::Factory([&calls] { return std::make_unique<Made>(++calls); }));
    TEST_CHECK(slot.built() == nullptr);
    TEST_CHECK(calls == 0);
    Made* first = slot.build("made");
    TEST_CHECK(first != nullptr && first->number == 1);
    TEST_CHECK(slot.build("made") == first);
    TEST_CHECK(slot.built() == first);
    TEST_CHECK(calls == 1);
  }

  void nullFactoryLeavesNothingAndIsAskedAgain() {
    int calls = 0;
    Slot slot(Slot::Factory([&calls]() -> std::unique_ptr<Made> {
      return ++calls == 1 ? nullptr : std::make_unique<Made>(calls);
    }));
    TEST_CHECK(slot.build("made") == nullptr);
    TEST_CHECK(slot.built() == nullptr);
    Made* second = slot.build("made");
    TEST_CHECK(second != nullptr && second->number == 2);
  }

  void aFactoryThatAsksForItselfBuildsOnce() {
    int calls = 0;
    Slot* self = nullptr;
    Slot slot(Slot::Factory([&] {
      ++calls;
      TEST_CHECK(self->build("made") == nullptr);
      return std::make_unique<Made>(calls);
    }));
    self = &slot;
    TEST_CHECK(slot.build("made") != nullptr);
    TEST_CHECK(calls == 1);
  }

  void sealedSlotBuildsNothing() {
    int calls = 0;
    Slot waiting(Slot::Factory([&calls] { return std::make_unique<Made>(++calls); }));
    waiting.seal();
    TEST_CHECK(waiting.build("made") == nullptr);
    TEST_CHECK(calls == 0);

    Slot finished(std::make_unique<Made>(7));
    finished.seal();
    TEST_CHECK(finished.build("made") != nullptr && finished.built()->number == 7);
  }

  // No display: a factory that returns none ends every open before a surface is needed.
  void managerAsksAFactoryOnlyToOpen() {
    PanelManager manager;
    int calls = 0;
    int persistentCalls = 0;
    manager.registerPanel("sheet", [&calls]() -> std::unique_ptr<Panel> {
      ++calls;
      return nullptr;
    });
    manager.registerPanel(
        "stays",
        [&persistentCalls]() -> std::unique_ptr<Panel> {
          ++persistentCalls;
          return nullptr;
        },
        PanelHosting::Persistent
    );

    TEST_CHECK(std::ranges::contains(manager.availablePanelIds(), "sheet"));
    TEST_CHECK(std::ranges::contains(manager.availablePanelIds(), "stays"));
    for (const char* id : {"sheet", "stays"}) {
      TEST_CHECK(!manager.isOpenPanel(id));
      manager.refreshPanel(id);
      manager.closePanelById(id);
    }
    manager.onIconThemeChanged();
    TEST_CHECK(calls == 0 && persistentCalls == 0);

    manager.openPanel("sheet");
    TEST_CHECK(calls == 1);
    TEST_CHECK(!manager.isOpen() && manager.activePanel() == nullptr && manager.activePanelId().empty());

    manager.stopBuildingPanels();
    manager.openPanel("sheet");
    TEST_CHECK(calls == 1);
    manager.unregisterPanel("sheet");
    manager.unregisterPanel("stays");
    TEST_CHECK(manager.availablePanelIds().empty());
  }

} // namespace

TEST_MAIN(panel_slot) {
  managerAsksAFactoryOnlyToOpen();
  builtOnceByTheFirstBuild();
  nullFactoryLeavesNothingAndIsAskedAgain();
  aFactoryThatAsksForItselfBuildsOnce();
  sealedSlotBuildsNothing();
  return 0;
}
