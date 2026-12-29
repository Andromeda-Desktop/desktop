#include "chrome/tab_bar.h"

#include "config/config.h"
#include "core/color.h"
#include "scene/tab_label_cache.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace andromeda {

  namespace {

    // Thickness of the marker a drop onto the bar draws between two slots.
    constexpr int kDropMarkerThickness = 6;

    void setRectColor(wlr_scene_rect* rect, const std::array<float, 4>& color, float alpha) {
      float premultipliedColor[4]{};
      premultiplied(premultipliedColor, color, alpha);
      wlr_scene_rect_set_color(rect, premultipliedColor);
    }

  } // namespace

  TabBar::TabBar(wlr_scene_tree* parent, std::shared_ptr<TabLabelCache> labels)
      : m_tree(wlr_scene_tree_create(parent)), m_labels(std::move(labels)), m_style(resolveTabBarStyle(config())) {
    wlr_scene_node_set_enabled(&m_tree->node, false);
  }

  TabBar::~TabBar() {
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void TabBar::setModel(TabBarModel model) {
    if (m_model == model) {
      return;
    }
    m_model = std::move(model);
    redraw();
  }

  void TabBar::layout(const ViewChromeGeometry& geometry) {
    if (m_geometry == geometry) {
      return;
    }
    m_geometry = geometry;
    redraw();
  }

  void TabBar::setFocusLevel(float level) {
    level = std::clamp(level, 0.0F, 1.0F);
    if (m_focusLevel == level) {
      return;
    }
    const bool crossed = InkLabel::crosses(m_focusLevel);
    m_focusLevel = level;
    if (!crossed || !InkLabel::crosses(level)) {
      redraw();
      return;
    }
    // Only the active tab shows the focus.
    const size_t first = visibleStrip().first;
    if (m_model.active < first || m_model.active - first >= m_slots.size()) {
      return;
    }
    Slot& slot = m_slots[m_model.active - first];
    if (slot.fill != nullptr) {
      setRectColor(slot.fill, fillColor(m_model.active), m_alpha);
    }
    slot.label.setLevel(m_focusLevel, m_alpha);
  }

  void TabBar::setAlpha(float alpha) {
    alpha = std::clamp(alpha, 0.0F, 1.0F);
    if (m_alpha == alpha) {
      return;
    }
    m_alpha = alpha;
    redraw();
  }

  void TabBar::reloadConfig() {
    TabBarStyle style = resolveTabBarStyle(config());
    if (m_style == style) {
      return;
    }
    m_style = std::move(style);
    redraw();
  }

  std::unique_ptr<ViewChromeAttachment> TabBar::makePreview(wlr_scene_tree* parent) const {
    auto preview = std::make_unique<TabBar>(parent, m_labels);
    syncPreview(*preview);
    return preview;
  }

  void TabBar::syncPreview(ViewChromeAttachment& preview) const {
    auto* bar = dynamic_cast<TabBar*>(&preview);
    if (bar == nullptr) {
      return;
    }
    bar->reloadConfig();
    bar->setFocusLevel(m_focusLevel);
    bar->setModel(m_model);
  }

  int TabBar::zoomed(int value) const {
    return m_geometry.zoom == 1.0 ? value : static_cast<int>(std::lround(value * m_geometry.zoom));
  }

  wlr_box TabBar::zoomed(const wlr_box& box) const {
    // Both edges scale, so slots that met at full size still meet.
    const int x = zoomed(box.x);
    const int y = zoomed(box.y);
    return {.x = x, .y = y, .width = zoomed(box.x + box.width) - x, .height = zoomed(box.y + box.height) - y};
  }

  bool TabBar::drawn() const {
    return !m_model.tabs.empty()
        && !m_geometry.suppressed
        && m_geometry.contentWidth > 0
        && m_geometry.contentHeight > 0
        && m_style.height > 0;
  }

  wlr_box TabBar::localBox() const {
    // The column reserved the bar and one gap beside its tabs' borders, so the bar spans the border's outer extent
    // along that edge and ends one gap short of it.
    const int inset = m_geometry.borderInset;
    const int outerX = m_geometry.contentX - inset;
    const int outerY = m_geometry.contentY - inset;
    const int outerWidth = m_geometry.contentWidth + 2 * inset;
    const int outerHeight = m_geometry.contentHeight + 2 * inset;
    const int bar = m_style.height;
    const int gap = m_model.gap;
    switch (m_style.position) {
    case TabBarPosition::Top:
      return {.x = outerX, .y = outerY - gap - bar, .width = outerWidth, .height = bar};
    case TabBarPosition::Bottom:
      return {.x = outerX, .y = outerY + outerHeight + gap, .width = outerWidth, .height = bar};
    case TabBarPosition::Left:
      return {.x = outerX - gap - bar, .y = outerY, .width = bar, .height = outerHeight};
    case TabBarPosition::Right:
      return {.x = outerX + outerWidth + gap, .y = outerY, .width = bar, .height = outerHeight};
    }
    return {};
  }

  int TabBar::length() const {
    const wlr_box bar = localBox();
    return across() ? bar.width : bar.height;
  }

  int TabBar::thickness() const {
    const wlr_box bar = localBox();
    return across() ? bar.height : bar.width;
  }

  wlr_box TabBar::span(int start, int extent) const {
    const int depth = thickness();
    if (across()) {
      return {.x = start, .y = 0, .width = extent, .height = depth};
    }
    return {.x = 0, .y = start, .width = depth, .height = extent};
  }

  wlr_box TabBar::layoutBox() const {
    int frameX = 0;
    int frameY = 0;
    if (!drawn()
        || m_tree->node.parent == nullptr
        || !wlr_scene_node_coords(&m_tree->node.parent->node, &frameX, &frameY)) {
      return {};
    }
    const wlr_box local = localBox();
    return {.x = frameX + local.x, .y = frameY + local.y, .width = local.width, .height = local.height};
  }

  void TabBar::redraw() {
    if (!drawn()) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
      return;
    }
    const wlr_box bar = localBox();
    wlr_scene_node_set_position(&m_tree->node, zoomed(bar.x), zoomed(bar.y));
    // Only the slots on show exist, so a column of many tabs draws, and renders titles for, no more than its strip.
    const TabStrip strip = visibleStrip();
    const size_t tabs = m_model.tabs.size();
    const int barLength = length();
    const TabBarParts parts = tabBarParts(barLength, thickness(), m_style.tabGap, strip.count < tabs, m_style.ui);
    while (m_slots.size() > strip.count) {
      destroySlot(m_slots.back());
      m_slots.pop_back();
    }
    m_slots.resize(strip.count);
    for (size_t position = 0; position < m_slots.size(); ++position) {
      const TabSlot slot = tabSlot(parts.slotsWidth, strip.count, position, m_style.tabGap);
      drawSlot(m_slots[position], strip.first + position, span(parts.slotsX + slot.x, slot.width));
    }
    // The buttons cycle through every tab, wrapping at the ends, so neither ever has nothing to do.
    const bool cycles = parts.buttonWidth > 0;
    drawButton(m_previousButton, cycles, span(0, parts.buttonWidth), across() ? "‹" : "▴");
    drawButton(m_nextButton, cycles, span(barLength - parts.buttonWidth, parts.buttonWidth), across() ? "›" : "▾");
    wlr_scene_node_set_enabled(&m_tree->node, true);
  }

  TabStrip TabBar::visibleStrip() const {
    const size_t tabs = m_model.tabs.size();
    const size_t first = std::min(m_model.strip.first, tabs);
    const size_t count = m_model.strip.count == 0 ? tabs - first : std::min(m_model.strip.count, tabs - first);
    return {.first = first, .count = count};
  }

  TabBarPoint TabBar::pointAt(double localX, double localY) const {
    if (!drawn()) {
      return {};
    }
    // Across its slots the bar is the line the geometry measures; across its thickness, any point inside counts.
    const double along = across() ? localX : localY;
    const double through = across() ? localY : localX;
    if (through < 0.0 || through >= static_cast<double>(thickness())) {
      return {};
    }
    return tabBarPointAt(
        length(), thickness(), m_style.tabGap, visibleStrip(), m_model.tabs.size(), along, m_style.ui
    );
  }

  TabBarDrop TabBar::dropAt(double localX, double localY) const {
    const int barLength = length();
    const TabDropPoint point = tabBarDropAt(
        barLength, thickness(), m_style.tabGap, visibleStrip(), m_model.tabs.size(), across() ? localX : localY,
        m_style.ui
    );
    const int marker = std::max(2, static_cast<int>(std::lround(kDropMarkerThickness * m_style.ui)));
    const int start = std::clamp(point.boundary - marker / 2, 0, std::max(0, barLength - marker));
    return {.row = point.row, .marker = span(start, marker)};
  }

  std::array<float, 4> TabBar::fillColor(size_t index) const {
    const ColorSettings::TabBar& colors = m_style.colors;
    if (index == m_model.active) {
      return mixedColor(colors.activeUnfocused, colors.active, m_focusLevel);
    }
    return m_model.tabs[index].urgent ? colors.urgent : colors.background;
  }

  TabBar::Inks TabBar::textInks(size_t index) const {
    const ColorSettings::TabBar& colors = m_style.colors;
    if (index == m_model.active) {
      return {.unfocused = colors.activeUnfocusedText, .focused = colors.activeText};
    }
    const std::array<float, 4>& ink = m_model.tabs[index].urgent ? colors.urgentText : colors.text;
    return {.unfocused = ink, .focused = ink};
  }

  void TabBar::drawSlot(Slot& slot, size_t index, const wlr_box& rect) {
    drawFill(slot, rect, fillColor(index), m_alpha);
    const std::string_view title = m_style.look == TabBarLook::Titles ? m_model.tabs[index].title : std::string_view{};
    drawText(slot, title, textInks(index), rect, m_style.padding, m_style.titleAlign, m_alpha);
  }

  void TabBar::drawButton(Slot& button, bool shown, const wlr_box& rect, std::string_view glyph) {
    if (!shown) {
      destroySlot(button);
      return;
    }
    drawFill(button, rect, m_style.colors.background, m_alpha);
    const std::string_view text = m_style.look == TabBarLook::Titles ? glyph : std::string_view{};
    const Inks inks{.unfocused = m_style.colors.text, .focused = m_style.colors.text};
    drawText(button, text, inks, rect, 0, TitleAlign::Center, m_alpha);
  }

  void TabBar::drawFill(Slot& slot, const wlr_box& rect, const std::array<float, 4>& color, float alpha) {
    if (slot.fill == nullptr) {
      const float clear[4]{};
      slot.fill = wlr_scene_rect_create(m_tree, 1, 1, clear);
      slot.fill->accepts_input = false;
    }
    const wlr_box drawn = zoomed(rect);
    const int width = std::max(1, drawn.width);
    const int height = std::max(1, drawn.height);
    wlr_scene_node_set_position(&slot.fill->node, drawn.x, drawn.y);
    wlr_scene_rect_set_size(slot.fill, width, height);
    wlr_scene_rect_set_corner_radius(slot.fill, std::min({zoomed(m_style.cornerRadius), height / 2, width / 2}));
    setRectColor(slot.fill, color, alpha);
  }

  void TabBar::drawText(
      Slot& slot, std::string_view text, const Inks& inks, const wlr_box& rect, int padding, TitleAlign align, float alpha
  ) {
    const TabLabelRequest request{
        .text = text,
        .font = m_style.font,
        .maxWidth = rect.width - 2 * padding,
        .scale = m_geometry.scale,
        .fontScale = m_style.ui,
    };
    InkLabel& label = slot.label;
    if (!label.show(m_tree, *m_labels, request, inks.unfocused, inks.focused, m_focusLevel)) {
      return;
    }
    label.setLevel(m_focusLevel, alpha);
    int x = rect.x + padding;
    switch (align) {
    case TitleAlign::Left:
      break;
    case TitleAlign::Center:
      x = rect.x + std::max(0, (rect.width - label.width()) / 2);
      break;
    case TitleAlign::Right:
      x = rect.x + std::max(padding, rect.width - padding - label.width());
      break;
    }
    label.place(
        zoomed(x), zoomed(rect.y + std::max(0, (rect.height - label.height()) / 2)), zoomed(label.width()),
        zoomed(label.height())
    );
  }

  void TabBar::destroySlot(Slot& slot) {
    slot.label.drop();
    if (slot.fill != nullptr) {
      wlr_scene_node_destroy(&slot.fill->node);
      slot.fill = nullptr;
    }
  }

} // namespace andromeda
