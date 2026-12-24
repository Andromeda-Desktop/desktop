#pragma once

#include "render/core/render_styles.h"
#include "ui/controls/label.h"
#include "ui/palette.h"

#include <functional>
#include <memory>
#include <string>

class Box;
class Button;
class Flex;
class Node;

// What every page is put together from. Black is what is ahead and who is
// awake, blue the one thing to act on, grey what is free, over or asleep.
namespace time_parts {

  // Label 1 without its transparency: blocks of it lie on marks and tracks.
  [[nodiscard]] ColorSpec ink();
  [[nodiscard]] ColorSpec onInk(float alpha = 1.0F);
  inline constexpr float kSecond = 0.72F; // of the second line on ink and on blue

  // The app's blue while the user has the desktop's own accent, else the accent
  // they chose.
  void takeBlue();

  struct Text {
    float size = 13.0F; // logical px
    FontWeight weight = FontWeight::Normal;
    ColorSpec color = colorSpecFromRole(ColorRole::Label1);
    int lines = 1;
  };
  [[nodiscard]] std::unique_ptr<Label> text(std::string value, const Text& style, float scale);

  // A drawing with places instead of a layout; every number is in logical px.
  class Sheet {
  public:
    Sheet(Node& node, float scale) : m_node(node), m_scale(scale) {}

    Box& box(float x, float y, float width, float height, float radius, const ColorSpec& color, int z = 0);
    // The text's line box is centred on `middle`. Center and End: `x` is the
    // middle and the end of the text.
    Label& text(
        float x, float middle, std::string value, const Text& style, float width, TextAlign align = TextAlign::Start,
        int z = 0
    );
    void symbol(float x, float middle, const std::string& name, float size, const ColorSpec& color, int z = 0);
    Node& add(std::unique_ptr<Node> child, float x, float y, int z = 0);

    [[nodiscard]] float scale() const noexcept { return m_scale; }

  private:
    Node& m_node;
    float m_scale;
  };

  [[nodiscard]] std::unique_ptr<Flex> heading(const std::string& title, const std::string& note, float scale);
  [[nodiscard]] std::unique_ptr<Node> line(float scale);
  // "16:30", a calendar's sign, the title over a note, and a note at the end;
  // `line` over it.
  struct Row {
    std::string time;
    std::string symbol;
    std::string title;
    std::string note;
    std::string end;
    bool faded = false;
  };
  [[nodiscard]] std::unique_ptr<Flex> row(const Row& content, bool above, float s);
  // The black card with the one thing to do: a blue disc, two lines, a blue
  // button.
  struct Hero {
    std::string symbol;
    std::string title;
    std::string note;
    std::string action; // empty: none
    std::function<void()> onAction;
    Label** titleOut = nullptr;
    Label** noteOut = nullptr;
  };
  [[nodiscard]] std::unique_ptr<Flex> hero(Hero content, float s);

} // namespace time_parts
