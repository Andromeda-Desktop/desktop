#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "dock/dock_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <linux/input-event-codes.h>
#include <memory>
#include <utility>

namespace {
  using namespace shell::dock;

  DockSnapshot snapshot(bool held) {
    DockSnapshot row;
    row.pinnedCount = 2;
    for (const char* id : {"dev.andromeda.Files.desktop", "dev.andromeda.Terminal.desktop"}) {
      auto& app = row.items.emplace_back();
      app.entry.id = id;
    }
    if (held) row.items.emplace_back().stack = Stack::Held;
    return row;
  }

  // Model a row replacement using real scene objects. A release must not be turned into a second, synthetic press.
  struct Fixture {
    Node root;
    InputDispatcher dispatcher;
    DockSnapshot current = snapshot(true);
    InputArea* first = nullptr;
    bool dirty = false;
    int clicks = 0;

    Fixture() {
      root.setSize(100, 100);
      dispatcher.setSceneRoot(&root);
      rebuild();
      dispatcher.pointerEnter(15, 15, 1);
    }
    void rebuild() {
      if (first) root.removeChild(first);
      first = static_cast<InputArea*>(root.addChild(std::make_unique<InputArea>()));
      first->setSize(40, 40);
      first->setOnClick([this](const InputArea::PointerData& data) {
        TEST_CHECK(data.serial == 7);
        ++clicks;
      });
    }
    void press(bool touch) {
      TEST_CHECK(dispatcher.pointerButton(15, 15, BTN_LEFT, true, 7, 100, touch));
      TEST_CHECK(dispatcher.pointerCaptured() && first->pressed());
    }
    void release(bool touch, float x = 15) {
      (void)dispatcher.pointerButton(x, 15, BTN_LEFT, false, 8, 104, touch);
    }
    void update(DockSnapshot next, bool shelfRefresh = true) {
      dirty = shelfRefresh;
      if (applyDockSnapshot(current, std::move(next), dirty, dispatcher.pointerCaptured() && first->pressed())) {
        rebuild();
      }
    }
  };
} // namespace

TEST_MAIN(dock_shelf_press) {
  for (const bool touch : {false, true}) {
    Fixture f;
    f.press(touch);
    f.update(snapshot(true)); // thumbnail or fan changed with no count change
    f.update(snapshot(false)); // last file expired; stack would shrink
    TEST_CHECK(f.dirty && f.current.items.size() == 3 && f.first->pressed());
    f.release(touch);
    TEST_CHECK(f.clicks == 1);
    f.update(snapshot(false));
    TEST_CHECK(!f.dirty && f.current.items.size() == 2);
    f.press(touch);
    f.update(snapshot(true)); // first file arrived
    f.release(touch, 65); // outside
    TEST_CHECK(f.clicks == 1);
    f.update(snapshot(true));
    TEST_CHECK(!f.dirty && f.current.items.size() == 3);
    f.press(touch);
    f.update(snapshot(false));
    f.dispatcher.pointerLeave();
    f.update(snapshot(false));
    TEST_CHECK(!f.dirty && f.clicks == 1);
  }

  {
    Fixture f;
    f.press(false);
    f.update(snapshot(true));
    f.update(snapshot(false), false); // lock or teardown: remove the Shelf immediately
    TEST_CHECK(!f.dirty && !f.dispatcher.pointerCaptured());
    f.release(false);
    TEST_CHECK(f.clicks == 0);
  }

  for (const auto& change : {
           +[](DockSnapshot& next) { std::swap(next.items[0], next.items[1]); },
           +[](DockSnapshot& next) { next.items.erase(next.items.begin()); --next.pinnedCount; },
           +[](DockSnapshot& next) { next.items[0].entry.id = "other.desktop"; },
           +[](DockSnapshot& next) { ++next.sourceSerial; },
       }) {
    Fixture f;
    f.press(false);
    auto next = snapshot(false);
    change(next);
    f.update(std::move(next));
    TEST_CHECK(!f.dirty && !f.dispatcher.pointerCaptured());
    f.release(false);
    TEST_CHECK(f.clicks == 0);
  }
  return 0;
}
