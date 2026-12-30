// A piece with one arrow opens wherever it is pressed, but for its other controls.
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_page_rows.h"
#include "shell/settings/settings_pieces.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "ui/builders.h"
#include "ui/controls/toggle.h"

#include <cstdlib>
#include <memory>

namespace {

  class StubRenderer : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont&, float, int, TextAlign, TextEllipsize, bool
    ) override {
      return TextMetrics{.width = 6.0F * static_cast<float>(text.size()), .bottom = fontSize};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>&, std::vector<float>&, const TextFont&
    ) override {}
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float fontSize) override {
      return TextMetrics{.width = fontSize, .bottom = fontSize};
    }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  constexpr float kWidth = 300.0F;

  std::unique_ptr<Node> name(const char* text) {
    return ui::label({.text = text, .fontSize = 14.0F, .flexGrow = 1.0F});
  }

  // Presses the middle of every `step` px of `piece` and returns how many opened it; `skip` takes its own presses.
  void pressAll(Flex& piece, const Node* skip, const int& opened) {
    StubRenderer renderer;
    settings::SettingsControlFactory::bindRowClicks(piece);
    piece.setSize(kWidth, 0.0F);
    piece.layout(renderer);
    TEST_CHECK(piece.height() > 0.0F);
    int presses = 0;
    for (float y = 2.0F; y < piece.height(); y += 4.0F) {
      for (float x = 2.0F; x < kWidth; x += 4.0F) {
        Node* hit = Node::hitTest(&piece, x, y);
        bool own = false;
        InputArea* area = nullptr;
        for (Node* node = hit; node != nullptr; node = node->parent()) {
          own = own || node == skip;
          area = area != nullptr ? area : dynamic_cast<InputArea*>(node);
        }
        if (own) {
          continue;
        }
        const int before = opened;
        TEST_CHECK(area != nullptr);
        if (area != nullptr) {
          TEST_CHECK(area->activate());
        }
        TEST_CHECK(opened == before + 1);
        ++presses;
      }
    }
    TEST_CHECK(presses > 0);
  }

} // namespace

TEST_MAIN(settings_tile_open) {
  int opened = 0;
  const auto arrow = [&opened] { return settings::page_rows::chevronButton("Open", 1.0F, [&opened] { ++opened; }); };

  // The arrow beside the name, a line under both: a focus on Notifications.
  auto focus = settings::pieces::app(name("*"), "Work", arrow(), name("2 apps break through"), 1.0F);
  pressAll(*focus, nullptr, opened);

  // A switch and the arrow in the same line: an app on Notifications.
  auto line = ui::row({.gap = 8.0F, .fillWidth = true});
  line->addChild(name("Files"));
  Node* toggle = line->addChild(ui::toggle({.checked = true, .scale = 1.0F}));
  line->addChild(arrow());
  auto app = settings::pieces::line({}, {}, std::move(line), 1.0F);
  pressAll(*app, toggle, opened);

  return EXIT_SUCCESS;
}
