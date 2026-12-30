// The palette through its host and its field's keys: what runs, what it asks for, and where it sits after a move.
#include "app/command_palette.h"

#include "render/animation/animation_manager.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "tests/test_main.h"
#include "ui/style.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

  constexpr std::uint32_t kUp = 0xff52;
  constexpr std::uint32_t kDown = 0xff54;
  constexpr std::uint32_t kReturn = 0xff0d;
  constexpr std::uint32_t kEscape = 0xff1b;
  constexpr std::uint32_t kBackspace = 0xff08;
  constexpr float kAdvance = 5.0F;

  int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

  class StubRenderer final : public Renderer {
  public:
    TextMetrics measureText(
        std::string_view text, float fontSize, const TextFont&, float maxWidth, int, TextAlign, TextEllipsize, bool
    ) override {
      const float full = static_cast<float>(text.size()) * kAdvance;
      const float width = maxWidth > 0.0F ? std::min(full, maxWidth) : full;
      return TextMetrics{.width = width, .right = width, .bottom = fontSize, .lineCount = 1};
    }
    TextMetrics measureFont(float fontSize, const TextFont&) override { return TextMetrics{.bottom = fontSize}; }
    void measureTextCursorStops(
        std::string_view, float, const std::vector<std::size_t>& offsets, std::vector<float>& stops, const TextFont&
    ) override {
      stops.clear();
      for (const std::size_t offset : offsets) {
        stops.push_back(static_cast<float>(offset) * kAdvance);
      }
    }
    void measureTextCursorStopsWrapped(
        std::string_view, float, const std::vector<std::size_t>&, float, std::vector<TextCursorStop>&, const TextFont&
    ) override {}
    TextMetrics measureGlyph(char32_t, float) override { return {}; }
    TextureManager& textureManager() override { std::abort(); }
    [[nodiscard]] float renderScale() const noexcept override { return 1.0F; }
  };

  // A palette in a scene, laid out by its owner as an app does.
  struct Open {
    StubRenderer renderer;
    AnimationManager animations;
    std::string ran, missed;
    int closed = 0;
    std::unique_ptr<CommandPalette> ui;
    std::unique_ptr<Node> root;

    Open(std::vector<desk::palette::Item> items, CommandPalette::Host host, LayoutRect pane = {0.0F, 0.0F, 800.0F, 600.0F}) {
      host.run = [this](const desk::palette::Item& item) { ran = item.id; };
      host.close = [this] { ++closed; };
      host.relayout = [this] { layout(); };
      ui = std::make_unique<CommandPalette>(animations, std::move(items), std::vector<std::string>{}, std::move(host));
      root = ui->build(1.0F, 800.0F, 600.0F, pane, pane);
      root->setAnimationManager(&animations);
      layout();
    }
    void layout() {
      if (root != nullptr) {
        root->layout(renderer);
        ui->afterLayout(false);
      }
    }
    void press(std::uint32_t sym, std::uint32_t utf32 = 0) { ui->focusArea()->dispatchKey(sym, utf32, 0, true); }
    void type(std::string_view text) {
      for (const char c : text) {
        press(static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(c));
      }
    }
    std::string enter() {
      ran.clear();
      press(kReturn);
      return ran;
    }
  };

  std::vector<desk::palette::Item> named(int count) {
    std::vector<desk::palette::Item> items;
    for (int i = 0; i < count; ++i) {
      items.push_back({.id = std::to_string(i), .label = "row " + std::to_string(i), .glyph = "hash"});
    }
    return items;
  }

  void listsAllUnderAnEmptyText() {
    Open open(named(12), {.list = true});
    CHECK(open.enter() == "0");
    for (int i = 0; i < 30; ++i) {
      open.press(kUp);
    }
    CHECK(open.enter() == "11");
    open.press(kDown);
    CHECK(open.enter() == "10");
  }

  void staysEmptyWithoutAList() {
    Open open(named(3), {.runNoMatch = {}, .noMatch = [](const std::string&) { return CommandPalette::NoMatch{}; }});
    CHECK(open.enter().empty());
    open.type("row 2");
    CHECK(open.enter() == "2");
    open.type("zz");
    CHECK(open.enter().empty());
  }

  void asksForItemsAndTheirQuery() {
    int builds = 0;
    CommandPalette* ui = nullptr;
    std::vector<std::string> asked;
    bool symbols = false;
    std::vector<desk::palette::Item> marks;
    marks.push_back({.id = "s0", .label = "insert", .glyph = "hash"});
    marks.push_back({.id = "s1", .label = "slice", .glyph = "hash"});
    Open open(named(3), {.query = [&](const std::string& text) -> std::string {
                           asked.push_back(text);
                           if (const bool now = text.starts_with('@'); ui != nullptr && now != symbols) {
                             symbols = now;
                             ++builds;
                             ui->setItems(now ? marks : named(3));
                           }
                           return symbols ? text.substr(1) : text;
                         },
                         .text = "row",
                         .list = true});
    ui = open.ui.get();
    CHECK(asked == std::vector<std::string>{"row"});
    CHECK(open.enter() == "0");
    for (int i = 0; i < 3; ++i) {
      open.press(kBackspace);
    }
    open.type("@sli");
    CHECK(asked.back() == "@sli");
    CHECK(builds == 1);
    CHECK(open.enter() == "s1");
  }

  void keepsTheRowWhenItsItemsChange() {
    Open open(named(3), {.list = true});
    open.press(kUp);
    auto items = named(3);
    items.insert(items.begin(), {.id = "new", .label = "row new", .glyph = "hash"});
    open.ui->setItems(items);
    CHECK(open.enter() == "1");
    open.ui->setItems({});
    CHECK(open.enter().empty());
  }

  void movesWithItsPane() {
    const auto inside = [](Open& open, LayoutRect pane) {
      float x = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(open.ui->focusArea(), x, y);
      const InputArea& field = *open.ui->focusArea();
      const float inset = Tokens::spaceP8;
      return x >= pane.x + inset && x + field.width() <= pane.x + pane.width - inset &&
             y >= pane.y + pane.height - inset - Tokens::sizeControlL && y + field.height() <= pane.y + pane.height - inset;
    };
    Open open(named(12), {.list = true});
    open.ui->setHelp("help");
    open.layout();
    CHECK(inside(open, {0.0F, 0.0F, 800.0F, 600.0F}));
    open.type("1");
    const LayoutRect half{400.0F, 40.0F, 400.0F, 500.0F};
    open.ui->place(800.0F, 540.0F, half, half);
    open.layout();
    CHECK(inside(open, half));
    CHECK(open.enter() == "1"); // the text still ranks
    const LayoutRect moved{300.0F, 40.0F, 400.0F, 500.0F};
    open.ui->slide(moved, moved);
    CHECK(inside(open, moved));
    open.type("1"); // new rows under the slide
    CHECK(open.enter() == "11");
    open.ui->slide(half, half);
    CHECK(inside(open, half));
  }

  void closesOnceAndThenIsSilent() {
    Open open(named(3), {.list = true});
    open.press(kEscape);
    CHECK(open.closed == 1);
    bool gone = false;
    open.ui->shrink([&gone] { gone = true; });
    open.ui->focusArea()->dispatchFocusLoss();
    CHECK(open.enter().empty());
    CHECK(open.closed == 1);
    auto now = std::chrono::steady_clock::now();
    for (int i = 0; i < 200 && !gone; ++i) {
      open.animations.tickAt(now += std::chrono::milliseconds(16));
    }
    CHECK(gone);
  }

  void keepsTab() {
    Open open(named(1), {.list = true});
    CHECK(open.ui->focusArea()->capturesTab());
  }

} // namespace

TEST_MAIN(command_palette) {
  listsAllUnderAnEmptyText();
  staysEmptyWithoutAList();
  asksForItemsAndTheirQuery();
  keepsTheRowWhenItsItemsChange();
  movesWithItsPane();
  closesOnceAndThenIsSilent();
  keepsTab();
  if (failures == 0) {
    std::puts("command_palette: ok");
  }
  return failures == 0 ? 0 : 1;
}
