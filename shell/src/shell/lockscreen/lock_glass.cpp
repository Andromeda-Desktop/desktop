#include "shell/lockscreen/lock_glass.h"

#include "core/files/wallpaper_library.h"
#include "render/scene/node.h"
#include "shell/auth/auth_column.h"
#include "shell/desktop/cards/widget_card.h"
#include "shell/desktop/glass_clock_widget.h"
#include "wallpaper/wallpaper_depth.h"

#include <algorithm>
#include <utility>

namespace {

  // Hidden with the layer that holds it.
  bool hidden(const LockGlass::Placed& placed) {
    return placed.node != nullptr && placed.node->parent() != nullptr && !placed.node->parent()->visible();
  }

} // namespace

LockGlass::LockGlass() : m_depth(WallpaperDepth::defaultCacheDir()) {}

void LockGlass::depthReady() {
  m_glass.depthChanged();
  if (m_ready) {
    m_ready();
  }
}

void LockGlass::setOnReady(std::function<void()> ready) {
  m_ready = std::move(ready);
  m_depth.setOnReady([this] { depthReady(); });
  m_shaper.setOnReady(m_ready);
}

void LockGlass::setFileWatcher(FileWatcher* files) {
  m_files = files;
  m_depth.setFileWatcher(files);
}

std::unique_ptr<ClockDepth> LockGlass::makeDepth() {
  auto depth = std::make_unique<ClockDepth>(WallpaperDepth::defaultCacheDir());
  depth->setFileWatcher(m_files);
  depth->setOnReady([this] { depthReady(); });
  return depth;
}

void LockGlass::forget() {
  m_depth.forget();
  for (const Text& text : m_texts) {
    text.depth->forget();
  }
  for (const Placed& placed : m_placed) {
    if (placed.depth != nullptr) {
      placed.depth->forget();
    }
  }
  m_glass.depthChanged();
}

void LockGlass::setPlaced(std::vector<Placed> placed) {
  if (placed == m_placed) {
    return;
  }
  m_placed = std::move(placed);
  // The next sync() finds them again.
  m_cards.clear();
  std::vector<Text> texts;
  for (const Placed& each : m_placed) {
    if (each.text.clock != nullptr) {
      texts.push_back(each.text);
    }
  }
  if (texts == m_texts) {
    return;
  }
  m_texts = std::move(texts);
  for (const Text& text : m_texts) {
    text.clock->setInkWhole(m_blurred);
  }
  m_glass.depthChanged();
}

void LockGlass::groundCards(Renderer& renderer, const AuthColumn& column, const Ground& ground) {
  m_cards.clear();
  if (m_placed.empty()) {
    return;
  }
  std::vector<AuthRect> under{column.clockInkArea(renderer)};
  for (const Placed& placed : m_placed) {
    if (placed.node == nullptr || placed.widget == nullptr || hidden(placed)) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(placed.node, x, y);
    const auto onSurface = [&](const DesktopWidget::BackgroundRect& part) {
      return AuthRect{x + part.x, y + part.y, part.width, part.height};
    };
    if (placed.text.clock == nullptr && placed.widget->hasVisibleBackground()) {
      const DesktopWidget::BackgroundRect part = placed.widget->backgroundRect();
      const AuthRect box = onSurface(part);
      const bool covers = std::ranges::any_of(under, [&](const AuthRect& each) { return each.meets(box); });
      // A background in a colour of the user's own stays as it is.
      const bool glass = ground.glass && !covers && placed.widget->themedGlassTint().has_value();
      placed.widget->setCovers(covers);
      placed.widget->setGlassDrawn(glass);
      if (glass) {
        m_cards.push_back(
            {.node = placed.node,
             .part = {part.x, part.y, part.width, part.height},
             .radius = placed.widget->backgroundRadius()}
        );
      }
      if (auto* card = dynamic_cast<desktop_cards::WidgetCard*>(placed.widget); card != nullptr) {
        card->setBackdrop(renderer, ground.luma, ground.width, ground.height, {box.x, box.y, box.w, box.h});
      }
      under.push_back(box);
      continue;
    }
    for (const DesktopWidget::BackgroundRect& part :
         placed.text.clock != nullptr ? placed.text.clock->inkRects() : placed.widget->drawnRects()) {
      under.push_back(onSurface(part));
    }
  }
}

void LockGlass::sync(
    WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, AuthColumn& column,
    const ClockBackdrop& backdrop, const Ground& ground, bool clockWhole
) {
  if (std::exchange(m_clockWhole, clockWhole) != clockWhole) {
    m_glass.depthChanged();
  }
  const auto behind = [](const Text& text) { return text.clock->settings().behind; };
  std::vector<GlassGroup::Part> parts;
  parts.reserve(m_texts.size());
  std::vector<GlassGroup::Card> cards;
  for (const Placed& placed : m_placed) {
    if (placed.node == nullptr || hidden(placed)) {
      continue;
    }
    const Text& text = placed.text;
    if (text.clock == nullptr) {
      if (placed.widget != nullptr && placed.widget->hasVisibleBackground()) {
        float x = 0.0F;
        float y = 0.0F;
        Node::absolutePosition(placed.node, x, y);
        const DesktopWidget::BackgroundRect card = placed.widget->backgroundRect();
        cards.push_back(
            {.box = {x + card.x, y + card.y, card.width, card.height},
             .radius = placed.widget->backgroundRadius(),
             .parts = parts.size() + 1}
        );
      }
      continue;
    }
    if (column.meetsAccount(text.clock->clockGlassMask(renderer))) {
      text.clock->setClockGlassDrawn(false);
      continue;
    }
    parts.push_back({.clock = text.clock, .front = text.depth, .behind = behind(text)});
  }
  for (const AuthRect& mark : m_marks) {
    cards.push_back({.box = mark, .radius = mark.h * 0.5F, .parts = parts.size() + 1});
  }
  m_shaper.setClock(column, parts.empty());
  m_group.set({.clock = &m_shaper, .front = &m_depth, .behind = !clockWhole}, std::move(parts));
  if (m_group.setCards(std::move(cards))) {
    m_glass.coverChanged(m_coverRest.active());
    m_coverRest.start(moving_glass::kRest, [this] {
      m_glass.coverChanged(false);
      if (m_ready) {
        m_ready();
      }
    });
  }
  m_glass.sync(connection, surface, renderer, m_group, backdrop);
  // Now it is known which digits the compositor draws.
  groundCards(renderer, column, ground);

  // Ink is cut here, and not for every frame of a picture that moves.
  const bool still = !backdrop.wallpaper.empty() && !wallpaper_library::isArt(backdrop.wallpaper);
  m_inkWaits = false;
  const auto frontOf = [&](ClockDepth& depth, const GlassCoverage& ink, bool cut) {
    if (!still || !cut || ink.alpha.empty()) {
      return std::optional(std::vector<std::uint8_t>{});
    }
    return depth.front(backdrop, ink);
  };
  const GlassCoverage digits = column.clockInkMask(renderer);
  if (auto front = frontOf(m_depth, digits, !clockWhole)) {
    column.setClockInkFront(renderer, digits, std::move(*front));
  } else {
    m_inkWaits = true;
  }
  for (const Text& text : m_texts) {
    if (auto front = frontOf(*text.depth, text.clock->inkMask(), behind(text))) {
      text.clock->setInkFront(renderer, std::move(*front));
    }
  }
  for (const Placed& placed : m_placed) {
    if (placed.depth != nullptr) {
      placed.depth->setWhole(m_blurred, {});
      placed.depth->sync(renderer, still ? backdrop : ClockBackdrop{}, placed.widget->pictures());
    }
  }
  fade(surface, column);
}

void LockGlass::setLive(ClockGlassSync::LiveFront live) {
  m_glass.setLive([this, live = std::move(live)](
                      const GlassCoverage& mask, int across, int down, std::vector<std::uint8_t>& out
                  ) {
    if (!live(mask, across, down, out)) {
      return false;
    }
    m_group.keepWhole(across, down, out);
    return true;
  });
}

void LockGlass::fade(WaylandSurface& surface, const AuthColumn& column) {
  m_glass.fade(surface, column);
  for (const Text& text : m_texts) {
    if (text.node != nullptr) {
      text.node->setOpacity(column.clockGlassOpacity());
    }
  }
}

void LockGlass::setWhole(WaylandConnection& connection, WaylandSurface& surface, AuthColumn& column, bool whole) {
  m_glass.setWhole(connection, surface, whole);
  if (std::exchange(m_blurred, whole) == whole) {
    return;
  }
  column.setClockInkWhole(whole);
  for (const Text& text : m_texts) {
    text.clock->setInkWhole(whole);
  }
  for (const Placed& placed : m_placed) {
    if (placed.depth != nullptr) {
      placed.depth->setWhole(whole, placed.widget->pictures());
    }
  }
}
