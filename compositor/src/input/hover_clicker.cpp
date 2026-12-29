#include "input/hover_clicker.h"

#include "chrome/hover_ring.h"
#include "core/animation_loop.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/assist_pointer.h"
#include "model/model_context.h"
#include "output/screens.h"
#include "policy/cursor_part.h"
#include "policy/desktop_shell_part.h"
#include "policy/input_capture_part.h"
#include "policy/large_text_part.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/scene_layers.h"
#include "server/focus.h"
#include "settings/appearance_settings.h"
#include "wlr.h"

#include <algorithm>

namespace andromeda {

  HoverClicker::HoverClicker(const PolicyContext& context) : m_context(context) {
    // What already holds the pointer when the feature is turned on.
    pointerWarped();
    (void)m_hover.setLocked(context.model.session.locked());
    (void)m_hover.hold(HoverHold::PointerLock, context.above.cursor->pointerLocked(), monotonicNowMsec());
    const InputCapturePart* capture = context.above.inputCapture.get();
    (void)m_hover.hold(
        HoverHold::Capture, capture != nullptr && (capture->capabilities() & 2U) != 0, monotonicNowMsec()
    );
    const LargeTextPart* largeText = context.above.largeText.get();
    (void)m_hover.hold(HoverHold::LargeText, largeText != nullptr && largeText->holding(), monotonicNowMsec());
  }

  HoverClicker::~HoverClicker() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void HoverClicker::configure(int delayMs) { run(m_hover.configure(true, delayMs)); }

  void HoverClicker::stop() { run(m_hover.configure(false, 0)); }

  void HoverClicker::pointerMoved() {
    if (m_hover.paused()) {
      m_hover.setOnPanel(onPanel());
    }
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    m_hover.moved(cursor->x, cursor->y, monotonicNowMsec());
    schedule();
  }

  void HoverClicker::pointerWarped() {
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    m_hover.warped(cursor->x, cursor->y);
    schedule();
  }

  void HoverClicker::button(const void* source, uint32_t code, bool pressed) {
    if (m_sending) {
      return;
    }
    if (pressed) {
      m_buttons.emplace(source, code);
    } else {
      m_buttons.erase({source, code});
    }
    hold(HoverHold::Button, !m_buttons.empty());
  }

  void HoverClicker::touch(int32_t id, bool down) {
    if (down) {
      m_touches.insert(id);
    } else {
      m_touches.erase(id);
    }
    hold(HoverHold::Touch, !m_touches.empty());
  }

  void HoverClicker::hold(HoverHold hold, bool on) { run(m_hover.hold(hold, on, monotonicNowMsec())); }

  void HoverClicker::setLocked(bool locked) { run(m_hover.setLocked(locked)); }

  void HoverClicker::reset() {
    m_buttons.clear();
    m_touches.clear();
    run(m_hover.reset());
    // Keys outlive the device that left.
    const LargeTextPart* largeText = m_context.above.largeText.get();
    hold(HoverHold::LargeText, largeText != nullptr && largeText->holding());
  }

  void HoverClicker::choose(HoverChoice choice) { run(m_hover.choose(choice)); }

  void HoverClicker::togglePause() { run(m_hover.togglePause()); }

  void HoverClicker::setPanel(wlr_surface* surface) {
    if (surface == m_panel) {
      return;
    }
    if (surface == nullptr) {
      forgetPanel();
      return;
    }
    m_panel = surface;
    m_panelDestroy.connect(&surface->events.destroy, [this](void*) { forgetPanel(); });
    m_panelUnmap.connect(&surface->events.unmap, [this](void*) { forgetPanel(); });
  }

  void HoverClicker::forgetPanel() {
    m_panelDestroy.disconnect();
    m_panelUnmap.disconnect();
    m_panel = nullptr;
    m_hover.panelGone();
    run({});
  }

  void HoverClicker::shellGone() {
    forgetPanel();
    run(m_hover.shellGone());
  }

  bool HoverClicker::onPanel() const {
    if (m_panel == nullptr) {
      return false;
    }
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    double sx = 0;
    double sy = 0;
    m_context.focus.viewAt(cursor->x, cursor->y, &surface, &sx, &sy, &layer);
    return surface != nullptr && wlr_surface_get_root_surface(surface) == m_panel;
  }

  void HoverClicker::run(const HoverClick::Buttons& buttons) {
    for (const HoverButton& button : buttons) {
      const bool sending = m_sending;
      m_sending = true;
      m_context.requests.assistPointer().button(button.code, button.down);
      m_sending = sending;
    }
    publish();
    schedule();
  }

  void HoverClicker::publish() {
    if (DesktopShellPart* shell = m_context.above.desktopShell.get(); shell != nullptr) {
      shell->setHoverClick(m_hover.enabled(), m_hover.choice(), m_hover.sticky(), m_hover.paused());
    }
  }

  int HoverClicker::onTimer(void* data) {
    auto* self = static_cast<HoverClicker*>(data);
    self->m_armed.reset();
    const std::optional<HoverClick::Count> count = self->m_hover.count();
    const uint64_t now = monotonicNowMsec();
    if (count && now >= count->since + count->delay) {
      self->run(self->m_hover.expired(now, self->onPanel()));
    } else {
      self->schedule();
    }
    return 0;
  }

  void HoverClicker::schedule() {
    const std::optional<HoverClick::Count> count = m_hover.count();
    const uint64_t now = monotonicNowMsec();
    const uint64_t shows = count ? count->since + hoverRingStart(count->delay) : 0;
    if (!count || now < shows) {
      if (m_ring != nullptr) {
        m_ring->hide();
      }
      if (count) {
        arm(shows);
      } else {
        disarm();
      }
      return;
    }
    if (m_ring == nullptr) {
      const ModelContext& model = m_context.model;
      m_ring = std::make_unique<HoverRing>(model.animation, model.layers, model.screens);
    }
    const bool steps = appearanceSettings().reduceMotion;
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    m_ring->show(cursor->x, cursor->y, count->since, count->delay, steps);
    const uint64_t deadline = count->since + count->delay;
    arm(steps && now < deadline ? count->since + hoverRingNextStep(now - count->since, count->delay) : deadline);
  }

  // An earlier wake is left armed: it finds nothing due and arms the later one, so moving costs no timer updates.
  void HoverClicker::arm(uint64_t wake) {
    if (m_armed && *m_armed <= wake) {
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_context.model.device.display()), onTimer, this);
      if (m_timer == nullptr) {
        return;
      }
    }
    m_armed = wake;
    const uint64_t now = monotonicNowMsec();
    // A delay of zero disarms the source.
    wl_event_source_timer_update(m_timer, static_cast<int>(wake > now ? wake - now : 1));
  }

  void HoverClicker::disarm() {
    if (m_armed) {
      m_armed.reset();
      wl_event_source_timer_update(m_timer, 0);
    }
  }

} // namespace andromeda
