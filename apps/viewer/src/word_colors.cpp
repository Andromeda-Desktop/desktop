#include "word_colors.h"

#include "i18n/i18n.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/color_picker.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace viewer {

  namespace {
    constexpr float kSwatch = 22.0F;
    constexpr float kGap = 6.0F;
    constexpr float kPad = 12.0F;
    constexpr float kTitle = 18.0F;
    constexpr float kAnyWide = 264.0F;

    std::size_t rowsOf(const ColorChoice& choice) { return (choice.colors.size() + choice.across - 1) / choice.across; }

    // The page lies under the panel: nothing of it may show between the colors.
    std::unique_ptr<Flex> solid(float s) {
      auto root = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s, .fill = colorSpecFromRole(ColorRole::Popover),
                              .radius = Style::scaledMenuRadius(s), .fillWidth = true, .fillHeight = true});
      root->setPadding(kPad * s);
      return root;
    }

    std::unique_ptr<Button> line(std::string text, const char* glyph, bool on, float s, std::function<void()> run) {
      // Its sign stands in the same column as the colors under it.
      return ui::button({.text = std::move(text), .glyph = std::string(glyph), .glyphSize = Tokens::sizeSymbol * s, .selected = false,
                         .contentAlign = ButtonContentAlign::Start, .variant = ButtonVariant::Ghost, .paddingH = (kSwatch - Tokens::sizeSymbol) / 2.0F * s,
                         .radius = Style::scaledRadius(Tokens::radiusR8, s), .height = Tokens::sizeControlS * s, .onClick = std::move(run),
                         .configure = [on](Button& button) { button.label()->setFontWeight(on ? FontWeight::SemiBold : FontWeight::Normal); }});
    }

    std::unique_ptr<Button> swatch(std::uint32_t rgb, bool on, float s, std::function<void()> run, float size = kSwatch) {
      const float side = size * s;
      const float round = side / 2.0F;
      const float dot = on ? side - 8.0F * s : side;
      auto button = ui::button({.variant = ButtonVariant::Ghost, .tooltip = std::format("#{:06X}", rgb), .padding = 0.0F, .radius = round, .width = side, .height = side,
                                .onClick = std::move(run)});
      const auto put = [&](std::unique_ptr<Box> box, float wide) {
        box->setParticipatesInLayout(false);
        box->setHitTestVisible(false); // the press is the button's
        box->setPosition((side - wide) / 2.0F, (side - wide) / 2.0F);
        button->addChild(std::move(box));
      };
      if (on) {
        put(ui::box({.border = colorSpecFromRole(ColorRole::Accent), .borderWidth = 2.0F * s, .radius = round, .width = side, .height = side}), side);
      }
      // A hairline, so that black shows on a dark panel and a pale one on a light panel.
      put(ui::box({.fill = fixedColorSpec(rgbHex(rgb)), .border = colorSpecFromRole(ColorRole::Label1, 0.22F), .borderWidth = std::max(1.0F, 0.5F * s),
                   .radius = dot / 2.0F, .width = dot, .height = dot}), dot);
      return button;
    }
  } // namespace

  PanelSize colorPanelSize(std::span<const ColorChoice> choices) {
    PanelSize size{.height = 2.0F * kPad};
    for (const ColorChoice& choice : choices) {
      size.width = std::max(size.width, 2.0F * kPad + static_cast<float>(choice.across) * (kSwatch + kGap) - kGap);
      size.height += kTitle + Tokens::sizeControlS + static_cast<float>(rowsOf(choice)) * (kSwatch + kGap) - kGap + 2.0F * Tokens::spaceP8;
      size.height += choice.more ? Tokens::sizeControlS + Tokens::spaceP8 : 0.0F;
      size.height += &choice != &choices.front() ? Tokens::spaceP8 : 0.0F;
    }
    return size;
  }

  std::unique_ptr<Node> colorPanel(std::span<const ColorChoice> choices, float s) {
    auto root = solid(s);
    for (const ColorChoice& choice : choices) {
      auto title = ui::row({.align = FlexAlign::Center, .height = kTitle * s});
      title->addChild(ui::label({.text = choice.title, .fontSize = Style::fontSizeCaption * s, .fontWeight = FontWeight::SemiBold,
                                 .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
      // A color of the file's own is in use too, though it's none of these.
      if (choice.known && choice.now && !std::ranges::contains(choice.colors, *choice.now)) {
        title->addChild(ui::node({.flexGrow = 1.0F}));
        title->addChild(swatch(*choice.now, true, s, [pick = choice.pick, rgb = *choice.now] { pick(rgb); }, kTitle));
      }
      root->addChild(std::move(title));
      const bool none = choice.known && !choice.now;
      root->addChild(line(choice.none, none ? "check" : "circle-off", none, s, [pick = choice.pick] { pick(std::nullopt); }));
      auto grid = ui::column({.align = FlexAlign::Start, .gap = kGap * s});
      for (std::size_t row = 0; row < rowsOf(choice); ++row) {
        auto one = ui::row({.align = FlexAlign::Center, .gap = kGap * s});
        for (std::size_t i = row * choice.across; i < std::min(choice.colors.size(), (row + 1) * choice.across); ++i) {
          one->addChild(swatch(choice.colors[i], choice.known && choice.now == choice.colors[i], s,
                               [pick = choice.pick, rgb = choice.colors[i]] { pick(rgb); }));
        }
        grid->addChild(std::move(one));
      }
      root->addChild(std::move(grid));
      if (choice.more) {
        root->addChild(line(i18n::tr("viewer.word.more-colors"), "palette", false, s, choice.more));
      }
    }
    return root;
  }

  PanelSize anyColorSize() {
    return {.width = kAnyWide + 2.0F * kPad, .height = 2.0F * kPad + ColorPicker::intrinsicColumnHeight(kAnyWide, 1.0F) + Tokens::spaceP16 + Tokens::sizeControlM};
  }

  std::unique_ptr<Node> anyColor(std::uint32_t from, float s, std::function<void(std::uint32_t)> pick) {
    auto root = solid(s);
    auto made = std::make_unique<ColorPicker>();
    ColorPicker* picker = made.get();
    picker->setScale(s);
    picker->setPickerWidth(kAnyWide * s);
    const auto part = [from](int shift) { return static_cast<float>((from >> shift) & 0xFFU) / 255.0F; };
    picker->setColor(rgba(part(16), part(8), part(0), 1.0F));
    root->addChild(std::move(made));
    root->addChild(ui::node({.flexGrow = 1.0F}));
    root->addChild(ui::button({.text = i18n::tr("viewer.word.use-color"), .variant = ButtonVariant::Primary, .radius = Tokens::sizeControlM * s / 2.0F,
                               .height = Tokens::sizeControlM * s, .onClick = [picker, pick = std::move(pick)] {
                                 const Color& c = picker->color();
                                 const auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
                                 pick((byte(c.r) << 16) | (byte(c.g) << 8) | byte(c.b));
                               }}));
    return root;
  }

} // namespace viewer
