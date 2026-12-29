#include "input/large_text_reader.h"

#include "assist/hover_clicker.h"
#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "core/event_time.h"
#include "core/render_device.h"
#include "core/session_state.h"
#include "input/input_capture.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "output/screens.h"
#include "overview/overview.h"
#include "policy/cursor_part.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "scene/scene_layers.h"
#include "scene/surface_position.h"
#include "seat/focus.h"
#include "seat/keybinds.h"
#include "seat/keyboard.h"
#include "shell_link/desktop_shell.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "util/surface_client.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <cmath>

namespace andromeda {

  namespace {
    LargeText::Key keyClass(const wlr_keyboard& keyboard, uint32_t code) {
      const xkb_keysym_t* syms = nullptr;
      const int count =
          keyboard.xkb_state != nullptr ? xkb_state_key_get_syms(keyboard.xkb_state, code + 8, &syms) : 0;
      if (count < 1) {
        return LargeText::Key::Other;
      }
      switch (syms[0]) {
      case XKB_KEY_Super_L:
      case XKB_KEY_Super_R:
      case XKB_KEY_Hyper_L:
      case XKB_KEY_Hyper_R:
        return LargeText::Key::Super;
      case XKB_KEY_Control_L:
      case XKB_KEY_Control_R:
        return LargeText::Key::Control;
      default:
        return LargeText::Key::Other;
      }
    }
  } // namespace

  LargeTextReader::LargeTextReader(const PolicyContext& context) : m_context(context) { pointerMoved(); }

  LargeTextReader::~LargeTextReader() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void LargeTextReader::key(const Keyboard& source, const wlr_keyboard_key_event& event) {
    const bool pressed = event.state == WL_KEYBOARD_KEY_STATE_PRESSED;
    // The Super that was held for the text must not open anything as it comes up.
    if (!pressed && m_text.holding()) {
      m_context.keybinds.cancelModifierTap();
    }
    run(m_text.key(
        reinterpret_cast<uintptr_t>(&source), event.keycode, keyClass(*source.wlr(), event.keycode), pressed,
        monotonicNowMsec()
    ));
  }

  void LargeTextReader::button(const void* source, uint32_t code, bool pressed) {
    run(m_text.button(reinterpret_cast<uintptr_t>(source), code, pressed, monotonicNowMsec()));
  }

  void LargeTextReader::otherInput() { run(m_text.otherInput()); }

  void LargeTextReader::pointerMoved() {
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    m_text.moved(
        static_cast<int>(std::floor(cursor->x)), static_cast<int>(std::floor(cursor->y)), monotonicNowMsec()
    );
    schedule();
  }

  void LargeTextReader::answer(uint32_t serial, bool shown) {
    m_text.answer(serial, shown, look().place);
    run({});
  }

  void LargeTextReader::pointerRemoved() { run(m_text.buttonsLost(monotonicNowMsec())); }

  void LargeTextReader::reset() { run(m_text.reset()); }

  int LargeTextReader::onTimer(void* data) {
    auto* self = static_cast<LargeTextReader*>(data);
    self->m_armed.reset();
    const std::optional<uint64_t> wake = self->m_text.wake();
    const uint64_t now = monotonicNowMsec();
    if (wake && now >= *wake) {
      const Look look = self->look();
      self->run(self->m_text.expired(now, look.place), look.spot);
    } else {
      self->schedule();
    }
    return 0;
  }

  LargeTextReader::Look LargeTextReader::look() const {
    const InputCapture* capture = m_context.parts.inputCapture.get();
    if (m_context.model.session.locked()
        || m_context.requests.lockPending()
        || (capture != nullptr && capture->active())) {
      return {};
    }
    // With a password field focused only the shell, which knows the role under the pointer, may show anything.
    const bool secret = m_context.parts.inputMethodRelay->focusedFieldSecret();
    const wlr_cursor* cursor = m_context.above.cursor->wlr();
    const Output* output = m_context.model.screens.at(cursor->x, cursor->y);
    if (output == nullptr) {
      return {};
    }
    const Look picture{.place = secret ? LargeText::Place::Blocked : LargeText::Place::Picture, .spot = {}};
    // The overview shows copies of windows: there is no client to ask about them.
    if (const Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
      return picture;
    }
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    double sx = 0;
    double sy = 0;
    const View* view = m_context.focus.viewAt(cursor->x, cursor->y, &surface, &sx, &sy, &layer);
    if (surface == nullptr) {
      return picture;
    }
    if (const DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
        dsk != nullptr && dsk->secureTree(surface)) {
      return {};
    }

    Look found{.place = secret ? LargeText::Place::TextOnly : LargeText::Place::Window, .spot = {}};
    DesktopShell::LargeTextSpot& spot = found.spot;
    if (view != nullptr) {
      wlr_surface* root = view->rootSurface();
      const auto at = surfaceLayoutPosition(m_context.model.layers.scene(), root);
      if (!at) {
        return picture;
      }
      // An X11 window drawn at native resolution counts in more units than the layout.
      const Xwayland* xwayland = m_context.parts.xwayland.get();
      const double scale = xwayland != nullptr ? xwayland->surfaceScale(root) : 1.0;
      const wlr_box geometry = view->geometryBox();
      spot.pid = static_cast<uint32_t>(std::max<pid_t>(view->pid(), 0));
      spot.title = view->title() != nullptr ? view->title() : "";
      spot.x = static_cast<int>(std::floor((cursor->x - at->first) * scale)) - geometry.x;
      spot.y = static_cast<int>(std::floor((cursor->y - at->second) * scale)) - geometry.y;
    } else if (layer != nullptr) {
      int lx = 0;
      int ly = 0;
      wlr_scene_node_coords(&layer->scene()->tree->node, &lx, &ly);
      spot.pid = static_cast<uint32_t>(std::max<pid_t>(surfaceClientPid(surface), 0));
      spot.x = static_cast<int>(std::floor(cursor->x)) - lx;
      spot.y = static_cast<int>(std::floor(cursor->y)) - ly;
    }
    if (spot.pid == 0) {
      return picture;
    }
    wlr_box box{};
    wlr_output_layout_get_box(m_context.model.screens.layout(), output->wlr(), &box);
    spot.output = output->wlr()->name;
    spot.outputX = static_cast<int>(std::floor(cursor->x)) - box.x;
    spot.outputY = static_cast<int>(std::floor(cursor->y)) - box.y;
    return found;
  }

  void LargeTextReader::run(const LargeText::Change& change, const DesktopShell::LargeTextSpot& spot) {
    if (DesktopShell* shell = m_context.parts.desktopShell.get(); shell != nullptr) {
      if (change.end) {
        shell->sendLargeTextEnd();
      }
      if (change.ask != 0) {
        shell->sendLargeText(change.ask, spot);
      }
    }
    m_context.parts.magnifier->setLargeText(m_text.magnified());
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->hold(HoverHold::LargeText, m_text.holding());
    }
    schedule();
  }

  // An earlier wake is left armed: it finds nothing due and arms the later one.
  void LargeTextReader::schedule() {
    const std::optional<uint64_t> wake = m_text.wake();
    if (!wake) {
      if (m_armed) {
        m_armed.reset();
        wl_event_source_timer_update(m_timer, 0);
      }
      return;
    }
    if (m_armed && *m_armed <= *wake) {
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
    wl_event_source_timer_update(m_timer, static_cast<int>(*wake > now ? *wake - now : 1));
  }

} // namespace andromeda
