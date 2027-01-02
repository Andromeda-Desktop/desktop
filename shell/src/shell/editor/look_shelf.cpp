#include "shell/editor/look_shelf.h"

#include "i18n/i18n.h"
#include "shell/auth/clock_style.h"
#include "shell/desktop/clock_model.h"
#include "shell/editor/widget_gallery.h"
#include "tokens/editor.h"

#include <algorithm>
#include <format>
#include <utility>

namespace editor {
  namespace {

    // A clock without a size of its own, as a share of the screen.
    constexpr float kOwnSize = 0.16F;

    bool isMainClock(const GridWidgetState& widget) {
      return widget.enabled && widget.type == desktop_clock::kClockType && desktop_clock::drawsClock(widget.settings);
    }

    // A clock or a text says its size in its settings: a box with room for all of it.
    desktop_widgets::WidgetExtent boxOf(const GridWidgetState& widget, const FreeSpot& spot, const LookScreen& screen) {
      if (spot.width > 0.0F && spot.height > 0.0F) {
        return {spot.width, spot.height};
      }
      if (!desktop_clock::drawn(widget.type, widget.settings)) {
        return {};
      }
      const desktop_clock::Settings settings = desktop_clock::settingsFrom(widget.type, widget.settings);
      const auto lines = static_cast<float>(1 + std::ranges::count(settings.text, '\n') + (settings.stacked ? 1 : 0));
      return {screen.width * 0.9F, settings.size * 1.9F * lines};
    }

  } // namespace

  void LookShelf::show(From from) {
    if (from == m_from && !m_looks.empty()) {
      return;
    }
    m_from = std::move(from);
    m_looks.clear();
    if (std::optional<ScreenLook> before = lookFrom(m_from.before)) {
      m_looks.push_back(shown(Kind::Before, std::move(*before), i18n::tr("editor.looks.before"), 0));
    }
    std::size_t number = 0;
    for (std::size_t i = 0; i < m_from.kept.size(); ++i) {
      if (std::optional<ScreenLook> kept = lookFrom(m_from.kept[i])) {
        m_looks.push_back(shown(
            Kind::Kept, std::move(*kept), i18n::tr("editor.looks.yours", "number", std::to_string(++number)), i
        ));
      }
    }
    for (std::size_t i = 0; i < editor::looks().size(); ++i) {
      m_looks.push_back(shown(
          Kind::Ready, readyLook(i, m_from.colours, m_from.screen),
          i18n::tr("editor.looks." + std::string(editor::looks()[i].name)), i
      ));
    }
  }

  LookShelf::Shown LookShelf::shown(Kind kind, ScreenLook look, std::string name, std::size_t index) const {
    Shown out{.kind = kind, .name = std::move(name), .index = index};
    if (look.holds == ScreenLook::Holds::Clock) {
      out.clock = look.clock;
      out.look = std::move(look);
      return out;
    }
    out.look = onSide(std::move(look), m_from.side);
    const GridWidgetState* main = nullptr;
    if (m_from.side == Side::LockScreen) {
      out.clock = out.look.clock;
      out.behind = out.look.depth;
      if (const auto at = clockPlaceFor(out.look.place)) {
        out.clockX = static_cast<float>(at->x) / 1000.0F;
        out.clockY = static_cast<float>(at->y) / 1000.0F;
      }
    } else if (const auto it = std::ranges::find_if(out.look.widgets, isMainClock); it != out.look.widgets.end()) {
      main = &*it;
      const desktop_clock::Settings settings = desktop_clock::settingsFrom(main->settings);
      out.clock = lookOf(settings);
      out.behind = settings.behind;
      if (const auto* spot = std::get_if<FreeSpot>(&main->spot)) {
        out.clockX = spot->x;
        out.clockY = spot->y;
      }
    }
    for (const GridWidgetState& widget : out.look.widgets) {
      const auto* spot = std::get_if<FreeSpot>(&widget.spot);
      if (&widget == main || !widget.enabled || spot == nullptr) {
        continue;
      }
      const desktop_widgets::WidgetExtent box = boxOf(widget, *spot, m_from.screen);
      if (!(box.width > 0.0F)) {
        continue;
      }
      // Two of the same kind, size and settings share a still wherever they lie.
      GridWidgetState plain = widget;
      plain.id = "still";
      plain.outputName.clear();
      plain.spot = FreeSpot{.width = box.width, .height = box.height};
      out.widgets.push_back({
          .key = std::format("{}|{}", m_from.screen.height, textOf(desktopLook(std::nullopt, {std::move(plain)}))),
          .widget = widget,
          .box = box,
          .x = spot->x,
          .y = spot->y,
      });
    }
    return out;
  }

  int LookShelf::worn(const ScreenLook& now, const std::string& picture) const {
    ScreenLook named = now;
    named.picture = picture;
    // The whole screen says more than a clock, and a look with a name more than the screen before it.
    int before = -1;
    int clock = -1;
    for (std::size_t i = 0; i < m_looks.size(); ++i) {
      const Shown& each = m_looks[i];
      if (each.look.holds == ScreenLook::Holds::Clock) {
        clock = clock < 0 && hasClock(now, each.look.clock) ? static_cast<int>(i) : clock;
      } else if (sameScreen(each.look, now) || sameScreen(each.look, named)) {
        if (each.kind != Kind::Before) {
          return static_cast<int>(i);
        }
        before = static_cast<int>(i);
      }
    }
    return before >= 0 ? before : clock;
  }

  std::string LookShelf::beforeWith(const ScreenLook& now, const std::string& picture) const {
    const int at = worn(now, picture);
    if (at >= 0) {
      const Shown& look = m_looks[static_cast<std::size_t>(at)];
      if (look.kind != Kind::Before && look.look.holds == ScreenLook::Holds::Screen) {
        return m_from.before;
      }
    }
    return textOf(now);
  }

  void LookShelf::fill(LookTools& tools, WidgetGallery& gallery, Color accent, Color inkFrom, Color inkTo) const {
    if (!(m_from.screen.width > 0.0F) || !(m_from.screen.height > 0.0F)) {
      return;
    }
    tools.aspect = m_from.screen.width / m_from.screen.height;
    const float part = Tokens::componentEditorTileHeight / m_from.screen.height;
    Kind kind = Kind::Before;
    for (const Shown& each : m_looks) {
      LookTile tile;
      if (each.clock) {
        tile = lookTile(each.name, *each.clock, accent, inkFrom, inkTo);
      } else {
        tile.name = each.name;
      }
      if (each.look.holds == ScreenLook::Holds::Screen) {
        if (each.clock) {
          const float size = clockSizeFor(each.clock->size);
          tile.size = size > 0.0F ? size / m_from.screen.height : kOwnSize;
          tile.top = each.clockY - tile.size * 0.5F;
          tile.middle = each.clockX;
          if (const auto& drawn = each.look.drawn; drawn && drawn->size > 0.0F) {
            tile.size = drawn->size;
            tile.top = drawn->y - drawn->size * 0.5F;
            tile.middle = drawn->x;
            tile.clock.weight = drawn->weight > 0 ? drawn->weight : tile.clock.weight;
            tile.clock.variations = drawn->variations.empty() ? tile.clock.variations : drawn->variations;
          }
        }
        if (each.look.picture && !each.look.picture->empty()) {
          tile.picture = each.look.picture;
        }
        tile.behind = each.behind && !tile.picture;
        for (const Widget& widget : each.widgets) {
          LookWidget drawn{.x = widget.x, .y = widget.y};
          if (const WidgetGallery::Still* still = gallery.sample(widget.key, widget.widget, widget.box, part)) {
            drawn.still = {
                .texture = still->texture,
                .revision = still->revision,
                .width = still->width,
                .height = still->height,
                .ground = {still->body.x, still->body.y, still->body.width, still->body.height},
                .radius = still->radius,
            };
            tile.widgets.push_back(drawn);
          }
        }
      }
      tile.removable = each.kind == Kind::Kept;
      tile.apart = !tools.tiles.empty() && each.kind == Kind::Ready && kind != Kind::Ready;
      kind = each.kind;
      tools.tiles.push_back(std::move(tile));
    }
  }

} // namespace editor
