#pragma once

#include "ui/controls/flex.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Label;
class Renderer;

// The shapes a setting takes on a page in its box: grey pieces side by side, each as small as what it holds. A choice
// is a row of pictures, an amount a slider, an on or off thing one small piece.
namespace settings::pieces {

  // Up to `columns` equal columns, fewer while one would be narrower than `minColumn` (surface px); a row's pieces are
  // equally high.
  class Grid final : public Flex {
  public:
    Grid(std::size_t columns, float gap, float minColumn);

  protected:
    void doLayout(Renderer& renderer) override;
    LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override;
    void doArrange(Renderer& renderer, const LayoutRect& rect) override;

  private:
    float place(Renderer& renderer, float width, bool arrangeChildren);

    std::size_t m_columns;
    float m_minColumn;
  };

  // Two columns of titled pieces, or three or four of small ones; never more than there are pieces.
  [[nodiscard]] std::unique_ptr<Grid> pairs(float scale);
  [[nodiscard]] std::unique_ptr<Grid> thirds(float scale);
  [[nodiscard]] std::unique_ptr<Grid> quarters(float scale);

  // The quiet line over a group of pieces.
  [[nodiscard]] std::unique_ptr<Flex> heading(std::string text, float scale);

  // Tight for a lone slider, which brings its own room.
  enum class Room : std::uint8_t { Full, Tight };
  // A name over its control.
  [[nodiscard]] std::unique_ptr<Flex>
  titled(std::string title, std::unique_ptr<Node> control, float scale, Room room = Room::Full);
  // A name and its control in one line; `glyph` may be empty.
  [[nodiscard]] std::unique_ptr<Flex>
  line(std::string_view glyph, std::string title, std::unique_ptr<Node> control, float scale);

  struct PictureChoice {
    std::string value;
    std::string label;
    bool selected = false;
    // Draws the picture `width` surface px wide.
    std::function<std::unique_ptr<Node>(float width)> draw;
  };
  inline constexpr float kChoiceWidth = 80.0F;
  inline constexpr float kChoiceHeight = 50.0F;
  // One picture per option, the chosen one ringed; they are drawn smaller where `width` each finds no room.
  [[nodiscard]] std::unique_ptr<Flex> pictures(
      std::vector<PictureChoice> choices, float scale, std::function<void(std::string value)> choose,
      float width = kChoiceWidth
  );

  struct Amount {
    double value = 0.0;
    double min = 0.0;
    double max = 1.0;
    double step = 0.01;
    std::string name; // for a screen reader
    std::unique_ptr<Node> low;
    std::unique_ptr<Node> high;
    std::function<void(double)> moved;  // while dragging
    std::function<double(double)> rest; // where it comes to rest when let go there
    std::function<void(double)> commit; // once it rests
  };
  // A slider between what its ends mean.
  [[nodiscard]] std::unique_ptr<Flex> amount(Amount amount, float scale);
  [[nodiscard]] std::unique_ptr<Node> amountWord(std::string text, float scale);

} // namespace settings::pieces
