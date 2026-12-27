#include "shell/settings/settings_content_appearance.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_group.h"
#include "shell/settings/settings_selection_style.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/image.h"
#include "ui/dialogs/color_picker_dialog.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    using picture::rect;

    constexpr float kSwatch = 32.0F;

    std::string text(std::string_view key) { return i18n::tr("settings.appearance-page." + std::string(key)); }

    // A window in the light or the dark, whatever the desktop is in now.
    std::string modeArt(bool dark) {
      const auto paint = [](std::uint32_t rgb, float alpha = 1.0F) { return picture::fill(rgbHex(rgb), alpha); };
      std::string out = dark ? rect({0, 0, 80, 50}, 0.0F, paint(0x0B0D1A, 0.55F)) : std::string{};
      out += rect({16, 10, 56, 52}, 4.5F, paint(dark ? 0x212126 : 0xFBFBFC) + (dark ? std::string{} : picture::paleEdge()));
      out += rect({22, 17, 22, 3.6F}, 1.8F, paint(dark ? 0x5A5A66 : 0xC9CAD2));
      out += rect({22, 25, 34, 3.6F}, 1.8F, paint(dark ? 0x44444E : 0xDFE0E6));
      return out + rect({22, 35.5F, 16, 6.5F}, 3.25F, picture::fill(ColorRole::Accent));
    }

    std::unique_ptr<Node> modePicture(const Miniature& mini, const std::string& mode, float width) {
      return mini.draw(width, [mode] {
        if (mode != "auto") {
          return modeArt(mode == "dark");
        }
        // Day on the left, night on the right.
        return modeArt(false)
            + R"svg(<clipPath id="night"><rect x="40" y="0" width="40" height="50"/></clipPath><g clip-path="url(#night)">)svg"
            + modeArt(true)
            + "</g>";
      });
    }

    // One circle per color, the chosen one ringed; the wallpaper's own color wears the wallpaper, and the last one
    // opens the color picker.
    std::unique_ptr<Flex>
    swatches(const SettingsAppearanceContext& ctx, const RowPieces& page, const SettingEntry& row) {
      const float scale = page.scale();
      const auto& select = std::get<SelectSetting>(row.control);
      const auto commit = page.choose(row);
      const float circle = kSwatch * scale;
      const float cell = circle + 2.0F * (Style::focusRingWidth + Style::focusRingGap) * scale;
      auto line = ui::row({.align = FlexAlign::Center});
      for (const SelectOption& option : select.options) {
        const bool selected = option.value == select.selectedValue;
        const bool custom = option.value == "custom";
        const bool wallpaper = option.value == "wallpaper";
        const bool filled = !option.preview.swatches.empty();
        std::function<void()> press = [commit, value = option.value] { commit(value); };
        if (custom) {
          press = [commit, preview = option.preview] {
            ColorPickerDialogOptions options{.title = i18n::tr("settings.dialogs.color-picker.title")};
            if (!preview.swatches.empty()) {
              options.initialColor = resolveColorSpec(preview.swatches.front());
            }
            (void)ColorPickerDialog::open(std::move(options), [commit](std::optional<Color> result) {
              if (result.has_value()) {
                commit(StringUtils::toLower(formatRgbHex(*result)));
              }
            });
          };
        }
        auto dot = ui::row({
            .align = FlexAlign::Center,
            .justify = FlexJustify::Center,
            .fill = filled ? option.preview.swatches.front() : colorSpecFromRole(ColorRole::Fill2),
            .radius = circle * 0.5F,
            .width = circle,
            .height = circle,
        });
        bool drawn = filled;
        if (wallpaper && ctx.renderer != nullptr && !ctx.wallpaper.empty()) {
          auto image = ui::image({.fit = ImageFit::Cover, .radius = circle * 0.5F, .width = circle, .height = circle});
          if (image->load(*ctx.renderer, ctx.wallpaper, picture::wallpaperRequest(128)) != ImageLoad::Failed) {
            dot->addChild(std::move(image));
            drawn = true;
          }
        }
        if (!drawn) {
          dot->addChild(
              ui::glyph({
                  .glyph = custom ? "plus"
                      : wallpaper ? "photo"
                                  : "palette",
                  .glyphSize = Tokens::sizeSymbolInline * scale,
                  .color = colorSpecFromRole(ColorRole::Label1),
              })
          );
        }
        const ColorSpec none = clearColorSpec();
        const auto state = [&](const ColorSpec& fill) {
          return Button::ButtonStateColors{
              .bg = fill, .border = selected ? colorSpecFromRole(ColorRole::Label1) : none, .label = none
          };
        };
        line->addChild(
            ui::button({
                .variant = ButtonVariant::Ghost,
                .customPalette =
                    Button::ButtonPalette{
                        .borderWidth = Style::focusRingWidth * scale,
                        .normal = state(none),
                        .hover = state(colorSpecFromRole(ColorRole::Fill2)),
                        .pressed = state(colorSpecFromRole(ColorRole::Fill3)),
                        .disabled = state(none),
                    },
                .tooltip = option.label,
                .minWidth = cell,
                .minHeight = cell,
                .padding = Style::focusRingGap * scale,
                .radius = cell * 0.5F,
                .onClick = std::move(press),
                .configure = [&](Button& button) {
                  button.setAccessible({
                      .role = AccessibleRole::RadioButton,
                      .name = option.label,
                      .checked = selected,
                      .actionName = "press",
                  });
                  button.addChild(std::move(dot));
                },
            })
        );
      }
      return line;
    }

    std::unique_ptr<Node> letter(float size) {
      return ui::label(
          {.text = "A",
           .fontSize = size,
           .fontWeight = FontWeight::Medium,
           .color = colorSpecFromRole(ColorRole::Label2)}
      );
    }

    // One slider for whether and how fast: off, up to normal in the middle, then faster.
    constexpr double kSpeedSteps = 40.0;
    double speedAt(double place) {
      return place <= kSpeedSteps * 0.5 ? place * 0.05 : 1.0 + (place - kSpeedSteps * 0.5) * 0.15;
    }
    double placeOf(double speed) {
      const double place = speed <= 1.0 ? speed / 0.05 : kSpeedSteps * 0.5 + (speed - 1.0) / 0.15;
      return std::clamp(place, 1.0, kSpeedSteps);
    }

    void addAnimations(Flex& card, const RowPieces& page) {
      const auto* on = page.row("andromeda.animation.enabled");
      const auto* speed = page.row("andromeda.animation.speed");
      if (on == nullptr || speed == nullptr) {
        return;
      }
      const float scale = page.scale();
      const bool runs = std::get<ToggleSetting>(on->control).checked;
      page.add(
          card,
          page.sliderRow(
              text("animations"),
              {.value = runs ? placeOf(std::get<SliderSetting>(speed->control).value) : 0.0,
               .min = 0.0,
               .max = kSpeedSteps,
               .step = 1.0,
               .name = text("animations"),
               .low = pieces::amountWord(text("off"), scale),
               .high = pieces::amountWord(text("fast"), scale),
               .moved = {},
               // Normal is easy to find again.
               .rest = [](
                           double place
                       ) { return std::abs(place - kSpeedSteps * 0.5) < 2.0 ? kSpeedSteps * 0.5 : place; },
               .commit =
                   [setAll = page.factory().context().setOverrides, on = on->path, by = speed->path](double place) {
                     if (place < 0.5) {
                       setAll({{on, false}});
                     } else {
                       setAll({{on, true}, {by, speedAt(std::round(place))}});
                     }
                   }}
          ),
          {on, speed}
      );
    }

    // A slider in its row, with what its two ends mean.
    void addAmount(
        Flex& card, const RowPieces& page, const SettingEntry* row, const std::string& name,
        std::unique_ptr<Node> low = nullptr, std::unique_ptr<Node> high = nullptr, double most = 0.0
    ) {
      if (row == nullptr) {
        return;
      }
      pieces::Amount amount = page.slider(*row, name, most);
      amount.low = std::move(low);
      amount.high = std::move(high);
      page.add(card, page.sliderRow(name, std::move(amount)), {row});
    }

    void addLook(Flex& content, const SettingsAppearanceContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      const auto* follow = page.row("theme.toolkit_themes");
      const auto* bar = page.row("theme.shell_mode");
      const auto* black = page.row("theme.pure_black_dark");
      const auto* tinted = page.row("shell.app_icon_colorize");
      const auto* tint = page.row("shell.app_icon_color");
      const auto* window = page.row("shell.settings_window_translucent");
      const bool more = page.opened(ctx.parts, "look-more", {follow, bar, black, tinted, tint, window});
      content.addChild(
          pieces::heading(text("look"), scale, page.more(ctx.parts, "look-more", text("look-more")))
      );
      if (const auto* mode = page.row("theme.mode"); mode != nullptr) {
        const Miniature mini{.renderer = ctx.renderer, .wallpaper = ctx.wallpaper};
        const float width = std::max(pieces::kChoiceWidth, (metrics::liveContentWidth() - 2.0F * Tokens::spaceP16) / 3.0F);
        auto looks = ui::column({.align = FlexAlign::Stretch});
        page.add(
            *looks,
            page.pictures(
                *mode, {"light", "dark", "auto"},
                [mini](const std::string& value, float drawn) { return modePicture(mini, value, drawn); },
                [](const SelectOption& option) { return option.value == "auto" ? text("by-the-sun") : option.label; },
                width
            ),
            {mode}
        );
        content.addChild(std::move(looks));
      }
      auto card = group::card(scale);
      if (const auto* row = page.row("theme.accent_source"); row != nullptr) {
        page.add(*card, group::row(text("color"), swatches(ctx, page, *row), scale), {row});
      }
      if (more) {
        page.control(*card, follow, text("apps-follow"));
        page.words(*card, bar, text("bar-and-menus"));
        if (black != nullptr) {
          page.add(
              *card,
              group::row(text("pure-black"), ctx.factory->makeEntryControl(*black), scale, text("pure-black-note")),
              {black}
          );
        }
        if (tinted != nullptr) {
          auto controls = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
          if (tint != nullptr) {
            controls->addChild(ctx.factory->makeEntryControl(*tint));
          }
          controls->addChild(ctx.factory->makeEntryControl(*tinted));
          page.add(*card, group::row(text("tint-icons"), std::move(controls), scale), {tinted, tint});
        }
        page.control(*card, window, text("this-window"));
      }
      if (!card->children().empty()) {
        group::rule(*card, scale);
        content.addChild(std::move(card));
      }
    }

    void addText(Flex& content, const SettingsAppearanceContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      Flex& card = group::add(content, text("text-group"), scale);
      if (const auto* row = page.row("theme-overrides.font.ui"); row != nullptr) {
        const auto* picker = std::get_if<SearchPickerSetting>(&row->control);
        page.add(
            card,
            group::row(
                text("font"),
                picker != nullptr ? ctx.factory->makeSearchPicker(*picker, text("font"), row->path)
                                  : ctx.factory->makeEntryControl(*row),
                scale
            ),
            {row}
        );
      }
      addAmount(
          card, page, page.row("accessibility.text_scale"), text("text"), letter(Style::fontSizeCaption * scale),
          letter(Tokens::sizeSymbolL * scale)
      );
      addAmount(
          card, page, page.row("accessibility.ui_scale"), text("spacing"), pieces::amountWord(text("small"), scale),
          pieces::amountWord(text("large"), scale)
      );
      group::rule(card, scale);
    }

    // The three everyday amounts; "More" adds the rest of the glass and the shape of windows and panels.
    void addGlass(Flex& content, const SettingsAppearanceContext& ctx, const RowPieces& page) {
      const float scale = page.scale();
      const auto* blur = page.row("andromeda.appearance.glass_blur");
      const auto* lens = page.row("andromeda.appearance.glass_lens");
      const auto* edge = page.row("andromeda.appearance.edge_reflection");
      // Its row is there while the light is on.
      const auto* edgeStrength = page.row("andromeda.appearance.edge_reflection_strength");
      const auto* windowTint = page.row("andromeda.appearance.window_glass_tint");
      const auto* windowBlur = page.row("andromeda.appearance.window_glass_blur");
      const auto* corners = page.row("theme-overrides.corner.window");
      const auto* border = page.row("andromeda.appearance.border_width");
      const auto* panelShadow = page.row("shell.shadow.alpha");
      const auto* windowShadow = page.row("andromeda.appearance.shadow.enabled");
      const auto* lines = page.row("shell.borders");
      const auto* screen = page.row("andromeda.screen_corners.enabled");
      const bool more = page.opened(
          ctx.parts, "glass-more",
          {blur, lens, edge, edgeStrength, windowTint, windowBlur, corners, border, panelShadow, windowShadow, lines,
           screen}
      );
      Flex& card =
          group::add(content, text("glass-and-shape"), scale, page.more(ctx.parts, "glass-more", text("glass-more")));
      const auto word = [scale](std::string_view key) { return pieces::amountWord(text(key), scale); };
      addAmount(card, page, page.row("andromeda.appearance.glass_tint"), text("glass"), word("clear"), word("frosted"));
      addAmount(
          card, page, page.row("shell.corner_radius_scale"), text("corners"), word("sharp"), word("round")
      );
      addAnimations(card, page);
      if (!more) {
        group::rule(card, scale);
        return;
      }
      addAmount(card, page, blur, text("blur"));
      addAmount(card, page, lens, text("bending"));
      page.control(card, edge, text("edge-light"));
      addAmount(card, page, edgeStrength, text("edge-brightness"));
      addAmount(card, page, windowTint, text("window-tint"));
      addAmount(card, page, windowBlur, text("window-blur"));
      group::rule(card, scale);

      Flex& shape = group::add(content, text("more-shape"), scale);
      addAmount(shape, page, corners, text("window-corners"), word("sharp"), word("round"));
      // Thicker than this is for the config file.
      constexpr double kThickest = 12.0;
      addAmount(shape, page, border, text("window-border"), word("none"), word("thick"), kThickest);
      addAmount(shape, page, panelShadow, text("panel-shadow"), word("none"), word("strong"));
      page.control(shape, windowShadow, text("window-shadow"));
      page.control(shape, lines, text("button-lines"));
      page.control(shape, screen, text("screen-corners"));
      group::rule(shape, scale);
    }

  } // namespace

  void addSettingsAppearance(Flex& content, const SettingsAppearanceContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    const float scale = page.scale();

    auto other = ui::row({.justify = FlexJustify::End, .fillWidth = true});
    other->addChild(group::more(text("desktop-layout"), text("desktop-layout"), scale, ctx.openDesktop));
    content.addChild(std::move(other));

    addLook(content, ctx, page);
    addText(content, ctx, page);
    addGlass(content, ctx, page);
  }

} // namespace settings
