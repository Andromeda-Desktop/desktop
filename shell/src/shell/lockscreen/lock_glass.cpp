#include "shell/lockscreen/lock_glass.h"

#include "core/files/wallpaper_library.h"
#include "render/scene/node.h"
#include "shell/auth/auth_column.h"
#include "shell/desktop/glass_clock_widget.h"
#include "wallpaper/wallpaper_depth.h"

#include <algorithm>
#include <utility>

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
  m_glass.depthChanged();
}

void LockGlass::setPlaced(std::vector<Placed> placed) {
  if (placed == m_placed) {
    return;
  }
  m_placed = std::move(placed);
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

void LockGlass::sync(
    WaylandConnection& connection, WaylandSurface& surface, Renderer& renderer, AuthColumn& column,
    const ClockBackdrop& backdrop, bool clockWhole
) {
  if (std::exchange(m_clockWhole, clockWhole) != clockWhole) {
    m_glass.depthChanged();
  }
  const auto behind = [](const Text& text) { return text.clock->settings().behind; };
  // Hidden with the layer that holds it.
  const auto hidden = [](const Placed& placed) {
    return placed.node != nullptr && placed.node->parent() != nullptr && !placed.node->parent()->visible();
  };
  std::vector<GlassGroup::Part> parts;
  parts.reserve(m_texts.size());
  std::vector<GlassGroup::Card> cards;
  // What a card may lie over: the clock and every widget before it.
  std::vector<AuthRect> under;
  if (!m_placed.empty()) {
    under.push_back(column.clockArea(renderer));
  }
  for (const Placed& placed : m_placed) {
    if (placed.node == nullptr || hidden(placed)) {
      continue;
    }
    float x = 0.0F;
    float y = 0.0F;
    Node::absolutePosition(placed.node, x, y);
    AuthRect box{x, y, placed.node->width(), placed.node->height()};
    const Text& text = placed.text;
    if (text.clock == nullptr) {
      if (placed.widget != nullptr && placed.widget->hasVisibleBackground()) {
        const DesktopWidget::BackgroundRect card = placed.widget->backgroundRect();
        box = {x + card.x, y + card.y, card.width, card.height};
        cards.push_back({.box = box, .radius = placed.widget->backgroundRadius(), .parts = parts.size() + 1});
        placed.widget->setCovers(std::ranges::any_of(under, [&](const AuthRect& each) { return each.meets(box); }));
      }
      under.push_back(box);
      continue;
    }
    under.push_back(box);
    if (column.meetsAccount(text.clock->clockGlassMask(renderer))) {
      text.clock->setClockGlassDrawn(false);
      continue;
    }
    parts.push_back({.clock = text.clock, .front = text.depth, .behind = behind(text)});
  }
  m_shaper.setClock(column, parts.empty());
  m_group.set({.clock = &m_shaper, .front = &m_depth, .behind = !clockWhole}, std::move(parts));
  if (m_group.setCards(std::move(cards))) {
    m_glass.coverChanged();
  }
  m_glass.sync(connection, surface, renderer, m_group, backdrop);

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
}
