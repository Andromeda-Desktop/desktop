#include "time_parts.h"

#include "render/core/color.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <cmath>
#include <utility>

namespace time_parts {

  ColorSpec ink() { return fixedColorSpec(withAlpha(palette.label1, 1.0F)); }

  ColorSpec onInk(float alpha) { return fixedColorSpec(withAlpha(palette.solidRegular, alpha)); }

  void takeBlue() {
    const bool light = isLightPalette();
    Palette mine = palette;
    if (mine.accent != tokenPalette(light).accent) {
      return; // the user's accent, or ours already
    }
    mine.accent = light ? hex("#1b62f0") : hex("#2f74ff");
    mine.accentText = light ? hex("#1b5fe8") : hex("#7fabff");
    setPalette(mine);
  }

  std::unique_ptr<Label> text(std::string value, const Text& style, float scale) {
    return ui::label(
        {.text = std::move(value),
         .fontSize = style.size * scale,
         .fontWeight = style.weight,
         .color = style.color,
         .maxLines = style.lines,
         .ellipsize = TextEllipsize::End}
    );
  }

  Box& Sheet::box(float x, float y, float width, float height, float radius, const ColorSpec& color, int z) {
    auto box =
        ui::box({.fill = color, .radius = radius * m_scale, .width = width * m_scale, .height = height * m_scale});
    Box& out = *box;
    add(std::move(box), x, y, z);
    return out;
  }

  Label& Sheet::text(float x, float middle, std::string value, const Text& style, float width, TextAlign align, int z) {
    auto label = time_parts::text(std::move(value), style, m_scale);
    const float height = std::round(style.size * 1.4F);
    label->setMinWidth(width * m_scale);
    label->setMaxWidth(width * m_scale);
    label->setTextAlign(align);
    if (style.lines == 1) {
      label->setLineHeight(height * m_scale);
    }
    Label& out = *label;
    const float left = align == TextAlign::Center ? x - width / 2.0F : align == TextAlign::End ? x - width : x;
    add(std::move(label), left, middle - height / 2.0F, z);
    return out;
  }

  void Sheet::symbol(float x, float middle, const std::string& name, float size, const ColorSpec& color, int z) {
    add(ui::glyph(
            {.glyph = name,
             .glyphSize = size * m_scale,
             .color = color,
             .width = size * m_scale,
             .height = size * m_scale}
        ),
        x, middle - size / 2.0F, z);
  }

  Node& Sheet::add(std::unique_ptr<Node> child, float x, float y, int z) {
    child->setPosition(std::round(x * m_scale), std::round(y * m_scale));
    child->setZIndex(z);
    return *m_node.addChild(std::move(child));
  }

  std::unique_ptr<Flex> heading(const std::string& title, const std::string& note, float s) {
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s, .minHeight = Tokens::sizeControlS * s});
    auto name = text(title, {.size = Tokens::typeTitle3.size, .weight = FontWeight::SemiBold}, s);
    name->setFlexGrow(1.0F);
    row->addChild(std::move(name));
    if (!note.empty()) {
      row->addChild(text(note, {.color = colorSpecFromRole(ColorRole::Label2)}, s));
    }
    return row;
  }

  std::unique_ptr<Node> line(float s) {
    return ui::box({.fill = colorSpecFromRole(ColorRole::Separator), .height = s});
  }

  std::unique_ptr<Flex> row(const Row& content, bool above, float s) {
    const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
    const ColorSpec first = content.faded ? second : colorSpecFromRole(ColorRole::Label1);
    auto cell = ui::column({.align = FlexAlign::Stretch});
    if (above) {
      cell->addChild(line(s));
    }
    auto row = ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP12 * s});
    row->setPadding(Tokens::spaceP8 * s, 0.0F, Tokens::spaceP8 * s, 0.0F);
    auto time = text(content.time, {.weight = FontWeight::SemiBold, .color = first}, s);
    time->setMinWidth(44.0F * s);
    row->addChild(std::move(time));
    row->addChild(ui::glyph({.glyph = content.symbol, .glyphSize = Tokens::sizeSymbol * s, .color = second}));
    auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    words->addChild(text(content.title, {.weight = FontWeight::SemiBold, .color = first}, s));
    if (!content.note.empty()) {
      words->addChild(text(content.note, {.size = Tokens::typeFootnote.size, .color = second}, s));
    }
    row->addChild(std::move(words));
    if (!content.end.empty()) {
      row->addChild(text(content.end, {.color = second}, s));
    }
    cell->addChild(std::move(row));
    return cell;
  }

  std::unique_ptr<Flex> hero(Hero content, float s) {
    auto card = ui::row(
        {.align = FlexAlign::Center,
         .gap = Tokens::spaceP12 * s,
         .padding = Tokens::spaceP16 * s,
         .fill = ink(),
         .radius = Style::scaledRadius(Tokens::radiusR16, s)}
    );
    constexpr float kDisc = 36.0F;
    auto disc = ui::row(
        {.align = FlexAlign::Center,
         .justify = FlexJustify::Center,
         .fill = colorSpecFromRole(ColorRole::Accent),
         .radius = kDisc / 2.0F * s,
         .width = kDisc * s,
         .height = kDisc * s}
    );
    disc->addChild(
        ui::glyph({.glyph = content.symbol, .glyphSize = 18.0F * s, .color = colorSpecFromRole(ColorRole::OnAccent)})
    );
    card->addChild(std::move(disc));
    auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    auto title = text(
        content.title, {.size = Tokens::typeTitle3.size, .weight = FontWeight::SemiBold, .color = onInk(), .lines = 2},
        s
    );
    auto note = text(content.note, {.color = onInk(kSecond)}, s);
    if (content.titleOut != nullptr) {
      *content.titleOut = title.get();
    }
    if (content.noteOut != nullptr) {
      *content.noteOut = note.get();
    }
    words->addChild(std::move(title));
    words->addChild(std::move(note));
    card->addChild(std::move(words));
    if (!content.action.empty()) {
      const float height = Tokens::sizeControlM * s;
      card->addChild(
          ui::button(
              {.text = content.action,
               .controlHeight = height,
               .variant = ButtonVariant::Primary,
               .paddingH = Tokens::spaceP16 * s,
               .radius = height / 2.0F,
               .onClick = std::move(content.onAction),
               .configure = [](Button& button) { button.setTabStop(true); }}
          )
      );
    }
    return card;
  }

} // namespace time_parts
