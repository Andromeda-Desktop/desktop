#include "shell/settings/settings_content_bar.h"

#include "config/config_types.h"
#include "i18n/i18n.h"
#include "shell/settings/bar_widget_editor.h"
#include "shell/settings/settings_control_factory.h"
#include "shell/settings/settings_pages.h"
#include "shell/settings/settings_picture.h"
#include "shell/settings/settings_pieces.h"
#include "shell/settings/settings_row_pieces.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <string_view>
#include <utility>
#include <variant>

namespace settings {
  namespace {

    using picture::Place;

    std::string text(std::string_view key) { return i18n::tr("settings.bar-page." + std::string(key)); }

    // The bar at an edge, whole or in its three parts.
    std::string barAt(std::string_view edge, bool islands, const std::string& fill) {
      const bool upright = edge == "left" || edge == "right";
      const float length = upright ? pieces::kChoiceHeight : pieces::kChoiceWidth;
      const float depth = upright ? pieces::kChoiceWidth : pieces::kChoiceHeight;
      constexpr float kThick = 5.0F;
      const auto part = [&](float from, float size, float inset, float corner) {
        const float across = edge == "bottom" || edge == "right" ? depth - kThick - inset : inset;
        return picture::rect(
            upright ? Place{across, from, kThick, size} : Place{from, across, size, kThick}, corner, fill
        );
      };
      if (!islands) {
        return part(0.0F, length, 0.0F, 0.0F);
      }
      const float side = length * 0.24F;
      const float middle = length * 0.2F;
      return part(3.0F, side, 3.0F, kThick * 0.5F)
          + part((length - middle) * 0.5F, middle, 3.0F, kThick * 0.5F)
          + part(length - side - 3.0F, side, 3.0F, kThick * 0.5F);
    }

    std::string bright() { return picture::fill(picture::brightColor()); }

    std::unique_ptr<Node>
    hidePicture(const Miniature& mini, const std::string& when, const std::string& edge, bool islands, float width) {
      return mini.draw(width, [when, edge, islands] {
        const std::string paper = picture::fill(picture::sheetColor());
        if (when == "never") {
          return picture::rect({16, 12, 48, 27}, 4.0F, paper) + barAt(edge, islands, bright());
        }
        if (when == "covered") {
          return picture::rect({1, 1, 78, 48}, 4.0F, paper) + barAt(edge, islands, picture::fill(ColorRole::Fill3));
        }
        // Always away: only a line at the edge tells where it comes from.
        const Place line = edge == "left" ? Place{1.5F, 18, 1.5F, 14}
            : edge == "right"             ? Place{77, 18, 1.5F, 14}
            : edge == "bottom"            ? Place{33, 47, 14, 1.5F}
                                          : Place{33, 1.5F, 14, 1.5F};
        return picture::rect({12, 7, 56, 36}, 4.0F, paper) + picture::rect(line, 0.75F, bright());
      });
    }

  } // namespace

  void addSettingsBar(Flex& content, SettingsBarContext ctx) {
    const RowPieces page(*ctx.factory, std::move(ctx.rows));
    const float scale = page.scale();
    const auto& calls = ctx.factory->context();
    const Miniature mini{.renderer = ctx.renderer, .wallpaper = std::move(ctx.wallpaper)};

    addSettingsBarPickers(content, ctx.management);

    const auto* position = page.row("bar.position");
    const auto* shape = page.row("bar.islands");
    const std::string edge =
        position != nullptr ? std::get<SelectSetting>(position->control).selectedValue : std::string("top");
    // A screen's own bar takes the shape of the bar it stands in for.
    const bool islands = shape != nullptr
        ? std::get<ToggleSetting>(shape->control).checked
        : ctx.management.selectedBar != nullptr && ctx.management.selectedBar->islands;

    auto choices = pieces::pairs(scale);
    if (position != nullptr) {
      page.add(
          *choices,
          pieces::titled(
              text("place"),
              page.pictures(
                  *position, {"left", "top", "bottom", "right"},
                  [mini, islands](const std::string& value, float width) {
                    return mini.draw(width, [value, islands] { return barAt(value, islands, bright()); });
                  }
              ),
              scale
          ),
          {position}
      );
    }
    if (const auto* row = page.row("bar.hide"); row != nullptr) {
      page.add(
          *choices,
          pieces::titled(
              text("hide"),
              page.pictures(
                  *row, {"never", "covered", "always"},
                  [mini, edge, islands](const std::string& value, float width) {
                    return hidePicture(mini, value, edge, islands, width);
                  }
              ),
              scale
          ),
          {row}
      );
    }
    if (shape != nullptr) {
      std::vector<pieces::PictureChoice> shapes;
      for (const bool parts : {false, true}) {
        shapes.push_back({
            .value = parts ? "parts" : "whole",
            .label = text(parts ? "shape-parts" : "shape-whole"),
            .selected = parts == islands,
            .draw = [mini, edge, parts](float width) {
              return mini.draw(width, [edge, parts] { return barAt(edge, parts, bright()); });
            },
        });
      }
      page.add(
          *choices,
          pieces::titled(
              text("shape"),
              pieces::pictures(
                  std::move(shapes), scale,
                  [set = calls.setOverride, path = shape->path](const std::string& value) {
                    set(path, value == "parts");
                  }
              ),
              scale
          ),
          {shape}
      );
    }
    auto side = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP16 * scale});
    page.amount(
        *side, page.row("bar.thickness"), text("size"), pieces::amountWord(text("small"), scale),
        pieces::amountWord(text("large"), scale)
    );
    page.line(*side, page.row("bar.show_tooltip"), text("tooltips"));
    for (const auto& piece : side->children()) {
      piece->setFlexGrow(1.0F);
    }
    choices->addChild(std::move(side));
    content.addChild(std::move(choices));

    if (const auto* lanes = page.row("bar.start"); lanes != nullptr) {
      content.addChild(pieces::heading(text("in-bar"), scale));
      const BarWidgetEditorContext editor = makeBarWidgetEditorContext(*ctx.factory);
      Flex* section = addBarWidgetLaneEditor(content, *lanes, editor);
      for (const auto* key : {"bar.start", "bar.center", "bar.end"}) {
        const auto* lane = page.row(key);
        if (lane != nullptr && calls.setScrollTarget && calls.highlightKey == settingEntryKey(*lane)) {
          calls.setScrollTarget(section);
        }
      }
    }

    content.addChild(pieces::heading(text("more"), scale));
    auto more = pieces::pairs(scale);
    addSettingsBarMakers(*more, ctx.management);
    content.addChild(std::move(more));
    addSettingsBarManagement(content, std::move(ctx.management));
  }

} // namespace settings
