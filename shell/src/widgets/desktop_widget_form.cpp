#include "widgets/desktop_widget_form.h"

#include "config/schema/engine.h"
#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace widgets {
  namespace {

    constexpr Logger kLog("config");

    // Indexed by WidgetSize.
    constexpr std::array<std::string_view, 4> kSizeNames{"mini", "small", "medium", "large"};
    // More cells than any screen has.
    constexpr int kMaxSpan = 64;
    constexpr int kMaxFineSpan = 1023;

    int gridIndex(const toml::table& widget, std::string_view key) {
      const auto value = widget[key].value<std::int64_t>().value_or(0);
      return static_cast<int>(
          std::clamp<std::int64_t>(value, std::numeric_limits<int>::min(), std::numeric_limits<int>::max())
      );
    }

    float number(const toml::table& widget, std::string_view key) {
      return static_cast<float>(andromeda::config::schema::finiteDouble(widget[key]).value_or(0.0));
    }

    float extent(const toml::table& widget, std::string_view key) { return std::max(0.0F, number(widget, key)); }

    GridSpot readGridSpot(const toml::table& widget, std::string_view context) {
      GridSpot spot;
      if (widget.contains("columns") || widget.contains("rows")) {
        const bool fine = gridIndex(widget, "step") == desktop_widgets::kFineStep;
        const int most = fine ? kMaxFineSpan : kMaxSpan;
        spot.size = {std::clamp(gridIndex(widget, "columns"), 1, most), std::clamp(gridIndex(widget, "rows"), 1, most)};
        spot.size.fine = fine;
      } else if (const toml::node* node = widget.get("size")) {
        const auto name = node->value<std::string_view>();
        if (const auto size = name ? widgetSizeFromName(*name) : std::nullopt) {
          spot.size = *size;
        } else {
          kLog.warn("{}: unknown widget size, using small", context);
        }
      }
      const bool mini = spot.size.quarter;
      spot.place = {gridIndex(widget, "column"), gridIndex(widget, "row"), mini ? gridIndex(widget, "quarter") : 0};
      if (widget.contains("home_column") || widget.contains("home_row")) {
        spot.home = desktop_widgets::GridPlace{
            gridIndex(widget, "home_column"), gridIndex(widget, "home_row"),
            mini ? gridIndex(widget, "home_quarter") : 0
        };
      }
      return spot;
    }

    void writeGridSpot(toml::table& widget, const GridSpot& spot) {
      const bool mini = spot.size.quarter;
      if (const auto size = desktop_widgets::namedSize(spot.size)) {
        widget.insert_or_assign("size", widgetSizeName(*size));
      } else {
        widget.insert_or_assign("columns", static_cast<std::int64_t>(spot.size.columns));
        widget.insert_or_assign("rows", static_cast<std::int64_t>(spot.size.rows));
        if (spot.size.fine) {
          widget.insert_or_assign("step", static_cast<std::int64_t>(desktop_widgets::kFineStep));
        }
      }
      widget.insert_or_assign("column", static_cast<std::int64_t>(spot.place.column));
      widget.insert_or_assign("row", static_cast<std::int64_t>(spot.place.row));
      if (mini) {
        widget.insert_or_assign("quarter", static_cast<std::int64_t>(spot.place.quarter));
      }
      if (spot.home) {
        widget.insert_or_assign("home_column", static_cast<std::int64_t>(spot.home->column));
        widget.insert_or_assign("home_row", static_cast<std::int64_t>(spot.home->row));
        if (mini) {
          widget.insert_or_assign("home_quarter", static_cast<std::int64_t>(spot.home->quarter));
        }
      }
    }

    void writeFreeSpot(toml::table& widget, const FreeSpot& spot) {
      widget.insert_or_assign("x", static_cast<double>(spot.x));
      widget.insert_or_assign("y", static_cast<double>(spot.y));
      // Written at 0 too: a key left out shows what config.toml has under it.
      widget.insert_or_assign("width", static_cast<double>(spot.width));
      widget.insert_or_assign("height", static_cast<double>(spot.height));
    }

    void writeOldPlace(toml::table& widget, const OldPlace& old) {
      widget.insert_or_assign("cx", static_cast<double>(old.cx));
      widget.insert_or_assign("cy", static_cast<double>(old.cy));
      widget.insert_or_assign("placement_width", static_cast<double>(old.screenWidth));
      widget.insert_or_assign("placement_height", static_cast<double>(old.screenHeight));
      widget.insert_or_assign("box_width", static_cast<double>(old.boxWidth));
      widget.insert_or_assign("box_height", static_cast<double>(old.boxHeight));
    }

  } // namespace

  std::string_view widgetSizeName(desktop_widgets::WidgetSize size) {
    return kSizeNames[static_cast<std::size_t>(std::to_underlying(size))];
  }

  std::optional<desktop_widgets::WidgetSize> widgetSizeFromName(std::string_view name) {
    const auto it = std::ranges::find(kSizeNames, name);
    if (it == kSizeNames.end()) {
      return std::nullopt;
    }
    return static_cast<desktop_widgets::WidgetSize>(it - kSizeNames.begin());
  }

  DesktopSpot readDesktopSpot(const toml::table& widget, std::string_view context) {
    if (widget.contains("x") || widget.contains("y")) {
      const auto share = [&widget](std::string_view key) {
        return static_cast<float>(
            std::clamp(andromeda::config::schema::finiteDouble(widget[key]).value_or(0.5), 0.0, 1.0)
        );
      };
      FreeSpot spot{.x = share("x"), .y = share("y"), .width = extent(widget, "width"), .height = extent(widget, "height")};
      if (!(spot.width > 0.0F) || !(spot.height > 0.0F)) {
        spot.width = 0.0F;
        spot.height = 0.0F;
      }
      return spot;
    }
    if (widget.contains("size") || widget.contains("columns") || widget.contains("column") || widget.contains("row")) {
      return readGridSpot(widget, context);
    }
    return OldPlace{
        .cx = number(widget, "cx"),
        .cy = number(widget, "cy"),
        .screenWidth = extent(widget, "placement_width"),
        .screenHeight = extent(widget, "placement_height"),
        .boxWidth = extent(widget, "box_width"),
        .boxHeight = extent(widget, "box_height"),
    };
  }

  void writeDesktopSpot(toml::table& widget, const DesktopSpot& spot) {
    std::visit(
        [&widget](const auto& concrete) {
          using Spot = std::decay_t<decltype(concrete)>;
          if constexpr (std::is_same_v<Spot, GridSpot>) {
            writeGridSpot(widget, concrete);
          } else if constexpr (std::is_same_v<Spot, FreeSpot>) {
            writeFreeSpot(widget, concrete);
          } else {
            static_assert(std::is_same_v<Spot, OldPlace>);
            writeOldPlace(widget, concrete);
          }
        },
        spot
    );
  }

} // namespace widgets
