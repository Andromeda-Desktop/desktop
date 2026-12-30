// A row of the list itself that is gone after a rebuild closes in the new list and then leaves it.
#include "shell/list_reflow.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

TEST_MAIN(list_reflow) {
  AnimationManager animations;
  ScrollView viewport;
  viewport.setFrameSize(300.0F, 300.0F);
  Node* list = viewport.content();
  viewport.setAnimationManager(&animations);
  ListReflow reflow;
  const auto show = [&](const std::vector<std::string>& keys) {
    reflow.take(viewport, *list);
    float y = 0.0F;
    for (const std::string& key : keys) {
      auto row = std::make_unique<Node>();
      row->setFrameSize(300.0F, 50.0F);
      row->setPosition(0.0F, y);
      y += 50.0F;
      reflow.add(key, row.get());
      list->addChild(std::move(row));
    }
    reflow.built();
    reflow.beforeLayout();
    reflow.afterLayout(&animations);
  };

  show({"messages", "calendar", "mail"});
  TEST_CHECK(list->children().size() == 3);
  show({"messages", "mail"});
  TEST_CHECK(list->children().size() == 3); // "calendar" closes its height first
  // Back while it closes: the row that leaves goes at once and the new one takes over.
  show({"messages", "calendar", "mail"});
  TEST_CHECK(list->children().size() == 3);
  show({});
  TEST_CHECK(list->children().size() == 3);

  auto clock = std::chrono::steady_clock::now();
  for (int at = 0; at < 3000; at += 16) {
    clock += std::chrono::milliseconds(16);
    animations.tickAt(clock);
  }
  TEST_CHECK(list->children().empty());
  reflow.clear();
  return 0;
}
