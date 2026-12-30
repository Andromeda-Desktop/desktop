#include "shell/settings/settings_pieces.h"

#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_selection_style.h"
#include "tokens/range.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <utility>

namespace settings::pieces {
  namespace {

    constexpr float kPairMin = 300.0F;
    constexpr float kThirdMin = 200.0F;
    constexpr float kQuarterMin = 168.0F;

    // The pictures of a choice, redrawn at the width there is.
    class PictureRow final : public Flex {
    public:
      PictureRow(float naturalWidth, float ring) : m_natural(naturalWidth), m_ring(ring), m_width(naturalWidth) {}

      void addPicture(std::unique_ptr<Node> cell, Button& tile, std::function<std::unique_ptr<Node>(float)> draw) {
        m_pictures.push_back({.tile = &tile, .picture = tile.addChild(draw(m_natural)), .draw = std::move(draw)});
        addChild(std::move(cell));
      }

      // A picture's room with nothing in it, at the end of a short row.
      void addEmptyPlace() { m_places.push_back(static_cast<Flex*>(addChild(ui::column({})))); }

    protected:
      LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
        if (constraints.hasExactWidth()) {
          fit(constraints.maxWidth);
        }
        return Flex::doMeasure(renderer, constraints);
      }

      void doLayout(Renderer& renderer) override {
        fit(width());
        Flex::doLayout(renderer);
      }

    private:
      struct Shown {
        Button* tile;
        Node* picture;
        std::function<std::unique_ptr<Node>(float)> draw;
      };

      void fit(float available) {
        available -= paddingLeft() + paddingRight();
        if (m_pictures.empty() || available <= 0.0F) {
          return;
        }
        const auto count = static_cast<float>(m_pictures.size() + m_places.size());
        const float room = std::floor((available - gap() * (count - 1.0F)) / count - 2.0F * m_ring);
        const float width = std::clamp(room, 1.0F, m_natural);
        for (Flex* place : m_places) {
          place->setMinWidth(width + m_ring + m_ring);
        }
        if (width == m_width) {
          return;
        }
        m_width = width;
        for (Shown& shown : m_pictures) {
          shown.tile->removeChild(shown.picture);
          shown.picture = shown.tile->addChild(shown.draw(width));
        }
      }

      float m_natural;
      float m_ring;
      float m_width;
      std::vector<Shown> m_pictures;
      std::vector<Flex*> m_places;
    };

    std::unique_ptr<Flex> plate(FlexDirection direction, float scale) {
      auto piece = std::make_unique<Piece>();
      piece->setDirection(direction);
      piece->setFill(frameColors().cardFill);
      piece->setRadius(Style::scaledRadius(Tokens::radiusR12, scale));
      piece->setFillWidth(true);
      return piece;
    }

    std::unique_ptr<Label> name(std::string text, FontWeight weight, float scale) {
      return ui::label({
          .text = std::move(text),
          .fontSize = Style::fontSizeBody * scale,
          .fontWeight = weight,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      });
    }

  } // namespace

  Grid::Grid(std::size_t columns, float gap, float minColumn) : m_columns(columns), m_minColumn(minColumn) {
    // Not vertical: the page reads a vertical child as a card of its columns, and a grid spans them all.
    setDirection(FlexDirection::Horizontal);
    setGap(gap);
    setFillWidth(true);
  }

  void Grid::doLayout(Renderer& renderer) {
    if (width() > 0.0F) {
      setSizeFromLayout(width(), place(renderer, width(), true));
    }
  }

  LayoutSize Grid::doMeasure(Renderer& renderer, const LayoutConstraints& constraints) {
    if (!constraints.hasMaxWidth) {
      return Flex::doMeasure(renderer, constraints);
    }
    return constraints.constrain(
        LayoutSize{.width = constraints.maxWidth, .height = place(renderer, constraints.maxWidth, false)}
    );
  }

  void Grid::doArrange(Renderer& renderer, const LayoutRect& rect) {
    setPosition(rect.x, rect.y);
    setSizeFromLayout(rect.width, rect.height);
    place(renderer, rect.width, true);
  }

  float Grid::place(Renderer& renderer, float width, bool arrangeChildren) {
    std::vector<Node*> shown;
    for (const auto& child : children()) {
      if (child->visible() && child->participatesInLayout()) {
        shown.push_back(child.get());
      }
    }
    if (shown.empty()) {
      return 0.0F;
    }
    // Four become two before they become one, so no row ends with a hole that a wider one had not.
    std::size_t columns = std::min(m_columns, shown.size());
    const auto columnWidth = [&] {
      const float room = width - paddingLeft() - paddingRight();
      return std::floor((room - gap() * static_cast<float>(columns - 1)) / static_cast<float>(columns));
    };
    while (columns > 1 && columnWidth() < m_minColumn) {
      columns /= 2;
    }
    const float column = columnWidth();
    LayoutConstraints constraints;
    constraints.setExactWidth(column);
    float y = paddingTop();
    for (std::size_t row = 0; row < shown.size(); row += columns) {
      const std::size_t end = std::min(row + columns, shown.size());
      float height = 0.0F;
      for (std::size_t i = row; i < end; ++i) {
        height = std::max(height, shown[i]->measure(renderer, constraints).height);
      }
      y += row > 0 ? gap() : 0.0F;
      for (std::size_t i = row; arrangeChildren && i < end; ++i) {
        const float left = paddingLeft() + static_cast<float>(i - row) * (column + gap());
        const float x = mirrorInRtl() && Style::rtl() ? width - left - column : left;
        shown[i]->arrange(renderer, LayoutRect{.x = x, .y = y, .width = column, .height = height});
      }
      y += height;
    }
    return y + paddingBottom();
  }

  std::unique_ptr<Grid> pairs(float scale) {
    return std::make_unique<Grid>(2, Tokens::spaceP16 * scale, kPairMin * scale);
  }

  std::unique_ptr<Grid> thirds(float scale) {
    return std::make_unique<Grid>(3, Tokens::spaceP16 * scale, kThirdMin * scale);
  }

  std::unique_ptr<Grid> quarters(float scale) {
    return std::make_unique<Grid>(4, Tokens::spaceP16 * scale, kQuarterMin * scale);
  }

  std::unique_ptr<Flex> heading(std::string text, float scale, std::unique_ptr<Node> trailing) {
    auto row = std::make_unique<Heading>();
    row->setDirection(FlexDirection::Horizontal);
    row->setAlign(FlexAlign::Center);
    row->setRadius(Style::scaledRadius(Tokens::radiusR8, scale));
    row->setFillWidth(true);
    // With the page's gap of 16 on both sides: 28 above, 8 under it.
    row->setPadding(Tokens::spaceP12 * scale, 0.0F, 0.0F, 0.0F);
    auto name = group::name(std::move(text), scale, std::move(trailing));
    name->setFlexGrow(1.0F);
    row->addChild(std::move(name));
    return row;
  }

  std::unique_ptr<Flex> note(std::string text, float scale, ColorRole color) {
    auto row = ui::row({.fillWidth = true});
    row->addChild(
        ui::label({
            .text = std::move(text),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(color),
            .maxLines = 3,
            .flexGrow = 1.0F,
        })
    );
    return row;
  }

  std::unique_ptr<Flex> piece(float scale) {
    auto out = plate(FlexDirection::Vertical, scale);
    out->setAlign(FlexAlign::Stretch);
    out->setGap(Tokens::spaceP12 * scale);
    out->setPadding(Tokens::spaceP16 * scale);
    return out;
  }

  std::unique_ptr<Flex> figure(std::string value, std::string caption, float scale) {
    auto column = ui::column({.align = FlexAlign::Start, .gap = Tokens::spaceP2 * scale, .flexGrow = 1.0F});
    column->addChild(
        ui::label({
            .text = std::move(value),
            .fontSize = Style::fontSizeBody * scale,
            .fontWeight = FontWeight::SemiBold,
            .color = colorSpecFromRole(ColorRole::Label1),
            .maxLines = 1,
        })
    );
    column->addChild(
        ui::label({
            .text = std::move(caption),
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Label2),
            .maxLines = 1,
        })
    );
    return column;
  }

  std::unique_ptr<Flex>
  app(std::unique_ptr<Node> icon, std::string label, std::unique_ptr<Node> action, std::unique_ptr<Node> control,
      float scale) {
    auto piece = plate(FlexDirection::Vertical, scale);
    piece->setAlign(FlexAlign::Stretch);
    piece->setGap(Tokens::spaceP4 * scale);
    piece->setPadding(Tokens::spaceP12 * scale, Tokens::spaceP16 * scale);
    // As high as a small button, so the names of tiles with and without one stand in line.
    auto top = ui::row(
        {.align = FlexAlign::Center,
         .gap = Tokens::spaceP8 * scale,
         .minHeight = Tokens::sizeControlS * scale,
         .fillWidth = true}
    );
    top->addChild(std::move(icon));
    auto title = name(std::move(label), FontWeight::SemiBold, scale);
    title->setFlexGrow(1.0F);
    top->addChild(std::move(title));
    if (action != nullptr) {
      top->addChild(std::move(action));
    }
    piece->addChild(std::move(top));
    if (control != nullptr) {
      piece->addChild(std::move(control));
    }
    return piece;
  }

  std::unique_ptr<Node> listRow(ListRow row, float scale) {
    const bool chosen = row.chosen;
    const bool pressable = static_cast<bool>(row.press);
    return ui::button({
        .contentAlign = ButtonContentAlign::Start,
        .variant = ButtonVariant::Ghost,
        .customPalette = chosen
            ? selectedRowPalette(selectionStyle().highlightFill, colorSpecFromRole(ColorRole::Label1))
            : rovingRowPalette(),
        .minHeight = Tokens::sizeRow * scale,
        .paddingV = 0.0F,
        .paddingH = Tokens::spaceP12 * scale,
        .gap = Tokens::spaceP8 * scale,
        .radius = Style::scaledRadius(Tokens::radiusR8, scale),
        .onClick = std::move(row.press),
        .configure = [&](Button& button) {
          button.setTabStop(pressable);
          button.setAccessible(
              {.role = AccessibleRole::RadioButton, .name = row.label, .checked = chosen, .actionName = "press"}
          );
          const ColorRole mark = chosen ? ColorRole::AccentText : ColorRole::Label2;
          if (!row.glyph.empty()) {
            button.addChild(
                ui::glyph({
                    .glyph = std::string(row.glyph),
                    .glyphSize = Tokens::sizeSymbol * scale,
                    .color = colorSpecFromRole(mark),
                })
            );
          }
          auto label = name(std::move(row.label), FontWeight::Medium, scale);
          label->setFlexGrow(1.0F);
          button.addChild(std::move(label));
          if (!row.detail.empty()) {
            button.addChild(amountWord(std::move(row.detail), scale));
          }
          if (chosen) {
            button.addChild(
                ui::glyph({
                    .glyph = "check",
                    .glyphSize = Tokens::sizeSymbol * scale,
                    .color = colorSpecFromRole(mark),
                })
            );
          }
        },
    });
  }

  std::unique_ptr<Flex>
  titled(std::string title, std::unique_ptr<Node> control, float scale, Room room, std::unique_ptr<Node> trailing) {
    const bool tight = room == Room::Tight;
    auto piece = plate(FlexDirection::Vertical, scale);
    piece->setAlign(FlexAlign::Stretch);
    piece->setGap((tight ? Tokens::spaceP4 : Tokens::spaceP12) * scale);
    piece->setPadding((tight ? Tokens::spaceP12 : Tokens::spaceP16) * scale, Tokens::spaceP16 * scale);
    if (trailing != nullptr) {
      auto line = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      auto label = name(std::move(title), FontWeight::SemiBold, scale);
      label->setFlexGrow(1.0F);
      line->addChild(std::move(label));
      line->addChild(std::move(trailing));
      piece->addChild(std::move(line));
    } else {
      piece->addChild(name(std::move(title), FontWeight::SemiBold, scale));
    }
    piece->addChild(std::move(control));
    return piece;
  }

  std::unique_ptr<Flex> line(std::string_view glyph, std::string title, std::unique_ptr<Node> control, float scale) {
    auto piece = plate(FlexDirection::Horizontal, scale);
    piece->setAlign(FlexAlign::Center);
    piece->setGap(Tokens::spaceP8 * scale);
    piece->setPadding(0.0F, Tokens::spaceP16 * scale);
    piece->setMinHeight(Tokens::sizeRowTwoCompact * scale);
    if (!glyph.empty()) {
      piece->addChild(
          ui::glyph({
              .glyph = std::string(glyph),
              .glyphSize = Tokens::sizeSymbol * scale,
              .color = colorSpecFromRole(ColorRole::Label2),
          })
      );
    }
    if (!title.empty()) {
      auto label = name(std::move(title), FontWeight::Medium, scale);
      label->setFlexGrow(1.0F);
      piece->addChild(std::move(label));
    } else if (control != nullptr) {
      control->setFlexGrow(1.0F);
    }
    if (control != nullptr) {
      piece->addChild(std::move(control));
    }
    return piece;
  }

  std::unique_ptr<Flex> pictures(
      std::vector<PictureChoice> choices, float scale, std::function<void(std::string value)> choose, float width,
      std::size_t columns
  ) {
    if (columns > 0 && choices.size() > columns) {
      auto rows = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
      for (std::size_t first = 0; first < choices.size(); first += columns) {
        const auto from = std::next(choices.begin(), static_cast<std::ptrdiff_t>(first));
        const auto count = static_cast<std::ptrdiff_t>(std::min(columns, choices.size() - first));
        rows->addChild(pictures(
            {std::make_move_iterator(from), std::make_move_iterator(from + count)}, scale, choose, width, columns
        ));
      }
      return rows;
    }
    const float ring = (Style::focusRingWidth + Style::focusRingGap) * scale;
    const float radius = Style::scaledRadius(Tokens::radiusR8, scale);
    auto row = std::make_unique<PictureRow>(width * scale, ring);
    row->setDirection(FlexDirection::Horizontal);
    row->setAlign(FlexAlign::Start);
    row->setJustify(FlexJustify::SpaceBetween);
    row->setGap(Tokens::spaceP4 * scale);
    row->setFillWidth(true);
    // Three stand closer together than four, and two closer still, so all rows keep the same rhythm.
    if (columns > 0) {
      // The empty places at the end hold the columns.
    } else if (choices.size() == 2) {
      row->setJustify(FlexJustify::Center);
      row->setGap(Tokens::spaceP48 * scale);
    } else if (choices.size() < 4) {
      row->setPadding(0.0F, (width > kChoiceWidth ? Tokens::spaceP8 : Tokens::spaceP20) * scale);
    }
    for (auto& choice : choices) {
      Button* pressed = nullptr;
      auto tile = ui::button({
          .out = &pressed,
          .variant = ButtonVariant::Ghost,
          .customPalette = selectedRowPalette(clearColorSpec(), clearColorSpec()),
          .padding = ring,
          .radius = radius + ring,
          .onClick = [choose, value = choice.value] { choose(value); },
          .configure =
              [&](Button& button) {
                button.setAccessible({
                    .role = AccessibleRole::RadioButton,
                    .name = choice.label,
                    .checked = choice.selected,
                    .actionName = "press",
                });
                button.setCheckBadge(
                    choice.selected, scale, radius + ring, /*badge=*/false, colorSpecFromRole(ColorRole::Accent)
                );
              },
      });
      auto cell = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
      cell->addChild(std::move(tile));
      cell->addChild(
          ui::label({
              .text = std::move(choice.label),
              .fontSize = Style::fontSizeCaption * scale,
              .fontWeight = choice.selected ? FontWeight::SemiBold : FontWeight::Normal,
              .color = colorSpecFromRole(choice.selected ? ColorRole::Label1 : ColorRole::Label2),
          })
      );
      row->addPicture(std::move(cell), *pressed, std::move(choice.draw));
    }
    for (std::size_t place = choices.size(); place < columns; ++place) {
      row->addEmptyPlace();
    }
    return row;
  }

  std::unique_ptr<Flex> chips(std::vector<Chip> chips, float scale) {
    auto row = ui::row({.align = FlexAlign::Center, .wrap = true, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
    for (Chip& chip : chips) {
      row->addChild(
          ui::button({
              .text = chip.label,
              .glyph = chip.glyph.empty() ? std::nullopt : std::optional{chip.glyph},
              .fontSize = Style::fontSizeBody * scale,
              .glyphSize = Tokens::sizeSymbolInline * scale,
              .variant = chip.on ? ButtonVariant::Primary : ButtonVariant::Ghost,
              .customPalette = chip.on
                  ? std::nullopt
                  : std::optional{selectedRowPalette(
                        colorSpecFromRole(ColorRole::Fill1), colorSpecFromRole(ColorRole::Label2)
                    )},
              .minHeight = Tokens::sizeControlS * scale,
              .paddingV = 0.0F,
              .paddingH = Tokens::spaceP12 * scale,
              .radius = Style::scaledRadius(Tokens::radiusR8, scale),
              .onClick = std::move(chip.press),
              .configure = [&](Button& button) {
                button.setAccessible({
                    .role = AccessibleRole::CheckBox,
                    .name = chip.label,
                    .checked = chip.on,
                    .actionName = "press",
                });
              },
          })
      );
    }
    return row;
  }

  std::unique_ptr<Node> amountWord(std::string text, float scale) {
    return ui::label({
        .text = std::move(text),
        .fontSize = Style::fontSizeCaption * scale,
        .color = colorSpecFromRole(ColorRole::Label2),
    });
  }

  std::unique_ptr<Flex> amount(Amount amount, float scale) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale, .fillWidth = true});
    const auto end = [&](std::unique_ptr<Node> node, FlexJustify justify) {
      auto slot = ui::row({
          .align = FlexAlign::Center,
          .justify = justify,
          .minWidth = Tokens::sizeSymbolL * scale,
          .minHeight = Tokens::componentRangeHit * scale,
      });
      slot->addChild(std::move(node));
      return slot;
    };
    if (amount.low != nullptr) {
      row->addChild(end(std::move(amount.low), FlexJustify::Start));
    }
    Slider* slider = nullptr;
    row->addChild(
        ui::slider({
            .out = &slider,
            .minValue = amount.min,
            .maxValue = amount.max,
            .step = amount.step,
            .value = amount.value,
            .enabled = amount.enabled,
            .trackHeight = Style::sliderTrackHeight * scale,
            .thumbSize = Style::sliderThumbSize * scale,
            .controlHeight = Tokens::componentRangeHit * scale,
            .height = Tokens::componentRangeHit * scale,
            .flexGrow = 1.0F,
            .onValueChanged = std::move(amount.moved),
        })
    );
    slider->accessibleState().name = std::move(amount.name);
    if (amount.out != nullptr) {
      *amount.out = slider;
    }
    slider->setOnDragEnd([slider, rest = std::move(amount.rest), commit = std::move(amount.commit)] {
      if (rest) {
        slider->setValue(rest(slider->value()));
      }
      if (commit) {
        commit(slider->value());
      }
    });
    if (amount.high != nullptr) {
      row->addChild(end(std::move(amount.high), FlexJustify::End));
    }
    return row;
  }

} // namespace settings::pieces
