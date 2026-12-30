// A session row's drag ends once: with the release, or when the pointer is taken away while the button is down.
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "tests/test_main.h"
#include "ui/controls/status_row.h"

#include <cstdio>
#include <linux/input-event-codes.h>
#include <memory>
#include <vector>

namespace {

int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using Phase = StatusRow::DragPhase;

struct Scene {
  Node root;
  InputDispatcher input;
  std::vector<Phase> phases;
  int clicks = 0;

  Scene() {
    root.setSize(400.0F, 200.0F);
    auto row = std::make_unique<StatusRow>(1.0F);
    row->setSize(200.0F, 48.0F);
    row->setOnDrag([this](Phase phase, float, float) { phases.push_back(phase); });
    row->setOnClick([this] { ++clicks; });
    fit(*row, 200.0F, 48.0F);
    root.addChild(std::move(row));
    input.setSceneRoot(&root);
  }

  // No renderer lays the row out here: its pointer area takes the row's size, as its layout gives it.
  static void fit(Node& row, float width, float height) {
    for (const auto& child : row.children()) {
      if (dynamic_cast<InputArea*>(child.get()) != nullptr) child->setSize(width, height);
    }
  }

  void press() {
    input.pointerEnter(20.0F, 20.0F, 1);
    (void)input.pointerButton(20.0F, 20.0F, BTN_LEFT, true, 0, 0, false);
  }
  void release(float x, float y) { (void)input.pointerButton(x, y, BTN_LEFT, false, 0, 0, false); }
};

void releaseDrops() {
  Scene s;
  s.press();
  s.input.pointerMotion(60.0F, 20.0F, 0);
  s.release(60.0F, 20.0F);
  CHECK((s.phases == std::vector{Phase::Move, Phase::Drop}));
  CHECK(s.clicks == 0);
}

void takenPointerCancels() {
  Scene s;
  s.press();
  s.input.pointerMotion(60.0F, 20.0F, 0);
  s.input.pointerLeave();
  CHECK((s.phases == std::vector{Phase::Move, Phase::Cancel}));
  // Back with no button down, then a plain click.
  s.input.pointerEnter(20.0F, 20.0F, 2);
  s.input.pointerMotion(80.0F, 20.0F, 0);
  CHECK(s.phases.size() == 2);
  s.press();
  s.release(20.0F, 20.0F);
  CHECK(s.phases.size() == 2);
  CHECK(s.clicks == 1);
}

// Taken before the drag began: the press is forgotten.
void takenPressStartsNoDrag() {
  Scene s;
  s.press();
  s.input.pointerLeave();
  s.input.pointerEnter(20.0F, 20.0F, 2);
  s.input.pointerMotion(80.0F, 20.0F, 0);
  CHECK(s.phases.empty());
}

} // namespace

TEST_MAIN(row_drag) {
  releaseDrops();
  takenPointerCancels();
  takenPressStartsNoDrag();
  if (failures > 0) return 1;
  std::puts("row drag: ok");
  return 0;
}
