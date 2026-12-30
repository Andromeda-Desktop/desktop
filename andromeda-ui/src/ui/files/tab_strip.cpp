#include "ui/files/tab_strip.h"

#include "render/animation/animation_manager.h"
#include "ui/style.h"

#include <algorithm>
#include <ranges>
#include <utility>

namespace {
  // P13: the content of a tab shows from 35 % of its width.
  constexpr float kFadeFrom = 0.35F;
} // namespace

void TabStrip::begin(float scale) {
  m_scale = scale;
  std::erase_if(m_places, [](const auto& entry) {
    const Place& place = entry.second;
    return place.closing && place.leftMotion == 0 && place.rightMotion == 0;
  });
  std::erase_if(m_row, [this](std::uint64_t id) { return !m_places.contains(id); });
  m_next.clear();
  m_old.clear();
  for (auto& [id, place] : m_places) {
    if (place.tab != nullptr) {
      m_old.emplace_back(id, removeChild(std::exchange(place.tab, nullptr)));
    }
  }
  const LensMotion lens = m_lens.motion();
  while (!children().empty()) {
    (void)removeChild(children().back().get());
  }
  m_lens.attach(*this, animationManager(), false, m_scale);
  m_lens.continueFrom(lens);
}

void TabStrip::addTab(std::uint64_t id, std::unique_ptr<Flex> tab, bool current) {
  tab->setClipChildren(true);
  Place& place = m_places[id];
  place.tab = addChild(std::move(tab));
  m_changed = m_changed || place.closing;
  place.closing = false;
  m_next.push_back(id);
  if (current) {
    m_current = id;
  }
}

void TabStrip::built() {
  // A tab that came and went between two layouts was never shown.
  std::erase_if(m_places, [](const auto& entry) { return entry.second.tab == nullptr && !entry.second.placed; });
  std::erase_if(m_row, [this](std::uint64_t id) { return !m_places.contains(id); });
  std::erase_if(m_old, [this](const auto& entry) { return !m_places.contains(entry.first); });
  std::vector<std::uint64_t> row = m_next;
  // A closed tab keeps its place after the tab that was before it.
  for (std::size_t i = 0; i < m_row.size(); ++i) {
    const std::uint64_t id = m_row[i];
    if (std::ranges::contains(m_next, id)) {
      continue;
    }
    const auto before = i == 0 ? row.end() : std::ranges::find(row, m_row[i - 1]);
    row.insert(before == row.end() ? row.begin() : before + 1, id);
  }
  m_changed = m_changed || row != m_row;
  m_row = std::move(row);
  for (auto& [id, node] : m_old) {
    Place& place = m_places.at(id);
    if (place.tab != nullptr) {
      continue;
    }
    node->setParticipatesInLayout(false);
    node->setHitTestVisible(false);
    node->setExcludeSubtreeFromTabOrder(true);
    if (!place.closing) {
      place.closing = m_changed = true;
      place.fadeWidth = place.right - place.left;
    }
    place.tab = addChild(std::move(node));
  }
  m_old.clear();
}

void TabStrip::forget() {
  if (animationManager() != nullptr) {
    animationManager()->cancelForOwner(this);
  }
  m_places.clear();
  m_row.clear();
  m_next.clear();
  m_old.clear();
  m_lens.hide();
  m_changed = false;
}

std::pair<float, float> TabStrip::restOf(const Node* tab) const {
  const auto it = std::ranges::find(m_places, tab, [](const auto& entry) { return entry.second.tab; });
  return it != m_places.end() ? std::pair{it->second.restLeft, it->second.restRight} : std::pair{0.0F, 0.0F};
}

void TabStrip::setAnimationManager(AnimationManager* animations) {
  m_lens.setAnimations(animations);
  Flex::setAnimationManager(animations);
}

void TabStrip::doLayout(Renderer& renderer) {
  if (std::exchange(m_step, false) && !m_changed) {
    showPlaces(renderer);
    return;
  }
  fit(renderer, width());
  Flex::doLayout(renderer);
  place(renderer);
}

void TabStrip::doArrange(Renderer& renderer, const LayoutRect& rect) {
  m_step = false;
  fit(renderer, rect.width);
  Flex::doArrange(renderer, rect);
  place(renderer);
}

void TabStrip::fit(Renderer& renderer, float stripWidth) {
  float room = stripWidth - paddingLeft() - paddingRight() + gap();
  std::vector<std::pair<float, Node*>> tabs;
  for (const auto& child : children()) {
    if (!child->visible() || !child->participatesInLayout()) {
      continue;
    }
    const float wanted = child->measure(renderer, {}).width;
    room -= gap();
    if (std::ranges::any_of(m_places, [&](const auto& entry) { return entry.second.tab == child.get(); })) {
      tabs.emplace_back(wanted, child.get());
    } else {
      room -= wanted;
    }
  }
  std::ranges::sort(tabs, {}, &std::pair<float, Node*>::first);
  for (std::size_t i = 0; i < tabs.size(); ++i) {
    const auto [wanted, tab] = tabs[i];
    const float given = std::min(wanted, std::max(0.0F, room) / static_cast<float>(tabs.size() - i));
    // Flex cuts by shrink * width: this makes it cut each tab to what it is given.
    tab->setFlexShrink(wanted > 0.0F ? (wanted - given) / wanted : 0.0F);
    room -= given;
  }
}

void TabStrip::place(Renderer& renderer) {
  if (m_row.empty() || width() <= 0.0F) {
    return;
  }
  const bool first = std::ranges::none_of(m_places, [](const auto& entry) { return entry.second.placed; });
  const bool sameStrip = std::exchange(m_placedWidth, width()) == width();
  bool moves = std::exchange(m_changed, false) && !first && animationManager() != nullptr;
  bool resized = !first && !sameStrip;
  for (auto& [id, place] : m_places) {
    if (place.closing || place.tab == nullptr) {
      continue;
    }
    m_top = place.tab->y();
    m_tabHeight = place.tab->height();
    const float left = place.tab->x();
    const float right = left + place.tab->width();
    resized = resized || (place.placed && (left != place.restLeft || right != place.restRight));
    place.restLeft = left;
    place.restRight = right;
  }
  // A tab whose name comes while the tabs still travel only changes where they go.
  moves = moves || (resized && sameStrip && std::ranges::any_of(m_places, [](const auto& entry) {
            return entry.second.leftMotion != 0 || entry.second.rightMotion != 0;
          }));
  resized = resized && !moves;

  for (std::size_t i = 0; i < m_row.size(); ++i) {
    Place& place = m_places.at(m_row[i]);
    if (place.closing) {
      if (moves) {
        place.restLeft = place.restRight = seam(i, true);
        travel(m_row[i], place);
      } else if (resized) {
        drop(place);
      }
      continue;
    }
    if (moves && !place.placed) {
      place.left = place.right = seam(i, false);
      place.fadeWidth = place.restRight - place.restLeft;
    }
    if (moves) {
      travel(m_row[i], place);
    } else if (resized || !place.placed) {
      rest(place);
    }
    place.placed = true;
  }
  showPlaces(renderer);

  if (const auto it = m_places.find(m_current); it != m_places.end() && !it->second.closing) {
    m_lens.moveTo(it->second.restLeft, it->second.restRight, m_top, m_tabHeight,
                  Style::scaledRadius(Tokens::radiusR8, m_scale), !first && !resized);
  }
}

float TabStrip::seam(std::size_t index, bool atRest) const {
  const Place& self = m_places.at(m_row[index]);
  const auto live = [&](std::size_t i) -> const Place* {
    const Place& place = m_places.at(m_row[i]);
    return place.placed && !place.closing ? &place : nullptr;
  };
  const Place* beside = nullptr;
  for (std::size_t i = index; i > 0 && beside == nullptr; --i) {
    beside = live(i - 1);
  }
  for (std::size_t i = index + 1; i < m_row.size() && beside == nullptr; ++i) {
    beside = live(i);
  }
  if (beside == nullptr) {
    return self.placed ? self.left : self.restLeft;
  }
  const float low = atRest ? beside->restLeft : beside->left;
  const float high = atRest ? beside->restRight : beside->right;
  const bool after = self.placed ? self.left + self.right > beside->left + beside->right
                                 : self.restLeft > beside->restLeft;
  return std::clamp(after ? high + gap() : low - gap(), std::min(paddingLeft(), paddingRight()),
                    std::max(0.0F, width() - std::min(paddingLeft(), paddingRight())));
}

void TabStrip::travel(std::uint64_t id, Place& place) {
  const auto edge = [&](std::uint32_t Place::* motion, float Place::* at, float to) {
    if (place.*motion == 0 && place.*at == to) {
      return;
    }
    place.*motion = animationManager()->drive(
        place.*motion, place.*at, to, Style::spring(Tokens::springMove),
        [this, id, at](float value) {
          m_places.at(id).*at = value;
          m_step = true;
          markLocalLayoutDirty();
        },
        [this, id, motion] {
          Place& done = m_places.at(id);
          done.*motion = 0;
          if (done.leftMotion == 0 && done.rightMotion == 0) {
            rest(done);
          }
        },
        this, 0.0F, Unit::Px, true
    );
    if (place.*motion == 0) {
      place.*at = to;
    }
  };
  edge(&Place::leftMotion, &Place::left, place.restLeft);
  edge(&Place::rightMotion, &Place::right, place.restRight);
}

void TabStrip::rest(Place& place) {
  for (std::uint32_t* motion : {&place.leftMotion, &place.rightMotion}) {
    if (*motion != 0) {
      animationManager()->cancel(std::exchange(*motion, 0));
    }
  }
  place.left = place.restLeft;
  place.right = place.restRight;
  if (!place.closing && std::exchange(place.fadeWidth, 0.0F) > 0.0F) {
    place.tab->setOpacity(1.0F);
  }
  m_step = true;
  markLocalLayoutDirty();
}

void TabStrip::drop(Place& place) {
  place.restLeft = place.restRight = place.left;
  rest(place);
}

void TabStrip::showPlaces(Renderer& renderer) {
  for (auto& [id, place] : m_places) {
    if (place.tab == nullptr || !(place.placed || place.closing)) {
      continue;
    }
    const float shown = std::max(0.0F, place.right - place.left);
    if (place.tab->x() != place.left || place.tab->width() != shown) {
      place.tab->arrange(renderer, LayoutRect{.x = place.left, .y = m_top, .width = shown, .height = m_tabHeight});
    }
    if (place.closing || place.fadeWidth > 0.0F) {
      const float grown = place.fadeWidth > 0.0F ? shown / place.fadeWidth : 0.0F;
      place.tab->setOpacity(std::clamp((grown - kFadeFrom) / (1.0F - kFadeFrom), 0.0F, 1.0F));
    }
  }
}
