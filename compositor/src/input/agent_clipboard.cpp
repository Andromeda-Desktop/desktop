#include "input/agent_clipboard.h"

#include "core/render_device.h"
#include "model/model_context.h"
#include "policy/policy_context.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <utility>

namespace andromeda {

  namespace {
    constexpr int kCopyMs = 5000;
  }

  AgentClipboard::AgentClipboard(const PolicyContext& context, std::function<void()> replaced)
      : m_context(context), m_replaced(std::move(replaced)), m_copy(context.model.device.display()) {
    m_destroy.notify = onDestroy;
    wl_list_init(&m_destroy.link);
  }

  AgentClipboard::~AgentClipboard() {
    leave();
    set(nullptr, true);
  }

  void AgentClipboard::take(wlr_data_source* source) {
    dropPending();
    set(source, source == nullptr);
    if (source != nullptr) {
      m_copy.start(source, kCopyMs, [this](wlr_data_source* copy) {
        if (copy != nullptr) {
          set(copy, true);
          m_replaced();
        }
      });
    }
  }

  void AgentClipboard::set(wlr_data_source* source, bool own) {
    if (source == m_source) {
      return;
    }
    if (wlr_data_source* old = std::exchange(m_source, nullptr)) {
      wl_list_remove(&m_destroy.link);
      wl_list_init(&m_destroy.link);
      wlr_data_source_destroy(old);
    }
    m_source = source;
    m_own = own;
    if (source != nullptr) {
      wl_signal_add(&source->events.destroy, &m_destroy);
    }
    shareWithX11();
  }

  void AgentClipboard::onDestroy(wl_listener* listener, void* /*data*/) {
    AgentClipboard* self = wl_container_of(listener, self, m_destroy); // NOLINT(modernize-use-auto)
    wl_list_remove(&self->m_destroy.link);
    wl_list_init(&self->m_destroy.link);
    self->m_source = nullptr;
    self->shareWithX11();
  }

  void AgentClipboard::offerTo(wlr_seat_client* client) { wlr_seat_client_offer_selection(client, m_source); }

  bool AgentClipboard::enterX11() {
    m_inX11 = true;
    shareWithX11();
    return m_inX11;
  }

  void AgentClipboard::leave() {
    dropPending();
    if (!m_own) {
      set(nullptr, true);
    }
    if (!std::exchange(m_inX11, false)) {
      return;
    }
    if (Xwayland* xwayland = m_context.parts.xwayland.get()) {
      wlr_xwayland_set_second_clipboard(xwayland->wlr(), nullptr);
    }
  }

  void AgentClipboard::dropPending() {
    m_copy.cancel();
    if (wlr_data_source* source = std::exchange(m_x11Source, nullptr)) {
      wlr_data_source_destroy(source);
    }
  }

  void AgentClipboard::shareWithX11() {
    if (!m_inX11) {
      return;
    }
    const wlr_xwayland_second_clipboard clipboard{.source = m_source, .copied = onX11Copied, .data = this};
    Xwayland* xwayland = m_context.parts.xwayland.get();
    m_inX11 = xwayland != nullptr && wlr_xwayland_set_second_clipboard(xwayland->wlr(), &clipboard);
  }

  void AgentClipboard::onX11Copied(wlr_data_source* source, void* data) {
    auto* self = static_cast<AgentClipboard*>(data);
    self->dropPending();
    self->m_x11Source = source;
    // It reads from the X11 client only while that owns the X11 clipboard, which ends with the next set().
    self->m_copy.start(source, kCopyMs, [self](wlr_data_source* copy) {
      self->dropPending();
      if (copy != nullptr) {
        self->set(copy, true);
      }
    });
  }

} // namespace andromeda
