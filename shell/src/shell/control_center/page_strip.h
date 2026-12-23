#pragma once

#include "design_tokens.h"
#include "render/animation/animation_manager.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

// Pages side by side on one strip that slides on spring.page (rulebook P12). Showing another page mid-slide moves the
// target, never the strip: the position and its speed carry on. Empty at rest.
template <typename Page> class PageStrip {
public:
  struct Entry {
    Page page;
    int slot;
  };

  // Heads for `to`, from `from` when the strip is at rest. A page still on the strip is slid back to; a new one takes the
  // next free place after (step 1) or before (step -1) the page shown now.
  void go(const Page& from, const Page& to, int step) {
    if (m_entries.empty()) {
      m_entries.push_back({from, 0});
      m_target = 0;
      m_position = 0.0F;
    }
    if (const auto it = std::ranges::find(m_entries, to, &Entry::page); it != m_entries.end()) {
      m_target = it->slot;
      return;
    }
    do {
      m_target += step;
    } while (std::ranges::contains(m_entries, m_target, &Entry::slot));
    m_entries.push_back({to, m_target});
  }

  // `place` runs on every step (read offset() there), `done` once the target is in place and the strip empty.
  void run(AnimationManager& animations, float travelPx, std::function<void()> place, std::function<void()> done, const void* owner) {
    Threshold unit = Threshold::px(travelPx);
    unit.clamp01 = false;
    m_animation = animations.drive(
        m_animation, m_position, static_cast<float>(m_target), Style::spring(Tokens::springPage),
        [this, place = std::move(place)](float position) {
          m_position = position;
          place();
        },
        [this, done = std::move(done)] {
          m_animation = 0;
          m_entries.clear();
          done();
        },
        owner, 0.0F, unit
    );
  }

  void stop(AnimationManager* animations) {
    if (animations != nullptr) {
      animations->cancel(m_animation);
    }
    m_animation = 0;
    m_entries.clear();
  }

  // Forgets the pages out of view that the strip will not pass on its way; `drop` runs for each.
  template <typename Drop> void prune(Drop drop) {
    const auto target = static_cast<float>(m_target);
    std::erase_if(m_entries, [&](const Entry& entry) {
      const auto slot = static_cast<float>(entry.slot);
      const bool ahead = slot >= std::min(m_position, target) && slot <= std::max(m_position, target);
      const bool gone = !ahead && std::abs(offset(entry)) >= 1.0F;
      if (gone) {
        drop(entry.page);
      }
      return gone;
    });
  }

  [[nodiscard]] bool running() const noexcept { return !m_entries.empty(); }
  [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return m_entries; }
  // How far the page is from its place, in pages; below 0 it is before the viewport.
  [[nodiscard]] float offset(const Entry& entry) const noexcept { return static_cast<float>(entry.slot) - m_position; }

private:
  std::vector<Entry> m_entries;
  int m_target = 0;
  float m_position = 0.0F;
  AnimationManager::Id m_animation = 0;
};
