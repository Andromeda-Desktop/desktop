#include "view/client_maximize_gate.h"

#include <wayland-server-core.h>

namespace andromeda {

  bool ClientMaximizeGate::begin(
      bool honorRestored, bool requested, wl_event_loop* loop, void (*onDispatched)(void*), void* data
  ) {
    removeIdle();
    if (honorRestored) {
      m_step = Step::Open;
      m_restoreHeld = false;
      return true;
    }
    if (requested) {
      m_restoreHeld = true;
    }
    m_idle = wl_event_loop_add_idle(loop, onDispatched, data);
    m_step = m_idle != nullptr ? Step::AwaitDispatch : Step::Open;
    return m_idle != nullptr;
  }

  void ClientMaximizeGate::dispatched(std::optional<uint32_t> serial) {
    // The loop frees an idle source once it has run.
    m_idle = nullptr;
    if (m_step != Step::AwaitDispatch) {
      return;
    }
    m_step = serial ? Step::AwaitAck : Step::Open;
    m_serial = serial.value_or(0);
  }

  void ClientMaximizeGate::reset() {
    removeIdle();
    m_step = Step::Closed;
    m_restoreHeld = false;
    m_serial = 0;
  }

  void ClientMaximizeGate::removeIdle() {
    if (m_idle != nullptr) {
      wl_event_source_remove(m_idle);
      m_idle = nullptr;
    }
  }

} // namespace andromeda
