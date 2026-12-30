#include "shell/desktop/widget_layout.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <unordered_set>
#include <utility>

namespace desktop_widgets {
  namespace {

    constexpr std::string_view kIdPrefix = "desktop-widget-";
    // Far beyond any screen, and small enough that the grid's unit arithmetic never overflows.
    constexpr int kMaxGridIndex = 1023;
    // Columns and rows of the largest named size.
    constexpr int kLargestSpan = 2;

    GridPlace bounded(const GridPlace& place, const GridSpan& size) {
      const int first = size.fine ? -kMaxGridIndex : 0;
      return {
          std::clamp(place.column, first, kMaxGridIndex),
          std::clamp(place.row, first, kMaxGridIndex),
          size.quarter ? std::clamp(place.quarter, 0, 3) : 0,
      };
    }

    float onScreen(float value, float extent) { return std::isnan(value) ? 0.0F : std::clamp(value, 0.0F, extent); }

    // The place whose box centre is nearest to a point of the screen, free or not.
    std::optional<GridPlace>
    placeOnScreen(const LayoutScreen& screen, const GridSpec& grid, float x, float y, const GridSpan& size) {
      return placeAt(
          grid, onScreen(x, screen.width) - screen.usableX, onScreen(y, screen.height) - screen.usableY, size
      );
    }

    std::uint64_t idCounter(std::string_view id) {
      std::uint64_t counter = 0;
      if (!id.starts_with(kIdPrefix)) {
        return 0;
      }
      const std::string_view digits = id.substr(kIdPrefix.size());
      const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), counter, 16);
      return error == std::errc{} && end == digits.data() + digits.size() ? counter : 0;
    }

  } // namespace

  WidgetSize nearestSize(const GridSpec& grid, float boxWidth, float boxHeight) {
    if (!(boxWidth > 0.0F) || !(boxHeight > 0.0F)) {
      return WidgetSize::Small;
    }
    const WidgetBox largest = boxOf(grid, {}, WidgetSize::Large);
    const float width = std::min(boxWidth, largest.width);
    const float height = std::min(boxHeight, largest.height);
    const auto distance = [&](WidgetSize size) {
      const WidgetBox box = boxOf(grid, {}, size);
      return std::hypot(width - box.width, height - box.height);
    };
    return std::ranges::min({WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}, {}, distance);
  }

  void WidgetLayout::load(std::vector<GridWidgetState> widgets, std::int32_t schemaVersion) {
    m_widgets = std::move(widgets);
    m_readOnly = schemaVersion > kDesktopWidgetsSchemaVersion;
    std::unordered_set<std::string> seen;
    for (GridWidgetState& widget : m_widgets) {
      if (widget.id.empty() || seen.contains(widget.id)) {
        widget.id = uniqueId({});
      }
      seen.insert(widget.id);
      if (auto* spot = std::get_if<GridSpot>(&widget.spot)) {
        spot->place = bounded(spot->place, spot->size);
        if (spot->home) {
          spot->home = bounded(*spot->home, spot->size);
        }
      }
    }
    relayout();
  }

  void WidgetLayout::setScreens(std::vector<LayoutScreen> screens, ScreenResolver resolve) {
    m_screens.clear();
    for (LayoutScreen& screen : screens) {
      if (!std::ranges::contains(m_screens, screen.key, &LayoutScreen::key)) {
        m_screens.push_back(std::move(screen));
      }
    }
    m_resolve = std::move(resolve);
    relayout();
  }

  const LayoutScreen* WidgetLayout::screenFor(std::string_view outputName) const {
    std::string key{outputName};
    if (m_resolve) {
      const auto resolved = m_resolve(outputName);
      if (!resolved) {
        return nullptr;
      }
      key = *resolved;
    } else if (key.empty() && !m_screens.empty()) {
      key = m_screens.front().key;
    }
    const auto it = std::ranges::find(m_screens, key, &LayoutScreen::key);
    return it == m_screens.end() ? nullptr : &*it;
  }

  GridWidgetState* WidgetLayout::find(std::string_view id) {
    const auto it = std::ranges::find(m_widgets, id, &GridWidgetState::id);
    return it == m_widgets.end() ? nullptr : &*it;
  }

  const GridWidgetState* WidgetLayout::find(std::string_view id) const {
    const auto it = std::ranges::find(m_widgets, id, &GridWidgetState::id);
    return it == m_widgets.end() ? nullptr : &*it;
  }

  DropTarget WidgetLayout::makeDropTarget(const LayoutScreen& screen, GridSpan size, GridPlace place) const {
    WidgetBox box = boxOf(screen.grid, place, size);
    box.x += screen.usableX;
    box.y += screen.usableY;
    return {screen.key, size, place, box};
  }

  std::string WidgetLayout::uniqueId(std::string_view wanted) const {
    const auto taken = [this](std::string_view id) {
      return std::ranges::contains(m_widgets, id, &GridWidgetState::id);
    };
    if (!wanted.empty() && !taken(wanted)) {
      return std::string(wanted);
    }
    std::uint64_t counter = 0;
    for (const GridWidgetState& widget : m_widgets) {
      counter = std::max(counter, idCounter(widget.id));
    }
    std::string id;
    do {
      id = std::format("{}{:016x}", kIdPrefix, ++counter);
    } while (taken(id));
    return id;
  }

  std::vector<GridItem> WidgetLayout::shownItems(const std::string& screen) const {
    std::vector<GridItem> items;
    for (const GridWidgetState& widget : m_widgets) {
      const auto shown = m_shown.find(widget.id);
      if (shown == m_shown.end() || shown->second != screen) {
        continue;
      }
      if (const auto* spot = std::get_if<GridSpot>(&widget.spot)) {
        items.push_back({widget.id, spot->size, spot->place, spot->home});
      }
    }
    return items;
  }

  void WidgetLayout::relayout() {
    m_shown.clear();
    std::vector<std::vector<GridWidgetState*>> members(m_screens.size());
    for (GridWidgetState& widget : m_widgets) {
      const LayoutScreen* screen = screenFor(widget.outputName);
      if (screen == nullptr) {
        continue;
      }
      if (widget.outputName.empty()) {
        widget.outputName = screen->key;
      }
      members[static_cast<std::size_t>(screen - m_screens.data())].push_back(&widget);
    }
    for (std::size_t i = 0; i < m_screens.size(); ++i) {
      layoutScreen(m_screens[i], members[i]);
    }
  }

  GridSpan
  WidgetLayout::spanOn(GridWidgetState& widget, const LayoutScreen& screen, GridSpan size, const WidgetBox& box) const {
    if (!m_footprint) {
      return size;
    }
    if (auto own = m_footprint(widget, screen, box)) {
      const GridSpan room = own->fine ? freeRoom(screen.grid) : GridSpan{screen.grid.columns, screen.grid.rows};
      own->columns = std::clamp(own->columns, 1, std::max(1, room.columns));
      own->rows = std::clamp(own->rows, 1, std::max(1, room.rows));
      return *own;
    }
    // A widget that no longer has a footprint of its own takes the named size nearest to it.
    return namedSize(size) ? size : GridSpan(nearestSize(screen.grid, box.width, box.height));
  }

  void WidgetLayout::layoutScreen(const LayoutScreen& screen, const std::vector<GridWidgetState*>& members) {
    for (GridWidgetState* widget : members) {
      if (auto* spot = std::get_if<GridSpot>(&widget->spot)) {
        const GridSpan saved = spot->size;
        spot->size = spanOn(*widget, screen, saved, boxOf(screen.grid, spot->place, saved));
        const auto kept = [&](const GridPlace& place) {
          // A clock from when it took whole cells, or a widget that lies in them again.
          return bounded(
              spot->size.fine != saved.fine ? placeFor(screen.grid, place, saved, spot->size) : place, spot->size
          );
        };
        spot->place = kept(spot->place);
        if (spot->home) {
          spot->home = kept(*spot->home);
        }
      }
    }
    // Seats every grid widget of the screen and returns those that have a place. A waiting one is left with its
    // home as its place, so that the saved form reads back to the same layout.
    const auto refitAll = [&] {
      std::vector<GridItem> items;
      std::vector<GridItem> waiting;
      std::unordered_map<std::string_view, GridSpot*> spots;
      for (GridWidgetState* widget : members) {
        if (auto* spot = std::get_if<GridSpot>(&widget->spot)) {
          items.push_back({widget->id, spot->size, spot->place, spot->home});
          spots.emplace(widget->id, spot);
        }
      }
      refit(screen.grid, items, waiting);
      for (const GridItem& item : items) {
        GridSpot& spot = *spots.at(item.id);
        spot.place = item.place;
        spot.home = item.home;
      }
      for (const GridItem& item : waiting) {
        GridSpot& spot = *spots.at(item.id);
        spot.place = item.home.value_or(item.place);
        spot.home = spot.place;
      }
      return items;
    };

    std::vector<GridItem> shown = refitAll();
    bool converted = false;
    for (GridWidgetState* widget : members) {
      const auto* old = std::get_if<OldPlace>(&widget->spot);
      if (old == nullptr) {
        continue;
      }
      const GridSpan size = spanOn(
          *widget, screen, nearestSize(screen.grid, old->boxWidth, old->boxHeight),
          {0.0F, 0.0F, old->boxWidth, old->boxHeight}
      );
      const float x = old->screenWidth > 0.0F ? old->cx * (screen.width / old->screenWidth) : old->cx;
      const float y = old->screenHeight > 0.0F ? old->cy * (screen.height / old->screenHeight) : old->cy;
      // A grid too small for the size still gives the widget a place to wait with.
      GridSpec roomy = screen.grid;
      if (!size.fine) {
        roomy.columns = std::max({roomy.columns, kLargestSpan, size.columns});
        roomy.rows = std::max({roomy.rows, kLargestSpan, size.rows});
      }
      const GridPlace wanted = placeOnScreen(screen, roomy, x, y, size).value_or(GridPlace{});
      if (const auto free = nearestFree(screen.grid, shown, size, wanted)) {
        shown.push_back({widget->id, size, *free});
        widget->spot = GridSpot{size, *free};
      } else {
        widget->spot = GridSpot{size, wanted, wanted};
      }
      converted = true;
    }
    if (converted) {
      shown = refitAll();
    }
    for (const GridItem& item : shown) {
      m_shown.emplace(item.id, screen.key);
    }
  }

  std::vector<PlacedWidget> WidgetLayout::shown() const {
    std::vector<PlacedWidget> placed;
    placed.reserve(m_shown.size());
    for (const GridWidgetState& widget : m_widgets) {
      const auto shown = m_shown.find(widget.id);
      const auto* spot = std::get_if<GridSpot>(&widget.spot);
      if (shown == m_shown.end() || spot == nullptr) {
        continue;
      }
      const auto screen = std::ranges::find(m_screens, shown->second, &LayoutScreen::key);
      WidgetBox box = boxOf(screen->grid, spot->place, spot->size);
      box.x += screen->usableX;
      box.y += screen->usableY;
      placed.push_back({widget, screen->key, spot->size, box});
    }
    return placed;
  }

  std::optional<DropTarget>
  WidgetLayout::previewMove(std::string_view id, std::string_view screen, float x, float y) const {
    const GridWidgetState* widget = find(id);
    const auto target = std::ranges::find(m_screens, screen, &LayoutScreen::key);
    if (m_readOnly || widget == nullptr || target == m_screens.end()) {
      return std::nullopt;
    }
    const auto* spot = std::get_if<GridSpot>(&widget->spot);
    if (spot == nullptr) {
      return std::nullopt;
    }
    GridWidgetState probe = *widget;
    const GridSpan size = spanOn(probe, *target, spot->size, boxOf(target->grid, spot->place, spot->size));
    const auto wanted = placeOnScreen(*target, target->grid, x, y, size);
    if (!wanted) {
      return std::nullopt;
    }
    std::vector<GridItem> items = shownItems(target->key);
    std::erase_if(items, [id](const GridItem& item) { return item.id == id; });
    items.push_back({std::string(id), size, *wanted});
    if (!desktop_widgets::move(target->grid, items, id, *wanted)) {
      return std::nullopt;
    }
    return makeDropTarget(*target, size, items.back().place);
  }

  std::optional<DropTarget> WidgetLayout::previewAdd(
      const GridWidgetState& widget, std::string_view screen, GridSpan size, float x, float y
  ) const {
    const auto target = std::ranges::find(m_screens, screen, &LayoutScreen::key);
    if (m_readOnly || target == m_screens.end()) {
      return std::nullopt;
    }
    GridWidgetState probe = widget;
    const GridSpan resolved = spanOn(probe, *target, size, {});
    const auto wanted = placeOnScreen(*target, target->grid, x, y, resolved);
    if (!wanted) {
      return std::nullopt;
    }
    const auto free = nearestFree(target->grid, shownItems(target->key), resolved, *wanted);
    if (!free) {
      return std::nullopt;
    }
    return makeDropTarget(*target, resolved, *free);
  }

  std::optional<DropTarget> WidgetLayout::previewResize(std::string_view id, GridSpan size) const {
    const GridWidgetState* widget = find(id);
    const auto shown = m_shown.find(std::string(id));
    if (m_readOnly || widget == nullptr || shown == m_shown.end()) {
      return std::nullopt;
    }
    const auto screen = std::ranges::find(m_screens, shown->second, &LayoutScreen::key);
    const auto& spot = std::get<GridSpot>(widget->spot);
    GridWidgetState probe = *widget;
    if (spanOn(probe, *screen, size, boxOf(screen->grid, spot.place, spot.size)) != size) {
      return std::nullopt;
    }
    std::vector<GridItem> items = shownItems(shown->second);
    if (!desktop_widgets::resize(screen->grid, items, id, size)) {
      return std::nullopt;
    }
    const auto item = std::ranges::find(items, id, &GridItem::id);
    return makeDropTarget(*screen, size, item->place);
  }

  std::optional<DropTarget> WidgetLayout::previewSettings(
      std::string_view id, const std::unordered_map<std::string, WidgetSettingValue>& settings
  ) const {
    const GridWidgetState* widget = find(id);
    const auto shown = m_shown.find(std::string(id));
    if (m_readOnly || widget == nullptr || shown == m_shown.end()) {
      return std::nullopt;
    }
    const auto screen = std::ranges::find(m_screens, shown->second, &LayoutScreen::key);
    const auto& spot = std::get<GridSpot>(widget->spot);
    GridWidgetState probe = *widget;
    probe.settings = settings;
    const GridSpan size = spanOn(probe, *screen, spot.size, boxOf(screen->grid, spot.place, spot.size));
    if (size == spot.size) {
      return makeDropTarget(*screen, size, spot.place);
    }
    std::vector<GridItem> items = shownItems(shown->second);
    if (!desktop_widgets::resize(screen->grid, items, id, size)) {
      return std::nullopt;
    }
    return makeDropTarget(*screen, size, std::ranges::find(items, id, &GridItem::id)->place);
  }

  bool WidgetLayout::move(std::string_view id, std::string_view screen, float x, float y) {
    const auto drop = previewMove(id, screen, x, y);
    if (!drop) {
      return false;
    }
    GridWidgetState* widget = find(id);
    const auto target = std::ranges::find(m_screens, drop->screen, &LayoutScreen::key);
    auto& spot = std::get<GridSpot>(widget->spot);
    spot.size = spanOn(*widget, *target, spot.size, boxOf(target->grid, spot.place, spot.size));
    spot.place = drop->place;
    spot.home.reset();
    if (screenFor(widget->outputName) != &*target) {
      widget->outputName = target->key;
    }
    relayout();
    return true;
  }

  bool WidgetLayout::resize(std::string_view id, GridSpan size) {
    const auto drop = previewResize(id, size);
    if (!drop) {
      return false;
    }
    GridWidgetState* widget = find(id);
    widget->spot = GridSpot{drop->size, drop->place};
    relayout();
    return true;
  }

  bool WidgetLayout::applyPlaces(std::string_view screen, std::span<const GridItem> places) {
    const auto target = std::ranges::find(m_screens, screen, &LayoutScreen::key);
    if (m_readOnly || places.empty() || target == m_screens.end()) {
      return false;
    }
    std::vector<GridItem> proposed = shownItems(target->key);
    std::unordered_set<std::string_view> seen;
    bool changed = false;
    for (const GridItem& update : places) {
      if (!seen.insert(update.id).second) {
        return false;
      }
      const auto it = std::ranges::find(proposed, update.id, &GridItem::id);
      if (it == proposed.end() || it->size != update.size) {
        return false;
      }
      if (it->place != update.place) {
        it->place = update.place;
        changed = true;
      }
    }
    if (!changed) {
      return false;
    }
    for (const GridItem& item : proposed) {
      if (!fits(target->grid, proposed, item)) {
        return false;
      }
    }
    for (const GridItem& update : places) {
      GridWidgetState* widget = find(update.id);
      auto& spot = std::get<GridSpot>(widget->spot);
      if (spot.place != update.place) {
        spot.place = update.place;
        spot.home.reset();
      }
    }
    relayout();
    return true;
  }

  bool WidgetLayout::add(GridWidgetState widget, std::string_view screen, GridSpan size, float x, float y) {
    const auto drop = previewAdd(widget, screen, size, x, y);
    if (!drop) {
      return false;
    }
    const auto target = std::ranges::find(m_screens, drop->screen, &LayoutScreen::key);
    widget.id = uniqueId(widget.id);
    widget.outputName = target->key;
    widget.spot = GridSpot{spanOn(widget, *target, size, {}), drop->place};
    m_widgets.push_back(std::move(widget));
    relayout();
    return true;
  }

  bool WidgetLayout::remove(std::string_view id) {
    if (m_readOnly || std::erase_if(m_widgets, [id](const GridWidgetState& widget) { return widget.id == id; }) == 0) {
      return false;
    }
    relayout();
    return true;
  }

  bool WidgetLayout::update(
      std::string_view id, std::string type, bool enabled, std::unordered_map<std::string, WidgetSettingValue> settings
  ) {
    GridWidgetState* widget = find(id);
    if (m_readOnly || widget == nullptr) {
      return false;
    }
    widget->type = std::move(type);
    widget->enabled = enabled;
    widget->settings = std::move(settings);
    auto* spot = std::get_if<GridSpot>(&widget->spot);
    const auto shown = m_shown.find(std::string(id));
    const LayoutScreen* screen = screenFor(widget->outputName);
    if (shown != m_shown.end()) {
      screen = &*std::ranges::find(m_screens, shown->second, &LayoutScreen::key);
    }
    if (spot == nullptr || screen == nullptr) {
      return true;
    }
    const GridSpan size = spanOn(*widget, *screen, spot->size, boxOf(screen->grid, spot->place, spot->size));
    if (size != spot->size && !resize(id, size)) {
      spot->size = size;
      relayout();
    }
    return true;
  }

} // namespace desktop_widgets
