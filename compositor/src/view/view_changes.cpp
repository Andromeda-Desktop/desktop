#include "core/event_time.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/model_ports.h"
#include "view/windows.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    // A reader that has not asked for this long gets the whole window next time.
    constexpr uint64_t kForgetNs = 600'000'000'000;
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
      m_observed = std::make_unique<ObservedChanges>(ObservedChanges{
          .map = agent::ChangeMap(m_observedRev), .popups = {}, .dialogs = {}, .askedNs = now, .changedNs = now
      });
    }
    m_observed->askedNs = now;
    noteChanges(nullptr);
    noteDialogs();
    const wlr_box content = committedContentBox();
    std::vector<ChangeReport::Popup> popups;
    popups.reserve(m_observed->popups.size());
    for (const ObservedPopup& popup : m_observed->popups) {
      popups.push_back({.box = popup.box, .changed = popup.rev > since || since > m_observed->map.rev()});
    }
    return {
        .changes = m_observed->map.since(since),
        .popups = std::move(popups),
        .width = std::max(content.width, 0),
        .height = std::max(content.height, 0),
        .quietMs = static_cast<uint32_t>(
            std::min<uint64_t>((now - std::min(now, m_observed->changedNs)) / kNsPerMs, std::numeric_limits<uint32_t>::max())
        ),
    };
  }

  bool View::placesHoldSince(uint64_t rev) {
    noteChanges(nullptr);
    if (m_observed == nullptr) {
      return false;
    }
    noteDialogs();
    return rev <= m_observed->map.rev() && rev >= std::max(m_observed->map.sizedRev(), m_observed->placedRev);
  }

  void View::noteUserAction() {
    if (m_observed != nullptr) {
      m_observed->placedRev = m_observed->map.touch();
    }
  }

  void View::noteDialogs() {
    std::vector<const View*> dialogs;
    for (const auto& view : m_model.windows.all()) {
      if (view->mapped() && view->shellParent() == this) {
        dialogs.push_back(view.get());
      }
    }
    if (dialogs != m_observed->dialogs) {
      m_observed->dialogs = std::move(dialogs);
      m_observed->placedRev = m_observed->map.touch();
    }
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

  void View::notePopups(const wlr_surface* drawn) {
    struct Found {
      const wlr_surface* surface;
      wlr_box box;
    };
    std::vector<Found> found;
    const auto collect = [&found](auto& self, wlr_xdg_surface* parent, double x, double y) -> void {
      wlr_xdg_popup* popup = nullptr;
      wl_list_for_each(popup, &parent->popups, link) {
        if (!popup->base->surface->mapped) {
          continue;
        }
        double dx = 0.0;
        double dy = 0.0;
        wlr_xdg_popup_get_position(popup, &dx, &dy);
        const wlr_box& geometry = popup->base->geometry;
        found.push_back({
            .surface = popup->base->surface,
            .box = {
                .x = static_cast<int>(x + dx) + geometry.x,
                .y = static_cast<int>(y + dy) + geometry.y,
                .width = geometry.width,
                .height = geometry.height,
            },
        });
        self(self, popup->base, x + dx, y + dy);
      }
    };
    if (m_toplevel != nullptr) {
      const wlr_box content = committedContentBox();
      collect(collect, m_toplevel->base, -content.x, -content.y);
    }

    std::vector<ObservedPopup>& known = m_observed->popups;
    std::erase_if(known, [&](const ObservedPopup& popup) {
      if (std::ranges::contains(found, popup.surface, &Found::surface)) {
        return false;
      }
      // What it covered shows now, and may have changed unseen.
      m_observed->placedRev = m_observed->map.touch();
      m_observed->map.mark(rectOf(popup.box));
      return true;
    });
    for (const Found& popup : found) {
      auto entry = std::ranges::find(known, popup.surface, &ObservedPopup::surface);
      if (entry == known.end()) {
        entry = known.insert(known.end(), {.surface = popup.surface});
      }
      const bool moved = !wlr_box_equal(&entry->box, &popup.box);
      if (entry->rev != 0 && moved) {
        m_observed->map.mark(rectOf(entry->box));
      }
      if (entry->rev == 0 || popup.surface == drawn || moved) {
        const bool placed = entry->rev == 0 || moved;
        entry->box = popup.box;
        entry->rev = m_observed->map.touch();
        if (placed) {
          m_observed->placedRev = entry->rev;
        }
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
      const bool drew = committed != nullptr && committed->mapped && pixman_region32_not_empty(&committed->buffer_damage);
      notePopups(drew ? wlr_surface_get_root_surface(committed) : nullptr);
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
      m_model.ports.events->observedWindowChanged(*this);
    }
  }

} // namespace andromeda
