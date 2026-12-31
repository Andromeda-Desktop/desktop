#include "shell_link/clipboard_gate.h"

#include <utility>
#include <wayland-server-core.h>

namespace andromeda {

  namespace {
    constexpr int kAnswerMs = 20'000;
  } // namespace

  ClipboardGate::ClipboardGate(wl_event_loop* loop, ClipboardAsk::Shell shell)
      : m_ask(std::move(shell)), m_timer(wl_event_loop_add_timer(loop, onTimeout, this)) {}

  ClipboardGate::~ClipboardGate() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  bool ClipboardGate::refused(const std::string& app, End end, wl_resource* device, wl_resource* source) {
    // The client may set the source it already waits with.
    if (source == m_source) {
      return true;
    }
    // Without a timer the question could stay forever.
    if (m_timer == nullptr
        || !m_ask.refused(
            app,
            {.set = [end, device, source] { end(device, source, true); },
             .cancel = [end, device, source] { end(device, source, false); }}
        )) {
      return false;
    }
    m_source = source;
    follow(m_sourceDestroy, source, &ClipboardAsk::gone);
    follow(m_deviceDestroy, device, &ClipboardAsk::drop);
    wl_event_source_timer_update(m_timer, kAnswerMs);
    return true;
  }

  void ClipboardGate::follow(Listener& listener, wl_resource* resource, void (ClipboardAsk::*then)()) {
    listener.connectResource(resource, [this, then](void* /*data*/) {
      (m_ask.*then)();
      settle();
    });
  }

  void ClipboardGate::answer(uint32_t serial, bool allow) {
    m_ask.answer(serial, allow);
    settle();
  }

  void ClipboardGate::drop() {
    m_ask.drop();
    settle();
  }

  int ClipboardGate::onTimeout(void* data) {
    auto* self = static_cast<ClipboardGate*>(data);
    self->m_ask.expire();
    self->settle();
    return 0;
  }

  void ClipboardGate::settle() {
    if (m_ask.holding() || m_source == nullptr) {
      return;
    }
    m_source = nullptr;
    m_sourceDestroy.disconnect();
    m_deviceDestroy.disconnect();
    wl_event_source_timer_update(m_timer, 0);
  }

} // namespace andromeda
