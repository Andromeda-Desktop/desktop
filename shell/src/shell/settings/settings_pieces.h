#pragma once

#include "ui/controls/flex.h"
#include "ui/palette.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class Label;
class Renderer;
class Slider;

// The shapes a setting takes on a page in its box: grey pieces side by side, each as small as what it holds. A choice
// is a row of pictures, an amount a slider, an on or off thing one small piece.
namespace settings::pieces {

  // The grey plate every piece stands on. With one arrow in it, a press anywhere on it opens what the arrow does.
  class Piece final : public Flex {};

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

  // What `heading` makes: a search that finds one brings it to the top of the page.
  class Heading final : public Flex {};
  // The quiet line over a group of pieces; `trailing` at its end, for a switch that speaks for them all.
  [[nodiscard]] std::unique_ptr<Flex> heading(std::string text, float scale, std::unique_ptr<Node> trailing = nullptr);
  // The quiet line under them.
  [[nodiscard]] std::unique_ptr<Flex> note(std::string text, float scale, ColorRole color = ColorRole::Label2);

  // A piece for whatever the caller adds, one under the other.
  [[nodiscard]] std::unique_ptr<Flex> piece(float scale);
  // Something to read: a value over what it is.
  [[nodiscard]] std::unique_ptr<Flex> figure(std::string value, std::string caption, float scale);

  // Tight for a lone slider, which brings its own room.
  enum class Room : std::uint8_t { Full, Tight };
  // A name over its control; `trailing` at the end of the name's line.
  [[nodiscard]] std::unique_ptr<Flex> titled(
      std::string title, std::unique_ptr<Node> control, float scale, Room room = Room::Full,
      std::unique_ptr<Node> trailing = nullptr
  );
  // A name and its control in one line; `glyph` may be empty, and without a name the control takes the room.
  [[nodiscard]] std::unique_ptr<Flex>
  line(std::string_view glyph, std::string title, std::unique_ptr<Node> control, float scale);

  // An app: its picture and name with a small `action` at the end, over its control; both may be missing.
  [[nodiscard]] std::unique_ptr<Flex>
  app(std::unique_ptr<Node> icon, std::string label, std::unique_ptr<Node> action, std::unique_ptr<Node> control,
      float scale);

  // One device or network to pick; `detail` is quiet, at the end.
  struct ListRow {
    std::string_view glyph;
    std::string label;
    std::string detail;
    bool chosen = false;
    std::function<void()> press; // empty for a row that does nothing
  };
  [[nodiscard]] std::unique_ptr<Node> listRow(ListRow row, float scale);
  // A name over such rows, which reach nearer to the piece's edges, and at its foot what belongs to the chosen one.
  [[nodiscard]] std::unique_ptr<Flex>
  listed(std::string title, std::vector<ListRow> rows, std::unique_ptr<Node> foot, float scale);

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

  // One of several that can be on together.
  struct Chip {
    std::string label;
    bool on = false;
    std::function<void()> press;
  };
  [[nodiscard]] std::unique_ptr<Flex> chips(std::vector<Chip> chips, float scale);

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
    bool enabled = true;
    Slider** out = nullptr;
  };
  // A slider between what its ends mean.
  [[nodiscard]] std::unique_ptr<Flex> amount(Amount amount, float scale);
  [[nodiscard]] std::unique_ptr<Node> amountWord(std::string text, float scale);

} // namespace settings::pieces
