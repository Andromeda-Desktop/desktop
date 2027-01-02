#include "shell/lockscreen/lock_editor_free.h"

#include "render/core/color.h"
#include "render/core/render_styles.h"
#include "render/core/renderer.h"
#include "render/scene/node.h"
#include "render/scene/rect_node.h"
#include "shell/auth/lock_ink.h"
#include "shell/desktop/clock_model.h"
#include "shell/desktop/desktop_widget.h"
#include "shell/desktop/desktop_widget_factory.h"
#include "shell/desktop/glass_clock_widget.h"
#include "shell/desktop/widget_catalogue.h"
#include "shell/desktop_layer/edit/widget_edit_view.h"
#include "shell/editor/corner_button.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {
  constexpr Color kNoFill = rgba(0.0F, 0.0F, 0.0F, 0.0F);

  RectNode* addRect(Node& parent) {
    auto rect = std::make_unique<RectNode>();
    rect->setHitTestVisible(false);
    return static_cast<RectNode*>(parent.addChild(std::move(rect)));
  }

  Label* addLabel(Node& parent, FontWeight weight) {
    auto label = std::make_unique<Label>();
    label->setFontWeight(weight);
    return static_cast<Label*>(parent.addChild(std::move(label)));
  }

  void place(RectNode* node, const AuthRect& r, const RoundedRectStyle& style) {
    node->setVisible(true);
    node->setPosition(r.x, r.y);
    node->setSize(r.w, r.h);
    node->setStyle(style);
  }

  bool inside(const AuthRect& r, float x, float y) { return x >= r.x && x < r.right() && y >= r.y && y < r.bottom(); }

} // namespace

LockEditorFree::LockEditorFree() = default;

LockEditorFree::~LockEditorFree() { clear(); }

void LockEditorFree::setFactory(
    const DesktopWidgetFactory* factory, AnimationManager* animations, LockGlass* glass, std::function<void()> refresh
) {
  m_factory = factory;
  m_glass = glass;
  m_animations = animations;
  m_refresh = std::move(refresh);
}

bool LockEditorFree::bare(const Item& item) { return desktop_clock::drawn(item.type, item.settings); }

GridWidgetState LockEditorFree::Item::saved(const std::string& output, float width, float height, float scale) const {
  FreeSpot spot{.x = (box.x + box.w * 0.5F) / width, .y = (box.y + box.h * 0.5F) / height};
  // The size of a clock or a text is one of its settings.
  if (!bare(*this)) {
    spot.width = box.w / scale;
    spot.height = box.h / scale;
  }
  return {.id = id, .type = type, .outputName = output, .settings = settings, .spot = spot};
}

ClockDepth::Answer LockEditorFree::answerOf(const std::string& id) const {
  const auto live = std::ranges::find(m_live, id, &Live::id);
  if (live == m_live.end()) {
    return ClockDepth::Answer::Nothing;
  }
  return live->depth != nullptr      ? live->depth->answer()
      : live->pictureDepth != nullptr ? live->pictureDepth->answer()
                                      : ClockDepth::Answer::Nothing;
}

void LockEditorFree::clear() {
  if (m_glass != nullptr) {
    m_glass->setPlaced({});
  }
  for (Live& live : m_live) {
    if (live.widget != nullptr) {
      live.widget->setUpdateCallback(nullptr);
      live.widget->setLayoutCallback(nullptr);
      live.widget->setRedrawCallback(nullptr);
    }
  }
  m_live.clear();
}

void LockEditorFree::drop(Live& live) {
  if (live.node == nullptr) {
    return;
  }
  live.widget->setUpdateCallback(nullptr);
  live.widget->setLayoutCallback(nullptr);
  live.widget->setRedrawCallback(nullptr);
  (void)m_group->removeChild(live.node);
  live.node = nullptr;
}

LockEditorFree::Live* LockEditorFree::liveFor(const Item& item, const GridWidgetState& widget) {
  const desktop_widgets::WidgetSize shape = desktop_edit::shapeOf(widget);
  const auto it = std::ranges::find_if(m_live, [&](const Live& live) { return live.id == item.id && live.type == item.type; });
  if (it != m_live.end()) {
    // A clock or a text takes new settings as it is.
    if (it->widget == nullptr || it->glass != nullptr || (it->shape == shape && it->settings == item.settings)) {
      return it->widget != nullptr ? &*it : nullptr;
    }
    drop(*it);
    m_live.erase(it);
  }
  Live live{.id = item.id, .type = item.type, .settings = item.settings, .shape = shape};
  if (m_factory != nullptr) {
    live.widget = m_factory->createCard(item.type, item.settings, 1.0F, shape);
    live.card = live.widget != nullptr;
    if (!live.card) {
      live.widget = m_factory->create(item.type, item.settings, 1.0F);
    }
  }
  if (live.widget != nullptr) {
    live.widget->create();
    live.glass = dynamic_cast<DesktopGlassClock*>(live.widget.get());
    if (live.glass != nullptr) {
      live.glass->useOnLock();
      live.depth = m_glass->makeDepth();
    } else if (desktop_edit::standsBehind(widget)) {
      live.pictureDepth = std::make_unique<PictureDepth>(m_glass->makeDepth());
    }
    live.widget->setAnimationManager(m_animations);
    const auto refresh = [this] {
      if (m_refresh) {
        m_refresh();
      }
    };
    live.widget->setUpdateCallback(refresh);
    live.widget->setLayoutCallback([refresh, laid = live.laid] {
      laid->current = false;
      refresh();
    });
    live.widget->setRedrawCallback(refresh);
    live.node = m_group->addChild(std::make_unique<Node>());
    live.node->addChild(live.widget->releaseRoot());
  }
  m_live.push_back(std::move(live));
  return m_live.back().widget != nullptr ? &m_live.back() : nullptr;
}

void LockEditorFree::build(Node& root) {
  m_group = root.addChild(std::make_unique<Node>());
  // As on the lock: under the account column, and the marks over everything.
  m_group->setZIndex(5);
  m_marks = root.addChild(std::make_unique<Node>());
  m_marks->setZIndex(9);
  // The editor builds a new scene on each open; nodes of the last scene are freed.
  m_boxes.clear();
  clear();
  m_drag = {};
}

void LockEditorFree::layout(Renderer& renderer, const State& state, float scale) {
  m_state = state;
  const float s = std::max(0.1F, scale);
  m_scale = s;
  m_group->setVisible(!state.items.empty());
  m_marks->setVisible(!state.items.empty());

  // Each item in turn: its glass, then its live widget.
  while (m_boxes.size() < state.items.size()) {
    Box box;
    box.bg = addRect(*m_group);
    box.bg->setZIndex(2 * static_cast<int>(m_boxes.size()));
    box.ring = addRect(*m_marks);
    box.name = addLabel(*m_group, FontWeight::Medium);
    box.name->setZIndex((2 * static_cast<int>(m_boxes.size())) + 1);
    for (Corner& corner : box.corners) {
      corner.node = m_marks->addChild(std::make_unique<Node>());
      corner.node->setHitTestVisible(false);
      corner.node->setZIndex(1);
    }
    m_boxes.push_back(box);
  }
  // Drop the live widgets of removed items.
  const auto placedNow = [this] {
    std::vector<LockGlass::Placed> placed;
    for (const Item& item : m_state.items) {
      const auto live = std::ranges::find_if(m_live, [&](const Live& each) {
        return each.id == item.id && each.type == item.type && each.widget != nullptr;
      });
      if (live == m_live.end()) {
        continue;
      }
      LockGlass::Placed each{
          .widget = live->widget.get(), .node = live->node, .text = {}, .depth = live->pictureDepth.get()
      };
      if (live->glass != nullptr) {
        each.text = {.clock = live->glass, .depth = live->depth.get(), .node = live->node};
      }
      placed.push_back(each);
    }
    return placed;
  };
  m_glass->setPlaced(placedNow());
  std::erase_if(m_live, [&](Live& live) {
    const bool kept = std::ranges::any_of(state.items, [&](const Item& item) {
      return item.id == live.id && item.type == live.type;
    });
    if (!kept) {
      drop(live);
    }
    return !kept;
  });
  for (std::size_t i = 0; i < m_boxes.size(); ++i) {
    Box& box = m_boxes[i];
    const bool shown = i < state.items.size();
    const bool plain = shown && bare(state.items[i]);
    const int index = static_cast<int>(i);
    const bool ring = shown && (index == state.selected || index == state.hover.index);
    box.ring->setVisible(ring);
    box.name->setVisible(shown);
    box.bg->setVisible(shown && !plain);
    if (!shown) {
      box.rect = {};
      continue;
    }
    const Item& item = state.items[i];
    box.rect = item.box;
    if (!plain) {
      place(box.bg, box.rect,
          RoundedRectStyle{
              .fill = lock_ink::glass(),
              .border = lock_ink::edge(),
              .radius = Style::scaledRadius(Tokens::radiusR16, s),
              .borderWidth = 0.5F * s,
          });
    }
    if (ring) {
      place(box.ring, box.rect,
          RoundedRectStyle{
              .fill = kNoFill,
              .border = lock_ink::accentText(),
              .radius = Style::scaledRadius(Tokens::radiusR16, s),
              .borderWidth = 2.0F * s,
          });
    }
    const GridWidgetState widget = item.saved({}, state.width, state.height, s);
    if (Live* live = liveFor(item, widget); live != nullptr) {
      live->node->setZIndex(2 * index + 1);
      // As on the lock (LockscreenWidgetsHost::sizeWidget), and in the middle of its box.
      const float contentScale = desktop_edit::contentScaleOf(widget, s);
      live->widget->setContentScale(contentScale);
      if (live->card) {
        live->widget->setBox(box.rect.w, box.rect.h);
      } else {
        live->widget->setGridBox(box.rect.w, box.rect.h);
      }
      if (live->glass != nullptr) {
        live->glass->setSettings(desktop_clock::settingsFrom(item.type, item.settings));
        live->glass->setPlace(state.width, state.height, {box.rect.x, box.rect.y, box.rect.w, box.rect.h});
        live->glass->setBackdropLuma(state.luma);
      }
      live->widget->update(renderer);
      const Live::Laid now{
          .current = true,
          .width = box.rect.w,
          .height = box.rect.h,
          .scale = contentScale,
          .radius = Style::scaledRadius(1.0F),
          .textScale = renderer.textScale(),
      };
      if (!live->card || *live->laid != now) {
        *live->laid = now;
        live->widget->layout(renderer);
      }
      const float iw = std::max(1.0F, live->widget->intrinsicWidth());
      const float ih = std::max(1.0F, live->widget->intrinsicHeight());
      live->node->setFrameSize(iw, ih);
      live->node->setPosition(
          std::round(box.rect.x + (box.rect.w - iw) * 0.5F), std::round(box.rect.y + (box.rect.h - ih) * 0.5F)
      );
      const float shrunk = std::min({1.0F, box.rect.w / iw, box.rect.h / ih});
      live->node->setScale(shrunk, shrunk);
      // It brings its own background, as on the lock.
      box.bg->setVisible(false);
      box.name->setVisible(false);
      continue;
    }
    box.name->setText(desktop_edit::widgetName(item.type));
    box.name->setFontSize(Tokens::typeFootnote.size * s);
    box.name->setColor(lock_ink::ink1());
    box.name->setMaxWidth(std::max(0.0F, box.rect.w - 16.0F * s));
    box.name->measure(renderer);
    box.name->setPosition(std::round(box.rect.x + (box.rect.w - box.name->width()) * 0.5F),
                          std::round(box.rect.y + (box.rect.h - box.name->height()) * 0.5F));
  }
  // With those built now.
  m_glass->setPlaced(placedNow());
  layoutCorners(renderer);
}

void LockEditorFree::layoutCorners(Renderer& renderer) {
  const desktop_edit::EditMetrics metrics = desktop_edit::EditMetrics::at(m_scale);
  std::vector<AuthRect> marks;
  for (std::size_t i = 0; i < m_boxes.size(); ++i) {
    Box& box = m_boxes[i];
    const int index = static_cast<int>(i);
    const bool shown = i < m_state.items.size();
    const bool lifted = m_drag.index == index && m_drag.moved && !m_drag.resize;
    const bool marked = shown && !lifted && (m_state.active || index == m_state.selected || index == m_state.hover.index);
    desktop_edit::CornerRects rects;
    if (marked) {
      const auto live = std::ranges::find(m_live, m_state.items[i].id, &Live::id);
      const float radius = live != m_live.end() && live->widget != nullptr ? live->widget->backgroundRadius() : 0.0F;
      rects = desktop_edit::cornerRects(
          {box.rect.x, box.rect.y, box.rect.w, box.rect.h}, radius, m_state.width, m_state.height, Style::rtl(), metrics
      );
    }
    for (const auto button : {desktop_edit::CornerButton::Remove, desktop_edit::CornerButton::Resize}) {
      const bool resize = button == desktop_edit::CornerButton::Resize;
      Corner& corner = box.corners[std::to_underlying(button)];
      const desktop_widgets::WidgetBox& at = resize ? rects.resize : rects.remove;
      const AuthRect rect{at.x, at.y, at.width, at.height};
      const bool visible = marked && cornerFree(i, rect);
      corner.node->setVisible(visible);
      corner.rect = visible ? rect : AuthRect{};
      if (!visible) {
        continue;
      }
      const bool hovered = m_state.hover == Hit{resize ? Target::Resize : Target::Remove, index};
      if (corner.scale != m_scale || corner.hovered != hovered) {
        while (!corner.node->children().empty()) {
          (void)corner.node->removeChild(corner.node->children().back().get());
        }
        desktop_edit::drawCornerButton(
            *corner.node, renderer, button, {0.0F, 0.0F, rect.w, rect.h}, m_scale, hovered
        );
        corner.scale = m_scale;
        corner.hovered = hovered;
      }
      corner.node->setPosition(std::round(rect.x), std::round(rect.y));
      marks.push_back({std::round(rect.x), std::round(rect.y), rect.w, rect.h});
    }
  }
  m_glass->setMarks(std::move(marks));
}

LockEditorFree::Hit LockEditorFree::hitTest(float x, float y) const {
  // The buttons lie over every box, and later items over earlier ones.
  const int count = static_cast<int>(m_state.items.size());
  for (int i = count - 1; i >= 0; --i) {
    const auto& corners = m_boxes[static_cast<std::size_t>(i)].corners;
    if (inside(corners[std::to_underlying(desktop_edit::CornerButton::Resize)].rect, x, y)) {
      return {Target::Resize, i};
    }
    if (inside(corners[std::to_underlying(desktop_edit::CornerButton::Remove)].rect, x, y)) {
      return {Target::Remove, i};
    }
  }
  for (int i = count - 1; i >= 0; --i) {
    if (inside(m_boxes[static_cast<std::size_t>(i)].rect, x, y)) {
      return {Target::Item, i};
    }
  }
  return {};
}

bool LockEditorFree::cornerFree(std::size_t index, const AuthRect& corner) const {
  return std::none_of(
      m_state.items.begin() + static_cast<std::ptrdiff_t>(index) + 1, m_state.items.end(),
      [&](const Item& over) { return inside(over.box, corner.x + corner.w * 0.5F, corner.y + corner.h * 0.5F); }
  );
}

void LockEditorFree::begin(const State& state, int index, bool resize, float x, float y) {
  if (index < 0 || index >= static_cast<int>(state.items.size())) {
    return;
  }
  m_drag = {
      .index = index,
      .resize = resize,
      .startX = x,
      .startY = y,
      .start = state.items[static_cast<std::size_t>(index)].box,
  };
}

bool LockEditorFree::moved(float x, float y) noexcept {
  m_drag.moved = m_drag.moved || std::abs(x - m_drag.startX) > 2.0F || std::abs(y - m_drag.startY) > 2.0F;
  return m_drag.moved;
}

lock_free::Placed LockEditorFree::drag(float x, float y, const lock_free::Field& field) const {
  AuthRect box = m_drag.start;
  const float dx = x - m_drag.startX;
  const float dy = y - m_drag.startY;
  if (m_drag.resize) {
    box.w += dx;
    box.h += dy;
    return lock_free::sized(box, field);
  }
  box.x += dx;
  box.y += dy;
  return lock_free::moved(box, field);
}
