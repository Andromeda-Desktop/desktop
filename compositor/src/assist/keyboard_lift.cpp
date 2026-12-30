#include "assist/keyboard_lift.h"

#include "core/animation_loop.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "policy/cursor_part.h"
#include "policy/overview_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/text_input_part.h"
#include "view/view.h"
#include "wlr.h"

namespace andromeda {

  KeyboardLift::KeyboardLift(const PolicyContext& context) : m_context(context) {}

  KeyboardLift::~KeyboardLift() {
    if (m_watching) {
      m_context.model.animation.remove(*this);
    }
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void KeyboardLift::set(wlr_surface* surface, const wlr_box& area) {
    if (surface != m_surface) {
      rearrange(m_surface);
      name(surface);
      rearrange(m_surface);
    } else if (m_room) {
      rearrange(m_surface);
    }
    m_case = area;
    m_moved = true;
    update();
  }

  void KeyboardLift::setRoom(bool around) {
    if (m_room == around) {
      return;
    }
    m_room = around;
    m_moved = true;
    rearrange(m_surface);
  }

  std::optional<wlr_box> KeyboardLift::settle(const Output& output) {
    if (!m_room || m_surface == nullptr || !m_surface->mapped || this->output() != &output) {
      return std::nullopt;
    }
    if (m_moved) {
      const wlr_box screen = output.layoutBox();
      m_rests = caseInLayout();
      if (m_rests) {
        m_rests->x -= screen.x;
        m_rests->y -= screen.y;
        m_moved = false;
      }
    }
    return m_rests;
  }

  void KeyboardLift::name(wlr_surface* surface) {
    m_unmap.disconnect();
    m_destroy.disconnect();
    m_surface = surface;
    m_rests.reset();
    if (surface == nullptr) {
      return;
    }
    const auto forget = [this](void*) {
      name(nullptr);
      update();
    };
    m_unmap.connect(&surface->events.unmap, forget);
    m_destroy.connect(&surface->events.destroy, forget);
  }

  void KeyboardLift::rearrange(wlr_surface* surface) {
    const LayerSurface* layer = surface != nullptr ? LayerSurface::fromSurface(surface) : nullptr;
    if (Output* output = layer != nullptr ? layer->output() : nullptr) {
      output->markDirty(Dirty::LayerArrange);
      output->requestFrame();
    }
  }

  Output* KeyboardLift::output() const {
    const LayerSurface* layer = m_surface != nullptr ? LayerSurface::fromSurface(m_surface) : nullptr;
    return layer != nullptr ? layer->output() : nullptr;
  }

  bool KeyboardLift::covered(View& window) const {
    if (!m_room || !m_rests || window.currentOutput() != output() || !window.fillsPlace()) {
      return false;
    }
    const wlr_box screen = output()->layoutBox();
    const wlr_box rests{
        .x = screen.x + m_rests->x, .y = screen.y + m_rests->y, .width = m_rests->width, .height = m_rests->height
    };
    const wlr_box place = window.targetBox();
    wlr_box shared{};
    return wlr_box_intersection(&shared, &rests, &place);
  }

  bool KeyboardLift::tickAnimations(double /*nowMsec*/) {
    update();
    return false;
  }

  std::optional<wlr_box> KeyboardLift::caseInLayout() const {
    if (m_surface == nullptr || !m_surface->mapped) {
      return std::nullopt;
    }
    const LayerSurface* layer = LayerSurface::fromSurface(m_surface);
    if (layer == nullptr || layer->scene() == nullptr) {
      return std::nullopt;
    }
    int x = 0;
    int y = 0;
    wlr_scene_node_coords(&layer->scene()->tree->node, &x, &y);
    return wlr_box{.x = x + m_case.x, .y = y + m_case.y, .width = m_case.width, .height = m_case.height};
  }

  View* KeyboardLift::focusedWindow() const {
    wlr_surface* surface = m_context.above.seat->wlr()->keyboard_state.focused_surface;
    View* view = surface != nullptr ? View::fromSurface(surface) : nullptr;
    return view != nullptr ? view->placementRoot() : nullptr;
  }

  void KeyboardLift::update() {
    if (m_surface == nullptr && !m_lifted) {
      return;
    }
    // Named again, it is on its way to where it rests: the windows move once it is there.
    if (m_room && m_moved && m_surface != nullptr) {
      watch();
      return;
    }
    std::optional<wlr_box> area = caseInLayout();
    if (const Output* screen = m_room && m_rests ? output() : nullptr; area && screen != nullptr) {
      area->x = screen->layoutBox().x + m_rests->x;
      area->y = screen->layoutBox().y + m_rests->y;
    }
    const OverviewPart* overview = m_context.above.overview.get();
    View* target = area && (overview == nullptr || !overview->active()) ? focusedWindow() : nullptr;
    if (target != nullptr && !target->liftable(covered(*target))) {
      target = nullptr;
    }
    if (View* old = m_lifted.get(); old != nullptr && old != target) {
      old->setLift(0);
    }
    if (target == nullptr) {
      m_rule.reset();
    } else {
      if (m_lifted.get() != target) {
        m_lifted = target;
        m_reported = target->lift();
      }
      // A resize keeps the lift it started with: the pointer holds the window as it is shown.
      if (!m_context.above.cursor->isResizingView(target)) {
        follow(*target, *area);
      }
    }
    report();
    arm();
    watch();
  }

  void KeyboardLift::follow(View& target, const wlr_box& area) {
    const TextInputPart* relay = m_context.above.inputMethodRelay.get();
    std::optional<wlr_box> caret = relay != nullptr ? relay->caretInLayout() : std::nullopt;
    if (caret) {
      // The rule reads where the cursor would be with the window in its place.
      caret->y += target.lift();
    }
    const Output* output = target.currentOutput();
    const wlr_box screen = output == nullptr ? wlr_box{}
        : target.layoutFullscreen()          ? output->layoutBox()
                                             : output->floatingArea();
    target.setLift(m_rule.lift(&target, caret, area, monotonicNowMsec(), screen));
  }

  void KeyboardLift::report() {
    const View* view = m_lifted.get();
    if (view == nullptr || !view->liftSettled()) {
      return;
    }
    const int lift = view->lift();
    if (lift != m_reported) {
      m_reported = lift;
      if (TextInputPart* relay = m_context.above.inputMethodRelay.get()) {
        relay->caretMoved();
      }
    }
    if (lift == 0) {
      m_lifted = nullptr;
    }
  }

  int KeyboardLift::onTimer(void* data) {
    static_cast<KeyboardLift*>(data)->update();
    return 0;
  }

  void KeyboardLift::arm() {
    const std::optional<std::uint64_t> wake = m_rule.wake();
    if (!wake) {
      // A timer that is still set finds nothing due.
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onTimer, this);
      if (m_timer == nullptr) {
        return;
      }
    }
    const std::uint64_t now = monotonicNowMsec();
    // A delay of zero disarms the source.
    wl_event_source_timer_update(m_timer, static_cast<int>(*wake > now ? *wake - now : 1));
  }

  void KeyboardLift::watch() {
    const bool wanted = m_surface != nullptr || static_cast<bool>(m_lifted);
    if (wanted == m_watching) {
      return;
    }
    m_watching = wanted;
    if (wanted) {
      m_context.model.animation.add(*this);
    } else {
      m_context.model.animation.remove(*this);
    }
  }

} // namespace andromeda
