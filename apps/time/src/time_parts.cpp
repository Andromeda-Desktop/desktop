#include "time_parts.h"

#include "render/core/color.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/style.h"

#include <cmath>
#include <utility>

namespace {

  class TargetNode final : public Node {
  public:
    TargetNode(time_parts::Target target, float scale) : m_radius(target.radius * scale) {
      setSize(target.width * scale, target.height * scale);
      auto area = ui::inputArea({.cursorShape = CursorShape::Pointer, .focusable = true, .tabStop = true});
      area->setFrameSize(width(), height());
      if (!target.tooltip.empty()) {
        area->setTooltip(target.tooltip);
      }
      area->setAccessible({.role = AccessibleRole::Button, .name = std::move(target.name)});
      area->setOnClick([onClick = std::move(target.onClick)](const InputArea::PointerData&) { onClick(); });
      if (target.onHover) {
        area->setOnEnter([onHover = target.onHover](const InputArea::PointerData&) { onHover(true); });
        area->setOnLeave([onHover = target.onHover] { onHover(false); });
      }
      area->setOnFocusGain([this] { placeRing(); });
      area->setOnFocusLoss([this] { placeRing(); });
      area->setOnFocusVisibleChange([this] { placeRing(); });
      m_area = static_cast<InputArea*>(addChild(std::move(area)));
    }

    // As the cover of a row it gets the row's size.
    void setSize(float width, float height) override {
      Node::setSize(width, height);
      if (m_area != nullptr) {
        m_area->setFrameSize(width, height);
        placeRing();
      }
    }

  private:
    void placeRing() {
      m_ring.sync(*this, FocusRing::wanted(m_area), {.width = width(), .height = height(), .radius = m_radius});
    }

    float m_radius;
    InputArea* m_area = nullptr;
    FocusRing m_ring;
  };

} // namespace

namespace time_parts {

  ColorSpec ink() { return fixedColorSpec(withAlpha(palette.label1, 1.0F)); }

  ColorSpec onInk(float alpha) { return fixedColorSpec(withAlpha(palette.solidRegular, alpha)); }

  ColorSpec covering(ColorRole fill) {
    const Color over = resolveColorSpec(colorSpecFromRole(fill));
    return fixedColorSpec(lerpColor(withAlpha(palette.solidRegular, 1.0F), withAlpha(over, 1.0F), over.a));
  }

  Toggle::Colors inkToggle() {
    return {
        .trackOff = ColorRole::Fill2,
        .trackOn = ColorRole::Label1,
        .thumbOff = ColorRole::OnAccent,
        .thumbOn = ColorRole::SolidRegular
    };
  }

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

  std::unique_ptr<Node> target(Target target, float scale) {
    return std::make_unique<TargetNode>(std::move(target), scale);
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
    if (content.onClick) {
      // The whole row, with a hover fill that reaches past its words.
      row->setRowOutset(Tokens::spaceP8 * s);
      row->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
      Flex* const body = row.get();
      row->setCover(target(
          {.radius = Tokens::radiusR8,
           .name = content.title + ", " + content.time,
           .tooltip = {},
           .onClick = content.onClick,
           .onHover =
               [body](bool over) { body->setFill(over ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec()); }},
          s
      ));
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

  std::unique_ptr<Flex> smallMonth(SmallMonth content, float s) {
    using std::chrono::days;
    using std::chrono::local_days;
    using time_words::tr;
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s});
    auto head = ui::row({.align = FlexAlign::Center});
    head->setPadding(0.0F, 0.0F, 0.0F, Tokens::spaceP4 * s);
    auto name = text(time_words::monthTitle(content.month), {.weight = FontWeight::SemiBold}, s);
    name->setFlexGrow(1.0F);
    head->addChild(std::move(name));
    const auto step = [&](const char* symbol, const char* tooltip, std::chrono::months by) {
      const float side = Tokens::sizeControlS * s;
      head->addChild(
          ui::button(
              {.glyph = std::string(symbol),
               .glyphSize = 14.0F * s,
               .controlHeight = side,
               .variant = ButtonVariant::Ghost,
               .tooltip = tr(tooltip),
               .padding = 0.0F,
               .width = side,
               .height = side,
               .onClick = [onMonth = content.onMonth, to = content.month + by] { onMonth(to); }}
          )
      );
    };
    step("chevron-left", "month-before", std::chrono::months{-1});
    step("chevron-right", "month-after", std::chrono::months{1});
    box->addChild(std::move(head));

    const float cell = std::floor(content.cell * s);
    const float high = Tokens::sizeControlS * s;
    auto letters = ui::row({.align = FlexAlign::Center});
    for (int i = 0; i < 7; ++i) {
      auto letter = text(
          tr("day-letter." + std::to_string((content.firstWeekday + i) % 7)),
          {.size = Tokens::typeCaption.size, .color = colorSpecFromRole(ColorRole::Label2)}, s
      );
      letter->setMinWidth(cell);
      letter->setTextAlign(TextAlign::Center);
      letters->addChild(std::move(letter));
    }
    box->addChild(std::move(letters));

    const local_days first{content.month / std::chrono::day{1}};
    const int before = (static_cast<int>(std::chrono::weekday{first}.c_encoding()) - content.firstWeekday + 7) % 7;
    auto weeks = ui::column({.align = FlexAlign::Stretch});
    for (int week = 0; week < 6; ++week) {
      const local_days monday = first + days{week * 7 - before};
      const std::chrono::year_month_day start{monday};
      if (week > 0 && start.year() / start.month() != content.month) {
        break; // a week of the next month alone
      }
      auto row = ui::row({.align = FlexAlign::Center});
      for (int i = 0; i < 7; ++i) {
        const local_days day = monday + days{i};
        const std::chrono::year_month_day date{day};
        const bool here = date.year() / date.month() == content.month;
        const bool today = day == content.today;
        const bool chosen = day == content.day && !today;
        auto hit = ui::row(
            {.align = FlexAlign::Center,
             .justify = FlexJustify::Center,
             .width = cell,
             .height = high,
             .onClick = [onDay = content.onDay, day] { onDay(day); }}
        );
        auto disc = ui::row(
            {.align = FlexAlign::Center,
             .justify = FlexJustify::Center,
             .fill = today ? ink()
                 : chosen  ? colorSpecFromRole(ColorRole::Fill3)
                           : clearColorSpec(),
             .radius = 11.0F * s,
             .width = 22.0F * s,
             .height = 22.0F * s}
        );
        disc->addChild(text(
            std::to_string(static_cast<unsigned>(date.day())),
            {.size = Tokens::typeCaption.size,
             .weight = today || chosen ? FontWeight::SemiBold : FontWeight::Medium,
             .color = today ? onInk() : colorSpecFromRole(here ? ColorRole::Label1 : ColorRole::Label3)},
            s
        ));
        hit->addChild(std::move(disc));
        row->addChild(std::move(hit));
      }
      weeks->addChild(std::move(row));
    }
    box->addChild(std::move(weeks));
    return box;
  }

} // namespace time_parts
