#include "render/scene/accessible.h"
#include "render/scene/node.h"
#include "shell/large_text/large_text_place.h"
#include "system/accessibility_text.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/controls/input.h"

#include <format>
#include <memory>
#include <string>
#include <utility>

// Large text: where the card lands, what a long line shows, and what our own surfaces give at a point.
namespace {
  using Kind = PointedText::Kind;

  Node* add(Node& parent, float x, float y, float width, float height, const Accessible& accessible) {
    auto* node = parent.addChild(std::make_unique<Node>());
    node->setPosition(x, y);
    node->setSize(width, height);
    node->setAccessible(accessible);
    return node;
  }

  void placing() {
    const auto place = [](int x, int y, int outputWidth = 1920) {
      return placeLargeText(x, y, 480, 124, outputWidth, 1080, 24, 32, 8);
    };
    TEST_CHECK((place(100, 100) == LargeTextSpot{124, 132}));
    TEST_CHECK((place(1900, 100) == LargeTextSpot{1396, 132}));
    TEST_CHECK((place(100, 1060) == LargeTextSpot{124, 904}));
    TEST_CHECK((place(1900, 1060) == LargeTextSpot{1396, 904}));
    // No room beside the pointer: it stays on the output, below the pointer.
    TEST_CHECK((place(300, 100, 600) == LargeTextSpot{112, 132}));
    TEST_CHECK((place(500, 100, 600) == LargeTextSpot{8, 132}));
  }

  // Whatever its size and wherever its hotspot sits in the image, the pointer does not cover the card.
  void largePointer() {
    TEST_CHECK(largeTextGap(32.0F, 24, 24.0F) == 32);
    TEST_CHECK(largeTextGap(32.0F, 16, 24.0F) == 32);
    for (const int size : {24, 48, 96}) {
      for (const auto [x, y] : {std::pair{200, 200}, std::pair{1900, 200}, std::pair{200, 1060}}) {
        const LargeTextSpot card = placeLargeText(
            x, y, 480, 124, 1920, 1080, largeTextGap(24.0F, size, 24.0F), largeTextGap(32.0F, size, 24.0F), 8
        );
        TEST_CHECK(card.x >= x + size || card.x + 480 <= x - size / 2 || card.y >= y + size || card.y + 124 <= y - size / 2);
      }
    }
  }

  void lines() {
    TEST_CHECK((pointedLine("  Dear Jonas,\n", 4) == PointedText{Kind::Text, "Dear Jonas,"}));
    TEST_CHECK(pointedLine(" \n", 0).kind == Kind::Unknown);
    TEST_CHECK((pointedLine("see \xEF\xBF\xBC here", 6).text == "see  here"));
    std::string paragraph;
    for (int i = 0; i < 100; ++i) {
      paragraph += std::format("w{:02} ", i);
    }
    // The pointed word is near the start of what the card holds, which begins with a whole word.
    const PointedText far = pointedLine(paragraph, 4 * 60);
    TEST_CHECK(far.text.starts_with("\u2026w"));
    TEST_CHECK(far.text.find("w60") != std::string::npos && far.text.find("w60") < 60);
    TEST_CHECK(accessibleCharCount(far.text) <= 241);
    TEST_CHECK(pointedLine(paragraph, 0).text.starts_with("w00 "));
  }

  void ownScenes() {
    Node root;
    root.setSize(400.0F, 400.0F);
    add(root, 10, 10, 200, 40, {.role = AccessibleRole::Label, .name = "Meeting at noon"});
    Node* button = add(root, 10, 60, 100, 30, {.role = AccessibleRole::Button, .name = "Print"});
    add(*button, 5, 5, 50, 20, {.role = AccessibleRole::Label, .name = "Print label"});
    TEST_CHECK((pointedInScene(root, 20, 20) == PointedText{Kind::Text, "Meeting at noon"}));
    TEST_CHECK(pointedInScene(root, 20, 70).text == "Print");
    TEST_CHECK(pointedInScene(root, 390, 390).kind == Kind::Unknown);

    button->setOpacity(0.0F);
    TEST_CHECK(pointedInScene(root, 20, 70).kind == Kind::Unknown);

    // A row scrolled out of its list is not under the pointer.
    Node* list = add(root, 0, 100, 400, 30, {.role = AccessibleRole::List, .name = "Files"});
    list->setClipChildren(true);
    add(*list, 0, 50, 400, 30, {.role = AccessibleRole::ListItem, .name = "Scrolled out"});
    TEST_CHECK(pointedInScene(root, 20, 160).kind == Kind::Unknown);

    add(root, 0, 200, 400, 60,
        {.role = AccessibleRole::TextField,
         .name = "Note",
         .text = std::string("first line\nsecond line"),
         .offsetAtPoint = [](float, float y) { return y < 230.0F ? 2 : 14; }});
    TEST_CHECK(pointedInScene(root, 20, 210).text == "first line");
    TEST_CHECK(pointedInScene(root, 20, 240).text == "second line");

    auto* plain = static_cast<Input*>(root.addChild(std::make_unique<Input>()));
    plain->setPosition(0, 300);
    plain->setSize(200, 30);
    plain->setPlaceholder("Search");
    TEST_CHECK(pointedInScene(root, 20, 310).text == "Search");
    plain->setValue("train times");
    TEST_CHECK(pointedInScene(root, 20, 310).text == "train times");

    auto* secret = static_cast<Input*>(root.addChild(std::make_unique<Input>()));
    secret->setPosition(0, 340);
    secret->setSize(200, 30);
    secret->setPasswordMode(true);
    secret->setValue("hunter2");
    TEST_CHECK(pointedInScene(root, 20, 350) == PointedText{Kind::Secret});
    secret->setPasswordRevealed(true);
    TEST_CHECK(pointedInScene(root, 20, 350) == PointedText{Kind::Secret});
    secret->setMultiline(true);
    TEST_CHECK(pointedInScene(root, 20, 350).kind != Kind::Secret);
  }
} // namespace

TEST_MAIN(large_text) {
  placing();
  largePointer();
  lines();
  ownScenes();
  return 0;
}
