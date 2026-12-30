#include "input/event_time.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <limits>

namespace andromeda {

  namespace {
    // A reader that has not asked for this long gets the whole window next time.
    constexpr uint64_t kForgetNs = 60'000'000'000;
    constexpr uint64_t kNsPerMs = 1'000'000;

    // `surface` in the content box of `root`'s window; empty when it is hidden or belongs to a popup.
    wlr_box contentBoxOf(wlr_surface* surface, const wlr_surface* root, const wlr_box& content) {
      if (!surface->mapped || wlr_surface_get_root_surface(surface) != root) {
        return {};
      }
      wlr_box box{
          .x = -content.x, .y = -content.y, .width = surface->current.width, .height = surface->current.height
      };
      for (wlr_subsurface* sub = wlr_subsurface_try_from_wlr_surface(surface); sub != nullptr;
           sub = wlr_subsurface_try_from_wlr_surface(sub->parent)) {
        box.x += sub->current.x;
        box.y += sub->current.y;
      }
      return box;
    }

    agent::Rect rectOf(const wlr_box& box) {
      return {.x = box.x, .y = box.y, .width = box.width, .height = box.height};
    }
  } // namespace

  View::ChangeReport View::observeChanges(uint64_t since) {
    const uint64_t now = monotonicNsec();
    if (m_observed == nullptr) {
      m_observed = std::make_unique<ObservedChanges>(
          ObservedChanges{.map = agent::ChangeMap(m_observedRev), .askedNs = now, .changedNs = now}
      );
    }
    m_observed->askedNs = now;
    noteChanges(nullptr);
    const wlr_box content = committedContentBox();
    return {
        .changes = m_observed->map.since(since),
        .width = std::max(content.width, 0),
        .height = std::max(content.height, 0),
        .quietMs = static_cast<uint32_t>(
            std::min<uint64_t>((now - std::min(now, m_observed->changedNs)) / kNsPerMs, std::numeric_limits<uint32_t>::max())
        ),
    };
  }

  void View::noteSurfaceBoxes() {
    const wlr_box content = committedContentBox();
    m_observed->map.resize(content.width, content.height);
    for (const auto& watch : m_viewSurfaceWatches) {
      const wlr_box box = contentBoxOf(watch->surface, rootSurface(), content);
      if (!wlr_box_equal(&box, &watch->noted)) {
        m_observed->map.mark(rectOf(watch->noted));
        m_observed->map.mark(rectOf(box));
        watch->noted = box;
      }
    }
  }

  void View::noteChanges(wlr_surface* committed) {
    if (m_observed == nullptr) {
      return;
    }
    const uint64_t now = monotonicNsec();
    if (now - std::min(now, m_observed->askedNs) > kForgetNs) {
      m_observedRev = m_observed->map.rev();
      m_observed.reset();
      return;
    }
    const uint64_t before = m_observed->map.rev();
    if (rootSurface() != nullptr) {
      noteSurfaceBoxes();
    }
    if (committed != nullptr && committed->mapped) {
      const wlr_box at = contentBoxOf(committed, rootSurface(), committedContentBox());
      pixman_region32_t damage;
      pixman_region32_init(&damage);
      wlr_surface_get_effective_damage(committed, &damage);
      int count = 0;
      const pixman_box32_t* boxes = pixman_region32_rectangles(&damage, &count);
      for (int i = 0; i < count; ++i) {
        // Effective damage can reach past the surface.
        const int left = std::max(boxes[i].x1, 0);
        const int top = std::max(boxes[i].y1, 0);
        m_observed->map.mark({
            .x = at.x + left,
            .y = at.y + top,
            .width = std::min(boxes[i].x2, at.width) - left,
            .height = std::min(boxes[i].y2, at.height) - top,
        });
      }
      pixman_region32_fini(&damage);
    }
    if (m_observed->map.rev() != before) {
      m_observed->changedNs = now;
    }
  }

} // namespace andromeda
