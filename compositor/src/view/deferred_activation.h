#pragma once

#include "core/activation_context.h"

#include <optional>
#include <utility>

namespace andromeda {

  enum class DeferredActivationKind { None, Untrusted, Trusted, Retired };

  // Owned by the exact View awaiting map. A later current request may replace
  // retired work; a stale request may not replace a current one.
  class DeferredActivation {
  public:
    void offer(ActivationContext origin, ActivationContext now, bool trusted) {
      const bool existing = m_pending && m_pending->origin.current(now);
      if (!existing || (origin.current(now) && trusted)) {
        m_pending = Entry{origin, trusted};
      }
    }

    [[nodiscard]] DeferredActivationKind take(ActivationContext now) {
      const auto pending = std::exchange(m_pending, std::nullopt);
      if (!pending) {
        return DeferredActivationKind::None;
      }
      if (!pending->origin.current(now)) {
        return DeferredActivationKind::Retired;
      }
      return pending->trusted ? DeferredActivationKind::Trusted : DeferredActivationKind::Untrusted;
    }

  private:
    struct Entry {
      ActivationContext origin;
      bool trusted;
    };
    std::optional<Entry> m_pending;
  };

  enum class MapFocus { Background, Startup, Activation };

  // A revoked request is not "no request": treating it as absent would still
  // let ordinary startup focus surface the window after the lock round trip.
  [[nodiscard]] constexpr MapFocus mapFocus(
      DeferredActivationKind request, bool allowActivation, bool defaultStartupFocus
  ) noexcept {
    using enum DeferredActivationKind;
    if (request == Retired) {
      return MapFocus::Background;
    }
    if (request != None && allowActivation) {
      return MapFocus::Activation;
    }
    return request != Trusted && defaultStartupFocus ? MapFocus::Startup : MapFocus::Background;
  }

} // namespace andromeda
