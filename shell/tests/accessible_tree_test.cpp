#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <memory>

// The bridge walks this tree: unexposed containers vanish, their exposed children join the nearest exposed
// ancestor, focus comes from the input area under an exposed node, hidden branches are not showing.
TEST_MAIN(accessible_tree) {
  Node root;
  root.setAccessible({.role = AccessibleRole::Window, .name = "Launcher"});

  auto* box = root.addChild(std::make_unique<Node>());
  box->setPosition(10.0F, 20.0F);

  auto* list = box->addChild(std::make_unique<Node>());
  list->setAccessible({.role = AccessibleRole::List});

  auto* row = list->addChild(std::make_unique<Node>());
  row->setAccessible({.role = AccessibleRole::ListItem, .name = "Firefox"});
  auto* area = static_cast<InputArea*>(row->addChild(std::make_unique<InputArea>()));
  area->setFocusable(true);

  auto* unnamed = list->addChild(std::make_unique<Node>());
  unnamed->setAccessible({.role = AccessibleRole::Button});

  auto* hidden = root.addChild(std::make_unique<Node>());
  hidden->setVisible(false);
  auto* hiddenLabel = hidden->addChild(std::make_unique<Node>());
  hiddenLabel->setAccessible({.role = AccessibleRole::Label, .name = "Hint"});

  // The lock screen's password field: laid out and focused, but drawn by the column on top.
  auto* transparent = root.addChild(std::make_unique<Node>());
  transparent->setOpacity(0.0F);
  auto* field = transparent->addChild(std::make_unique<Node>());
  field->setAccessible({.role = AccessibleRole::TextField, .name = "Password"});

  std::vector<AccessibleEntry> tree = buildAccessibleTree(root);
  TEST_CHECK(tree.size() == 6 && tree[5].node == field && !tree[5].showing);
  field->accessibleState().drawnElsewhere = true;
  TEST_CHECK(buildAccessibleTree(root)[5].showing);
  field->setVisible(false);
  TEST_CHECK(!buildAccessibleTree(root)[5].showing);
  root.removeChild(transparent);

  tree = buildAccessibleTree(root);
  TEST_CHECK(tree.size() == 5);
  TEST_CHECK(tree[0].node == &root);
  TEST_CHECK(tree[1].node == list && tree[1].parent == 0);
  TEST_CHECK(tree[2].node == row && tree[2].parent == 1);
  TEST_CHECK(tree[3].node == unnamed && tree[3].parent == 1);
  TEST_CHECK(tree[4].node == hiddenLabel && tree[4].parent == 0);
  TEST_CHECK((tree[0].children == std::vector<int>{1, 4}));
  TEST_CHECK((tree[1].children == std::vector<int>{2, 3}));
  TEST_CHECK(tree[1].x == 10.0F && tree[1].y == 20.0F);
  TEST_CHECK(tree[2].focusable && !tree[2].focused);
  TEST_CHECK(!tree[3].focusable);
  TEST_CHECK(tree[2].showing && !tree[4].showing);

  const std::vector<const Node*> missing = unnamedAccessibles(tree);
  TEST_CHECK(missing.size() == 1 && missing.front() == unnamed);

  // A control that takes the keyboard and has no role is a gap too; a hidden one or one that is off is not.
  auto* untold = static_cast<InputArea*>(box->addChild(std::make_unique<InputArea>()));
  untold->setFocusable(true);
  std::vector<AccessibleGap> gaps = accessibleGaps(root);
  TEST_CHECK(gaps.size() == 2);
  TEST_CHECK(gaps[0].node == unnamed && gaps[0].role == AccessibleRole::Button && gaps[0].inside == "Launcher");
  TEST_CHECK(gaps[1].node == untold && gaps[1].role == AccessibleRole::None);
  untold->setEnabled(false);
  TEST_CHECK(accessibleGaps(root).size() == 1);
  untold->setEnabled(true);
  untold->setVisible(false);
  TEST_CHECK(accessibleGaps(root).size() == 1);
  box->removeChild(untold);

  // A button's visible labels name it; a name of its own wins, and a field never tells what it holds.
  const auto label = [&](const char* text) {
    auto* node = unnamed->addChild(std::make_unique<Node>());
    node->setAccessible({.role = AccessibleRole::Label, .name = text});
    return node;
  };
  label("Wi-Fi");
  label("Home");
  label("Hint")->setVisible(false);
  TEST_CHECK(accessibleName(*unnamed) == "Wi-Fi, Home" && accessibleGaps(root).empty());
  unnamed->accessibleState().role = AccessibleRole::PasswordField;
  TEST_CHECK(accessibleName(*unnamed).empty());
  unnamed->accessibleState() = {.role = AccessibleRole::Button, .name = "Network"};
  TEST_CHECK(accessibleName(*unnamed) == "Network");

  // A switch without a name takes its row's title, never the text of another control.
  auto* line = box->addChild(std::make_unique<Node>());
  auto* title = line->addChild(std::make_unique<Node>());
  title->setAccessible({.role = AccessibleRole::Label, .name = "Night Light"});
  line->addChild(std::make_unique<Node>())->setAccessible({.role = AccessibleRole::Label, .name = "Until sunrise"});
  auto* toggle = line->addChild(std::make_unique<Node>());
  toggle->setAccessible({.role = AccessibleRole::ToggleButton});
  auto* second = line->addChild(std::make_unique<Node>());
  second->setAccessible({.role = AccessibleRole::ToggleButton});
  TEST_CHECK(accessibleName(*toggle) == "Night Light" && accessibleName(*second).empty());
  box->removeChild(line);

  // A list is where its keys go, not its scrollbar.
  auto* bar = static_cast<InputArea*>(list->insertChildAt(0, std::make_unique<InputArea>()));
  bar->setOnClick([](const InputArea::PointerData&) {});
  auto* keys = static_cast<InputArea*>(list->addChild(std::make_unique<InputArea>()));
  keys->setFocusable(true);
  TEST_CHECK(accessibleInputSource(*list) == keys);
  list->removeChild(bar);
  list->removeChild(keys);
  // What AT-SPI reads moves the generation; a paint-only change does not, so a spinner or video rebuilds no tree.
  const auto moves = [](auto&& change) {
    const auto before = Node::accessibleGeneration();
    change();
    return Node::accessibleGeneration() != before;
  };
  TEST_CHECK(!moves([&] { box->setRotation(0.5F); }));
  TEST_CHECK(!moves([&] { box->setOpacity(0.5F); }));
  TEST_CHECK(!moves([&] { box->markPaintDirty(); }));
  TEST_CHECK(moves([&] { box->setOpacity(0.0F); }));
  TEST_CHECK(moves([&] { box->setOpacity(1.0F); }));
  TEST_CHECK(moves([&] { box->setPosition(11.0F, 20.0F); }));
  TEST_CHECK(moves([&] { row->accessibleState().name = "Files"; }));
  TEST_CHECK(moves([&] { list->addChild(std::make_unique<Node>()); }));
  TEST_CHECK(moves([&] { area->setFocusable(false); }));
  return 0;
}
