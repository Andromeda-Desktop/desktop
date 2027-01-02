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
    // The longest side of a widget, in screens.
    constexpr float kMostScreens = 2.0F;

    GridPlace bounded(const GridPlace& place, const GridSpan& size) {
      const int first = size.fine ? -kMaxGridIndex : 0;
      return {
          std::clamp(place.column, first, kMaxGridIndex),
          std::clamp(place.row, first, kMaxGridIndex),
          size.quarter ? std::clamp(place.quarter, 0, 3) : 0,
      };
    }

    // The share of `extent` at `value`; the middle for no number.
    float shareOf(float value, float extent) {
      if (!std::isfinite(value) || !(extent > 0.0F)) {
        return 0.5F;
      }
      return std::clamp(value / extent, 0.0F, 1.0F);
    }

    float sideOf(float side, float screen) {
      const float most = std::max(kLeastExtent, kMostScreens * screen);
      return std::isfinite(side) ? std::clamp(side, kLeastExtent, most) : kLeastExtent;
    }

    float scaleOf(const LayoutScreen& screen) { return screen.grid.scale > 0.0F ? screen.grid.scale : 1.0F; }

    // No larger than kMostScreens of the screen, and no smaller than kLeastExtent.
    WidgetExtent sizeOn(const LayoutScreen& screen, const WidgetExtent& size) {
      const float scale = scaleOf(screen);
      return {sideOf(size.width, screen.width / scale), sideOf(size.height, screen.height / scale)};
    }

    WidgetBox boxAt(const LayoutScreen& screen, const FreeSpot& spot, const WidgetExtent& size) {
      const float width = size.width * scaleOf(screen);
      const float height = size.height * scaleOf(screen);
      return {spot.x * screen.width - width * 0.5F, spot.y * screen.height - height * 0.5F, width, height};
    }

    FreeSpot spotAt(const LayoutScreen& screen, float x, float y) {
      return {.x = shareOf(x, screen.width), .y = shareOf(y, screen.height)};
    }

    // Where a widget of an older form lay; no size where it had none.
    WidgetBox oldBox(const LayoutScreen& screen, const GridSpot& spot) {
      const GridPlace place = bounded(spot.home.value_or(spot.place), spot.size);
      WidgetBox box = boxOf(screen.grid, place, spot.size);
      box.x += screen.usableX;
      box.y += screen.usableY;
      return box;
    }

    WidgetBox oldBox(const LayoutScreen& screen, const OldPlace& old) {
      const float x = old.screenWidth > 0.0F ? old.cx * (screen.width / old.screenWidth) : old.cx;
      const float y = old.screenHeight > 0.0F ? old.cy * (screen.height / old.screenHeight) : old.cy;
      if (!(old.boxWidth > 0.0F) || !(old.boxHeight > 0.0F)) {
        return {x, y, 0.0F, 0.0F};
      }
      return {x - old.boxWidth * 0.5F, y - old.boxHeight * 0.5F, old.boxWidth, old.boxHeight};
    }

    bool sized(const WidgetBox& box) { return box.width > 0.0F && box.height > 0.0F; }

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

  WidgetExtent extentOf(WidgetSize size) {
    const WidgetBox box = boxOf(GridSpec{}, {}, size);
    return {box.width, box.height};
  }

  WidgetSize nearestSize(std::span<const WidgetSize> sizes, const WidgetExtent& extent) {
    if (sizes.empty() || !(extent.width > 0.0F) || !(extent.height > 0.0F)) {
      return WidgetSize::Small;
    }
    return std::ranges::min(sizes, {}, [&extent](WidgetSize size) {
      const WidgetExtent named = extentOf(size);
      const float wider = std::log(extent.width / named.width);
      const float higher = std::log(extent.height / named.height);
      return 2.0F * std::abs(wider - higher) + 0.5F * std::abs(wider + higher);
    });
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
    return screenOf(key);
  }

  const LayoutScreen* WidgetLayout::screenOf(std::string_view key) const {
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

  const WidgetLayout::Shown* WidgetLayout::editable(std::string_view id) const {
    const auto it = m_shown.find(std::string(id));
    return m_readOnly || it == m_shown.end() ? nullptr : &it->second;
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

  WidgetBox WidgetLayout::settle(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& before) const {
    WidgetBox box = before;
    if (const auto* grid = std::get_if<GridSpot>(&widget.spot)) {
      box = oldBox(screen, *grid);
    } else if (const auto* old = std::get_if<OldPlace>(&widget.spot)) {
      box = oldBox(screen, *old);
    }
    if (!std::holds_alternative<FreeSpot>(widget.spot)) {
      FreeSpot spot = spotAt(screen, box.x + box.width * 0.5F, box.y + box.height * 0.5F);
      if (sized(box)) {
        const WidgetExtent size = sizeFor(widget, screen, {box.width / scaleOf(screen), box.height / scaleOf(screen)});
        spot.width = size.width;
        spot.height = size.height;
      }
      widget.spot = spot;
    }
    auto& spot = std::get<FreeSpot>(widget.spot);
    if (spot.width > 0.0F) {
      box = boxAt(screen, spot, {spot.width, spot.height});
    }
    if (const auto own = m_ownSize ? m_ownSize(widget, screen, box) : std::nullopt) {
      spot.width = 0.0F;
      spot.height = 0.0F;
      return boxAt(screen, spot, *own);
    }
    if (spot.width > 0.0F) {
      return boxAt(screen, spot, sizeFor(widget, screen, {spot.width, spot.height}));
    }
    const WidgetExtent size = sized(box)
        ? sizeFor(widget, screen, {box.width / scaleOf(screen), box.height / scaleOf(screen)})
        : extentOf(WidgetSize::Small);
    if (m_ownSize) {
      spot.width = size.width;
      spot.height = size.height;
    }
    return boxAt(screen, spot, size);
  }

  bool WidgetLayout::hasOwnSize(std::string_view id) const {
    const GridWidgetState* widget = find(id);
    const auto* spot = widget != nullptr ? std::get_if<FreeSpot>(&widget->spot) : nullptr;
    return spot != nullptr && !(spot->width > 0.0F);
  }

  WidgetExtent
  WidgetLayout::sizeFor(const GridWidgetState& widget, const LayoutScreen& screen, const WidgetExtent& size) const {
    const WidgetExtent room = sizeOn(screen, size);
    return m_fitShape ? m_fitShape(widget, room) : room;
  }

  WidgetBox WidgetLayout::resized(GridWidgetState& widget, const LayoutScreen& screen, const WidgetBox& box) const {
    WidgetBox wanted = box;
    if (const auto own = m_ownSize ? m_ownSize(widget, screen, box) : std::nullopt) {
      if (m_fitOwnSize) {
        m_fitOwnSize(widget, screen, box);
      }
      const WidgetExtent size = m_ownSize(widget, screen, box).value_or(*own);
      wanted.width = size.width * scaleOf(screen);
      wanted.height = size.height * scaleOf(screen);
      widget.spot = spotAt(screen, wanted.x + wanted.width * 0.5F, wanted.y + wanted.height * 0.5F);
    } else {
      const WidgetExtent size = sizeFor(widget, screen, {box.width / scaleOf(screen), box.height / scaleOf(screen)});
      wanted.width = size.width * scaleOf(screen);
      wanted.height = size.height * scaleOf(screen);
      FreeSpot spot = spotAt(screen, wanted.x + wanted.width * 0.5F, wanted.y + wanted.height * 0.5F);
      spot.width = size.width;
      spot.height = size.height;
      widget.spot = spot;
    }
    return settle(widget, screen, wanted);
  }

  void WidgetLayout::relayout() {
    const auto before = std::exchange(m_shown, {});
    for (GridWidgetState& widget : m_widgets) {
      const LayoutScreen* screen = screenFor(widget.outputName);
      if (screen == nullptr) {
        continue;
      }
      if (widget.outputName.empty()) {
        widget.outputName = screen->key;
      }
      const auto was = before.find(widget.id);
      const WidgetBox box = was != before.end() && was->second.screen == screen->key ? was->second.box : WidgetBox{};
      m_shown.insert_or_assign(widget.id, Shown{screen->key, settle(widget, *screen, box)});
    }
  }

  std::vector<PlacedWidget> WidgetLayout::shown() const {
    std::vector<PlacedWidget> placed;
    placed.reserve(m_shown.size());
    for (const GridWidgetState& widget : m_widgets) {
      if (const auto shown = m_shown.find(widget.id); shown != m_shown.end()) {
        placed.push_back({widget, shown->second.screen, shown->second.box});
      }
    }
    return placed;
  }

  std::optional<DropTarget>
  WidgetLayout::previewMove(std::string_view id, std::string_view screen, float x, float y) const {
    const Shown* shown = editable(id);
    const LayoutScreen* target = screenOf(screen);
    if (shown == nullptr || target == nullptr) {
      return std::nullopt;
    }
    GridWidgetState probe = *find(id);
    auto& spot = std::get<FreeSpot>(probe.spot);
    const FreeSpot place = spotAt(*target, x, y);
    spot.x = place.x;
    spot.y = place.y;
    return DropTarget{target->key, settle(probe, *target, shown->box)};
  }

  std::optional<DropTarget> WidgetLayout::previewAdd(
      const GridWidgetState& widget, std::string_view screen, WidgetExtent size, float x, float y
  ) const {
    const LayoutScreen* target = screenOf(screen);
    if (m_readOnly || target == nullptr) {
      return std::nullopt;
    }
    GridWidgetState probe = widget;
    FreeSpot spot = spotAt(*target, x, y);
    const WidgetExtent given = sizeFor(widget, *target, size);
    spot.width = given.width;
    spot.height = given.height;
    probe.spot = spot;
    return DropTarget{target->key, settle(probe, *target, {})};
  }

  std::optional<PlacedWidget> WidgetLayout::resizedTo(std::string_view id, const WidgetBox& box) const {
    const Shown* shown = editable(id);
    if (shown == nullptr) {
      return std::nullopt;
    }
    PlacedWidget placed{*find(id), shown->screen, {}};
    placed.box = resized(placed.widget, *screenOf(shown->screen), box);
    return placed;
  }

  std::optional<DropTarget> WidgetLayout::previewResize(std::string_view id, const WidgetBox& box) const {
    const auto placed = resizedTo(id, box);
    return placed ? std::optional(DropTarget{placed->screen, placed->box}) : std::nullopt;
  }

  std::optional<DropTarget> WidgetLayout::previewSettings(
      std::string_view id, const std::unordered_map<std::string, WidgetSettingValue>& settings
  ) const {
    const Shown* shown = editable(id);
    if (shown == nullptr) {
      return std::nullopt;
    }
    GridWidgetState probe = *find(id);
    probe.settings = settings;
    return DropTarget{shown->screen, settle(probe, *screenOf(shown->screen), shown->box)};
  }

  bool WidgetLayout::move(std::string_view id, std::string_view screen, float x, float y) {
    const LayoutScreen* target = screenOf(screen);
    if (editable(id) == nullptr || target == nullptr) {
      return false;
    }
    GridWidgetState* widget = find(id);
    auto& spot = std::get<FreeSpot>(widget->spot);
    const FreeSpot place = spotAt(*target, x, y);
    const bool stays = screenFor(widget->outputName) == target;
    if (stays && spot.x == place.x && spot.y == place.y) {
      return false;
    }
    spot.x = place.x;
    spot.y = place.y;
    if (!stays) {
      widget->outputName = target->key;
    }
    bringToFront(id);
    relayout();
    return true;
  }

  void WidgetLayout::bringToFront(std::string_view id) {
    if (const auto it = std::ranges::find(m_widgets, id, &GridWidgetState::id); it != m_widgets.end()) {
      std::rotate(it, it + 1, m_widgets.end());
    }
  }

  bool WidgetLayout::resize(std::string_view id, const WidgetBox& box) {
    const Shown* shown = editable(id);
    if (shown == nullptr) {
      return false;
    }
    GridWidgetState* widget = find(id);
    GridWidgetState next = *widget;
    (void)resized(next, *screenOf(shown->screen), box);
    if (next == *widget) {
      return false;
    }
    *widget = std::move(next);
    bringToFront(id);
    relayout();
    return true;
  }

  bool WidgetLayout::applyPlaces(std::string_view screen, std::span<const WidgetPlace> places) {
    const LayoutScreen* target = screenOf(screen);
    if (m_readOnly || target == nullptr) {
      return false;
    }
    std::unordered_set<std::string_view> seen;
    for (const WidgetPlace& place : places) {
      const auto shown = m_shown.find(place.id);
      if (!seen.insert(place.id).second || shown == m_shown.end() || shown->second.screen != target->key) {
        return false;
      }
    }
    bool changed = false;
    for (const WidgetPlace& place : places) {
      auto& spot = std::get<FreeSpot>(find(place.id)->spot);
      const FreeSpot next = spotAt(*target, place.x, place.y);
      changed = changed || spot.x != next.x || spot.y != next.y;
      spot.x = next.x;
      spot.y = next.y;
    }
    if (changed) {
      relayout();
    }
    return changed;
  }

  bool WidgetLayout::add(GridWidgetState widget, std::string_view screen, WidgetExtent size, float x, float y) {
    const LayoutScreen* target = screenOf(screen);
    if (m_readOnly || target == nullptr) {
      return false;
    }
    widget.id = uniqueId(widget.id);
    widget.outputName = target->key;
    FreeSpot spot = spotAt(*target, x, y);
    const WidgetExtent given = sizeFor(widget, *target, size);
    spot.width = given.width;
    spot.height = given.height;
    widget.spot = spot;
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
    relayout();
    return true;
  }

} // namespace desktop_widgets
