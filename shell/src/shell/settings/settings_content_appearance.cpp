#include "shell/settings/settings_content_appearance.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "shell/settings/settings_control_factory.h"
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

    using picture::Place;
    using picture::rect;

    constexpr float kModeWidth = 108.0F;
    constexpr float kSwatch = 32.0F;
    constexpr std::size_t kSwatchColumns = 5;

    std::string text(std::string_view key) { return i18n::tr("settings.appearance-page." + std::string(key)); }

    // A window in the light or the dark, whatever the desktop is in now.
    std::string modeArt(bool dark) {
      const auto paint = [](std::uint32_t rgb, float alpha = 1.0F) { return picture::fill(rgbHex(rgb), alpha); };
      std::string out = dark ? rect({0, 0, 80, 50}, 0.0F, paint(0x0B0D1A, 0.55F)) : std::string{};
      out += rect({16, 10, 56, 52}, 4.5F, paint(dark ? 0x212126 : 0xFBFBFC));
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

    // What the custom layout shows: the desktop as it is.
    struct Mix {
      bool bar = true;
      bool islands = true;
      bool bottom = false;
      bool dock = true;
    };

    std::unique_ptr<Node> layoutPicture(const Miniature& mini, const std::string& preset, const Mix& mix, float width) {
      return mini.draw(width, [preset, mix] {
        const std::string glass = picture::fill(picture::brightColor());
        const std::string paper = picture::fill(picture::sheetColor());
        const auto islands = [&](float y) {
          return rect({4, y, 16, 4}, 2.0F, glass)
              + rect({30, y, 20, 4}, 2.0F, glass)
              + rect({60, y, 16, 4}, 2.0F, glass);
        };
        if (preset == "andromeda") {
          return islands(4) + rect({20, 12, 40, 24}, 3.0F, paper) + rect({25, 40, 30, 6}, 3.0F, glass);
        }
        if (preset == "macos") {
          return rect({0, 0, 80, 4}, 0.0F, glass)
              + rect({20, 10, 40, 25}, 3.0F, paper)
              + rect({16, 39, 48, 7}, 3.0F, glass);
        }
        if (preset == "windows") {
          return rect({16, 8, 48, 29}, 3.0F, paper) + rect({0, 43, 80, 7}, 0.0F, glass);
        }
        if (preset == "tiling") {
          return rect({4, 4, 16, 4}, 2.0F, glass)
              + rect({60, 4, 16, 4}, 2.0F, glass)
              + rect({4, 12, 35, 34}, 2.0F, paper)
              + rect({41, 12, 35, 16}, 2.0F, paper)
              + rect({41, 30, 35, 16}, 2.0F, paper);
        }
        std::string out = rect({20, 11, 40, 24}, 3.0F, paper);
        if (mix.bar && mix.islands) {
          out += islands(mix.bottom ? 42.0F : 4.0F);
        } else if (mix.bar) {
          out += rect(mix.bottom ? Place{0, 43, 80, 7} : Place{0, 0, 80, 4}, 0.0F, glass);
        }
        if (mix.dock) {
          out += rect({25, mix.bar && mix.bottom ? 33.0F : 40.0F, 30, 6}, 3.0F, glass);
        }
        return out;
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
      auto block = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * scale, .fillWidth = true});
      Flex* line = nullptr;
      for (std::size_t i = 0; i < select.options.size(); ++i) {
        if (i % kSwatchColumns == 0) {
          line = static_cast<Flex*>(block->addChild(
              ui::row(
                  {.align = FlexAlign::Center,
                   .justify = FlexJustify::SpaceBetween,
                   .paddingH = Tokens::spaceP12 * scale,
                   .fillWidth = true}
              )
          ));
        }
        const SelectOption& option = select.options[i];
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
          if (image->load(*ctx.renderer, ctx.wallpaper, {.targetSize = 128, .mipmap = true}) != ImageLoad::Failed) {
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
      // The last row keeps the columns of the ones above it.
      for (std::size_t i = select.options.size(); line != nullptr && i % kSwatchColumns != 0; ++i) {
        line->addChild(ui::row({.width = cell, .height = cell}));
      }
      return block;
    }

    std::unique_ptr<Node> letter(float size) {
      return ui::label(
          {.text = "A",
           .fontSize = size,
           .fontWeight = FontWeight::Medium,
           .color = colorSpecFromRole(ColorRole::Label2)}
      );
    }

    std::unique_ptr<Node> pill(float width, float height) {
      return ui::box(
          {.fill = colorSpecFromRole(ColorRole::Label2), .radius = height * 0.5F, .width = width, .height = height}
      );
    }

    std::unique_ptr<Node> corner(std::string_view glyph, float scale) {
      return ui::glyph({
          .glyph = std::string(glyph),
          .glyphSize = Tokens::sizeSymbolL * scale,
          .color = colorSpecFromRole(ColorRole::Label2),
      });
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

    void addAnimations(Flex& group, const RowPieces& page) {
      const auto* on = page.row("andromeda.animation.enabled");
      const auto* speed = page.row("andromeda.animation.speed");
      if (on == nullptr || speed == nullptr) {
        return;
      }
      const float scale = page.scale();
      const bool runs = std::get<ToggleSetting>(on->control).checked;
      page.add(
          group,
          pieces::titled(
              text("animations"),
              pieces::amount(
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
                       }},
                  scale
              ),
              scale, pieces::Room::Tight
          ),
          {on, speed}
      );
    }

    void addGroup(Flex& content, std::string_view title, std::unique_ptr<pieces::Grid> grid, float scale) {
      if (!grid->children().empty()) {
        if (!title.empty()) {
          content.addChild(pieces::heading(text(title), scale));
        }
        content.addChild(std::move(grid));
      }
    }

  } // namespace

  void addSettingsAppearance(Flex& content, const SettingsAppearanceContext& ctx) {
    const RowPieces page(*ctx.factory, ctx.rows);
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = ctx.wallpaper};
    const float scale = page.scale();
    const Config& cfg = ctx.factory->context().config;

    auto look = pieces::pairs(scale);
    if (const auto* row = page.row("theme.mode"); row != nullptr) {
      page.add(
          *look,
          pieces::titled(
              text("mode"),
              page.pictures(
                  *row, {"light", "dark", "auto"},
                  [mini](const std::string& value, float width) { return modePicture(mini, value, width); },
                  [](const SelectOption& option) { return option.value == "auto" ? text("by-the-sun") : option.label; },
                  kModeWidth
              ),
              scale
          ),
          {row}
      );
    }
    if (const auto* row = page.row("theme.accent_source"); row != nullptr) {
      page.add(*look, pieces::titled(text("color"), swatches(ctx, page, *row), scale), {row});
    }
    if (const auto* row = page.row("shell.desktop_layout"); row != nullptr) {
      Mix mix{.bar = !cfg.bars.empty() && cfg.bars.front().enabled, .dock = cfg.dock.enabled};
      if (mix.bar) {
        mix.islands = cfg.bars.front().islands;
        mix.bottom = cfg.bars.front().position == "bottom";
      }
      page.add(
          *look,
          pieces::titled(
              text("layout"),
              page.pictures(
                  *row, {"andromeda", "macos", "windows", "tiling"},
                  [mini, mix](const std::string& value, float width) { return layoutPicture(mini, value, mix, width); }
              ),
              scale
          ),
          {row}
      );
    }
    auto sizes = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    page.amount(
        *sizes, page.row("accessibility.text_scale"), text("text"), letter(Style::fontSizeCaption * scale),
        letter(Tokens::sizeSymbolL * scale)
    );
    page.amount(
        *sizes, page.row("accessibility.ui_scale"), text("spacing"), pill(14.0F * scale, 8.0F * scale),
        pill(24.0F * scale, 14.0F * scale)
    );
    for (const auto& size : sizes->children()) {
      size->setFlexGrow(1.0F);
    }
    if (!sizes->children().empty()) {
      look->addChild(std::move(sizes));
    }
    addGroup(content, {}, std::move(look), scale);

    auto glass = pieces::thirds(scale);
    page.amount(
        *glass, page.row("andromeda.appearance.glass_tint"), text("glass"), pieces::amountWord(text("clear"), scale),
        pieces::amountWord(text("frosted"), scale)
    );
    page.amount(
        *glass, page.row("shell.corner_radius_scale"), text("corners"), corner("border-corner-square", scale),
        corner("border-corner-pill", scale)
    );
    addAnimations(*glass, page);
    addGroup(content, "glass-and-shape", std::move(glass), scale);

    auto color = pieces::pairs(scale);
    if (const auto* row = page.row("theme-overrides.font.ui"); row != nullptr) {
      const auto* picker = std::get_if<SearchPickerSetting>(&row->control);
      page.add(
          *color,
          pieces::line(
              {}, text("font"),
              picker != nullptr ? ctx.factory->makeSearchPicker(*picker, text("font"), row->path)
                                : ctx.factory->makeEntryControl(*row),
              scale
          ),
          {row}
      );
    }
    page.line(*color, page.row("theme.toolkit_themes"), text("apps-follow"));
    page.line(*color, page.row("theme.shell_mode"), text("bar-and-menus"));
    page.line(*color, page.row("theme.pure_black_dark"), text("pure-black"));
    if (const auto* row = page.row("shell.app_icon_colorize"); row != nullptr) {
      auto controls = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * scale});
      const auto* tint = page.row("shell.app_icon_color");
      if (tint != nullptr) {
        controls->addChild(ctx.factory->makeEntryControl(*tint));
      }
      controls->addChild(ctx.factory->makeEntryControl(*row));
      page.add(*color, pieces::line({}, text("tint-icons"), std::move(controls), scale), {row, tint});
    }
    page.line(*color, page.row("andromeda.appearance.edge_reflection"), text("edge-light"));
    addGroup(content, "color-and-text", std::move(color), scale);

    auto more = pieces::quarters(scale);
    page.amount(*more, page.row("andromeda.appearance.glass_blur"), text("blur"));
    page.amount(*more, page.row("andromeda.appearance.glass_lens"), text("bending"));
    page.amount(*more, page.row("andromeda.appearance.window_glass_tint"), text("window-tint"));
    page.amount(*more, page.row("andromeda.appearance.window_glass_blur"), text("window-blur"));
    addGroup(content, "more-glass", std::move(more), scale);

    auto shape = pieces::thirds(scale);
    page.amount(
        *shape, page.row("theme-overrides.corner.window"), text("window-corners"),
        corner("border-corner-square", scale), corner("border-corner-pill", scale)
    );
    // Thicker than this is for the config file.
    constexpr double kThickest = 12.0;
    page.amount(
        *shape, page.row("andromeda.appearance.border_width"), text("window-border"),
        pieces::amountWord(text("none"), scale), pieces::amountWord(text("thick"), scale), pieces::Room::Tight,
        kThickest
    );
    page.amount(
        *shape, page.row("shell.shadow.alpha"), text("panel-shadow"), pieces::amountWord(text("none"), scale),
        pieces::amountWord(text("strong"), scale)
    );
    addGroup(content, "more-shape", std::move(shape), scale);
    auto edges = pieces::pairs(scale);
    page.line(*edges, page.row("andromeda.appearance.shadow.enabled"), text("window-shadow"));
    page.line(*edges, page.row("shell.borders"), text("button-lines"));
    page.line(*edges, page.row("andromeda.screen_corners.enabled"), text("screen-corners"));
    page.line(*edges, page.row("shell.settings_window_translucent"), text("this-window"));
    addGroup(content, {}, std::move(edges), scale);

    auto easier = pieces::thirds(scale);
    page.line(
        *easier, page.row({"andromeda.appearance.increase_contrast", "accessibility.high_contrast"}), text("contrast")
    );
    page.line(*easier, page.row("andromeda.appearance.reduce_transparency"), text("solid"));
    page.line(*easier, page.row("andromeda.appearance.reduce_motion"), text("still"));
    addGroup(content, "easier", std::move(easier), scale);
  }

} // namespace settings
