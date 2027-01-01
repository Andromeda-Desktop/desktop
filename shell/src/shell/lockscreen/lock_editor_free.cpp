#include "shell/lockscreen/lock_editor_free.h"

#include "i18n/i18n.h"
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
#include "widgets/desktop_widget_layout.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace {
  constexpr float kHandleStrokeWidth = 1.5F;

  // Mock section 2: zone bands are edges only; Top and Middle dashed, Auth solid.
  constexpr Color kNoFill = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  constexpr float kHandle = 12.0F;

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

  std::string typeLabel(const std::string& type) {
    std::string key = type;
    std::ranges::replace(key, '_', '-');
    return i18n::tr("desktop-widgets.editor.types." + key);
  }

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

bool LockEditorFree::bare(const Item& item) { return item.type == desktop_clock::kWordsType; }

ClockDepth::Answer LockEditorFree::answerOf(const std::string& id) const {
  const auto live = std::ranges::find(m_live, id, &Live::id);
  return live != m_live.end() && live->depth != nullptr ? live->depth->answer() : ClockDepth::Answer::Nothing;
}

void LockEditorFree::clear() {
  if (m_glass != nullptr) {
    m_glass->setTexts({});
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

LockEditorFree::Live* LockEditorFree::liveFor(const Item& item, float scale) {
  const auto it = std::ranges::find_if(m_live, [&](const Live& live) { return live.id == item.id && live.type == item.type; });
  if (it != m_live.end()) {
    return it->widget != nullptr ? &*it : nullptr;
  }
  Live live{.id = item.id, .type = item.type};
  if (m_factory != nullptr) {
    live.widget = m_factory->create(item.type, item.settings, desktop_widgets::widgetContentScale(scale));
  }
  if (live.widget != nullptr) {
    live.widget->create();
    live.glass = dynamic_cast<DesktopGlassClock*>(live.widget.get());
    if (live.glass != nullptr) {
      live.glass->useOnLock();
      live.depth = m_glass->makeDepth();
    }
    live.widget->setAnimationManager(m_animations);
    const auto refresh = [this] {
      if (m_refresh) {
        m_refresh();
      }
    };
    live.widget->setUpdateCallback(refresh);
    live.widget->setLayoutCallback(refresh);
    live.widget->setRedrawCallback(refresh);
    auto node = std::make_unique<Node>();
    node->setZIndex(1);
    live.node = m_group->addChild(std::move(node));
    live.node->addChild(live.widget->releaseRoot());
  }
  m_live.push_back(std::move(live));
  return m_live.back().widget != nullptr ? &m_live.back() : nullptr;
}

void LockEditorFree::build(Node& root) {
  m_group = root.addChild(std::make_unique<Node>());
  m_group->setZIndex(9);
  // The editor builds a new scene on each open; nodes of the last scene are freed.
  m_boxes.clear();
  clear();
  m_drag = {};
  for (std::size_t i = 0; i < m_zones.size(); ++i) {
    m_zones[i] = addRect(*m_group);
    m_zoneLabels[i] = addLabel(*m_group, FontWeight::Medium);
  }
}

void LockEditorFree::layout(
    Renderer& renderer, const State& state, const lock_free::Zones& zones, float scale
) {
  m_state = state;
  const float s = std::max(0.1F, scale);
  m_scale = s;
  m_group->setVisible(state.active || !state.items.empty());

  // Zone bands with "Snap to zones"; the auth area always shows, as it always rejects drops. Both only while there is
  // something to place.
  const std::array<AuthRect, 3> bands{zones.top, zones.middle, zones.auth};
  constexpr std::array<const char*, 3> kZoneKeys{
      "lockscreen.editor.zone-top", "lockscreen.editor.zone-middle", "lockscreen.editor.zone-auth"
  };
  // A text goes anywhere: its place needs no bands.
  const auto picked = static_cast<std::size_t>(std::max(state.selected, 0));
  const bool placing = state.active && !state.items.empty()
      && !(state.selected >= 0 && picked < state.items.size() && bare(state.items[picked]));
  for (std::size_t i = 0; i < bands.size(); ++i) {
    const bool auth = i == 2;
    const bool shown = placing && (auth || state.snapZones) && !bands[i].empty();
    m_zones[i]->setVisible(shown);
    m_zoneLabels[i]->setVisible(shown);
    if (!shown) {
      continue;
    }
    place(m_zones[i], bands[i],
          RoundedRectStyle{
              .fill = kNoFill,
              .border = lock_ink::zoneEdge(),
              .radius = Style::scaledRadius(Tokens::radiusR16, s),
              .borderWidth = 1.0F * s,
              .borderDash = auth ? 0.0F : 6.0F * s,
              .borderGap = 4.0F * s,
          });
    m_zoneLabels[i]->setText(i18n::tr(kZoneKeys[i]));
    m_zoneLabels[i]->setFontSize(Tokens::typeFootnote.size * s);
    m_zoneLabels[i]->setColor(lock_ink::ink2());
    m_zoneLabels[i]->measure(renderer);
    m_zoneLabels[i]->setPosition(std::round(bands[i].x + 12.0F * s), std::round(bands[i].y + 8.0F * s));
  }

  // Layers: box glass (0), live widget (1), ring, name and handle (2).
  while (m_boxes.size() < state.items.size()) {
    Box box;
    box.bg = addRect(*m_group);
    box.ring = addRect(*m_group);
    box.name = addLabel(*m_group, FontWeight::Medium);
    box.handle = addRect(*m_group);
    box.ring->setZIndex(2);
    box.name->setZIndex(2);
    box.handle->setZIndex(2);
    m_boxes.push_back(box);
  }
  // Drop the live widgets of removed items.
  const auto glassOf = [this] {
    std::vector<LockGlass::Text> texts;
    for (const Live& live : m_live) {
      const auto item = std::ranges::find(m_state.items, live.id, &Item::id);
      if (live.glass != nullptr && item != m_state.items.end()) {
        texts.push_back({
            .clock = live.glass,
            .depth = live.depth.get(),
            .node = live.node,
            .whole = dragging() && item - m_state.items.begin() == m_drag.index,
        });
      }
    }
    return texts;
  };
  m_glass->setTexts(glassOf());
  std::erase_if(m_live, [&](Live& live) {
    const bool kept = std::ranges::any_of(state.items, [&](const Item& item) {
      return item.id == live.id && item.type == live.type;
    });
    if (!kept && live.node != nullptr) {
      live.widget->setUpdateCallback(nullptr);
      live.widget->setLayoutCallback(nullptr);
      live.widget->setRedrawCallback(nullptr);
      (void)m_group->removeChild(live.node);
    }
    return !kept;
  });
  for (std::size_t i = 0; i < m_boxes.size(); ++i) {
    Box& box = m_boxes[i];
    const bool shown = i < state.items.size();
    const bool plain = shown && bare(state.items[i]);
    box.ring->setVisible(shown && (state.active || plain));
    box.name->setVisible(shown);
    box.handle->setVisible(shown && state.active && static_cast<int>(i) == state.selected);
    box.bg->setVisible(shown && !plain);
    if (!shown) {
      box.rect = {};
      continue;
    }
    const Item& item = state.items[i];
    box.rect = item.box;
    const Hit hit{Target::Item, static_cast<int>(i)};
    const bool ring = static_cast<int>(i) == state.selected || state.hover == hit;
    if (plain) {
      box.ring->setVisible(ring);
    } else {
      place(
          box.bg, box.rect,
          RoundedRectStyle{.fill = lock_ink::glass(), .radius = Style::scaledRadius(Tokens::radiusR16, s)}
      );
    }
    if (!plain || ring) {
      place(box.ring, box.rect,
          RoundedRectStyle{
              .fill = kNoFill,
              .border = ring ? lock_ink::accentText() : lock_ink::edge(),
              .radius = Style::scaledRadius(Tokens::radiusR16, s),
              .borderWidth = (ring ? 2.0F : 0.5F) * s,
          });
    }
    if (static_cast<int>(i) == state.selected) {
      // Mock section 2: the resize handle is a white dot with an accent ring, centred on the bottom right corner.
      const float d = kHandle * s;
      place(box.handle, {box.rect.right() - d * 0.5F, box.rect.bottom() - d * 0.5F, d, d},
            RoundedRectStyle{.fill = lock_ink::ink1(), .border = lock_ink::accentText(), .radius = d * 0.5F, .borderWidth = kHandleStrokeWidth * s});
    }
    if (Live* live = liveFor(item, s); live != nullptr) {
      // The widget fits its box as on the lock (setBox), centred in it.
      live->widget->setContentScale(desktop_widgets::widgetContentScale(s));
      live->widget->setBox(box.rect.w, box.rect.h);
      if (live->glass != nullptr) {
        live->glass->setSettings(desktop_clock::settingsFrom(item.type, item.settings));
        live->glass->setPlace(state.width, state.height, {box.rect.x, box.rect.y, box.rect.w, box.rect.h});
        live->glass->setBackdropLuma(state.luma);
      }
      live->widget->update(renderer);
      live->widget->layout(renderer);
      const float iw = std::max(1.0F, live->widget->intrinsicWidth());
      const float ih = std::max(1.0F, live->widget->intrinsicHeight());
      live->node->setFrameSize(iw, ih);
      live->node->setPosition(
          std::round(box.rect.x + (box.rect.w - iw) * 0.5F), std::round(box.rect.y + (box.rect.h - ih) * 0.5F)
      );
      box.name->setVisible(false);
      continue;
    }
    box.name->setText(typeLabel(item.type));
    box.name->setFontSize(Tokens::typeFootnote.size * s);
    box.name->setColor(lock_ink::ink1());
    box.name->setMaxWidth(std::max(0.0F, box.rect.w - 16.0F * s));
    box.name->measure(renderer);
    box.name->setPosition(std::round(box.rect.x + (box.rect.w - box.name->width()) * 0.5F),
                          std::round(box.rect.y + (box.rect.h - box.name->height()) * 0.5F));
  }
  // With those built now.
  m_glass->setTexts(glassOf());
}

LockEditorFree::Hit LockEditorFree::hitTest(float x, float y) const {
  // Top-most box first: later items draw over earlier ones.
  for (int i = static_cast<int>(m_state.items.size()) - 1; i >= 0; --i) {
    const AuthRect& r = m_boxes[static_cast<std::size_t>(i)].rect;
    if ((!m_state.active && !bare(m_state.items[static_cast<std::size_t>(i)])) || !inside(r, x, y)) {
      continue;
    }
    const float s = m_scale;
    const bool corner = i == m_state.selected && x >= r.right() - (kHandle + 8.0F) * s && y >= r.bottom() - (kHandle + 8.0F) * s;
    return {corner ? Target::Resize : Target::Item, i};
  }
  return {};
}

void LockEditorFree::begin(const State& state, int index, bool resize, float x, float y) {
  if (index < 0 || index >= static_cast<int>(state.items.size())) {
    return;
  }
  m_drag.index = index;
  m_drag.resize = resize;
  m_drag.startX = x;
  m_drag.startY = y;
  m_drag.start = state.items[static_cast<std::size_t>(index)].box;
}

bool LockEditorFree::moved(float x, float y) const noexcept {
  return std::abs(x - m_drag.startX) > 2.0F || std::abs(y - m_drag.startY) > 2.0F;
}

AuthRect LockEditorFree::drag(float x, float y, float scale) const {
  AuthRect box = m_drag.start;
  const float dx = x - m_drag.startX;
  const float dy = y - m_drag.startY;
  if (m_drag.resize) {
    const float min = lock_free::kMinSize * std::max(0.1F, scale);
    box.w = std::max(min, box.w + dx);
    box.h = std::max(min, box.h + dy);
  } else {
    box.x += dx;
    box.y += dy;
  }
  return box;
}

std::optional<AuthRect> LockEditorFree::end(
    float x, float y, const State& state, const lock_free::Zones& zones, float sw, float sh, float scale
) {
  if (!dragging()) {
    return std::nullopt;
  }
  const AuthRect box = drag(x, y, scale);
  const lock_free::Zone zone = lock_free::zoneOf(m_drag.start, zones);
  m_drag = {};
  return lock_free::place(box, zones, state.snapZones, zone, true, sw, sh, scale);
}
