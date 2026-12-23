#include "idle/idle_inhibitor.h"

#include "core/log.h"
#include "dbus/logind/logind_service.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "ipc/ipc_service.h"
#include "wayland/wayland_connection.h"

#include <algorithm>

namespace {

  constexpr Logger kLog("idle");

} // namespace

IdleInhibitor::IdleInhibitor() = default;

IdleInhibitor::~IdleInhibitor() {
  destroyWaylandInhibitors(false);
  releaseLogindInhibit();
  releaseLidInhibit();
  if (m_logind != nullptr) {
    m_logind->setIdleInhibitCallback(nullptr);
    m_logind->setLidInhibitCallback(nullptr);
  }
}

bool IdleInhibitor::initialize(WaylandConnection& wayland) {
  m_wayland = &wayland;
  m_manager = m_wayland->idleInhibitManager();

  if (m_manager == nullptr) {
    kLog.info("idle inhibit protocol unavailable");
  }

  return true;
}

void IdleInhibitor::setLogindService(LogindService* logind) {
  m_logind = logind;
  if (m_logind != nullptr) {
    m_logind->setIdleInhibitCallback([this] {
      if (m_enabled || m_appInhibited) {
        syncInhibitor();
      }
    });
    m_logind->setLidInhibitCallback([this] {
      if (m_lidKeepAwake) {
        syncLidInhibitor();
      }
    });
    if (m_lidKeepAwake) {
      syncLidInhibitor();
    }
  }
}

void IdleInhibitor::setAnchorSurfacesProvider(AnchorSurfacesProvider provider) {
  m_anchorSurfacesProvider = std::move(provider);
}

bool IdleInhibitor::available() const noexcept {
  return m_manager != nullptr || (m_logind != nullptr && m_logind->supportsIdleInhibit());
}

bool IdleInhibitor::lidAvailable() const noexcept {
  return m_logind != nullptr && m_logind->supportsLidInhibit();
}

void IdleInhibitor::toggleLidKeepAwake() { setLidKeepAwake(!m_lidKeepAwake); }

void IdleInhibitor::setLidKeepAwake(bool enabled) {
  if (m_lidKeepAwake == enabled) {
    return;
  }
  const bool wasEnabled = m_lidKeepAwake;
  m_lidKeepAwake = enabled;
  if (!m_lidKeepAwake) {
    m_loggedLidEnable = false;
  }
  syncLidInhibitor(m_lidKeepAwake);
  if (wasEnabled && !m_lidKeepAwake) {
    kLog.info("lid keep-awake inhibitor disabled");
  }
  notifyLidChanged();
}

void IdleInhibitor::setLidChangeCallback(ChangeCallback callback) { m_lidChangeCallback = std::move(callback); }

void IdleInhibitor::toggle() { setEnabled(!m_enabled); }

void IdleInhibitor::setEnabled(bool enabled) { apply(enabled, std::nullopt); }

void IdleInhibitor::enableUntil(std::chrono::system_clock::time_point end) { apply(true, end); }

void IdleInhibitor::watchEnd() {
  if (!m_end.has_value()) {
    m_endTimer.stop();
    return;
  }
  // The timer runs on a clock that stops during suspend, so it looks at the wall clock at least once a minute.
  const auto left = std::chrono::ceil<std::chrono::milliseconds>(*m_end - std::chrono::system_clock::now());
  const auto wait = std::clamp(left, std::chrono::milliseconds(0), std::chrono::milliseconds(std::chrono::minutes(1)));
  m_endTimer.start(wait, [this] {
    if (m_end.has_value() && std::chrono::system_clock::now() >= *m_end) {
      setEnabled(false);
    } else {
      watchEnd();
    }
  });
}

void IdleInhibitor::apply(bool enabled, std::optional<std::chrono::system_clock::time_point> end) {
  if (m_enabled == enabled && m_end == end) {
    return;
  }

  const bool wasEnabled = m_enabled;
  m_enabled = enabled;
  m_end = end;
  watchEnd();
  if (wasEnabled == enabled) {
    notifyChanged();
    return;
  }
  if (!m_enabled) {
    m_loggedWaylandEnable = false;
    m_loggedLogindEnable = false;
  }

  syncInhibitor(m_enabled);
  if (wasEnabled && !m_enabled) {
    kLog.info("idle inhibitor disabled");
  }
  notifyChanged();
}

void IdleInhibitor::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

// Caffeine holds logind's idle lock when it can, and a Wayland inhibitor only without one: a Wayland inhibitor also
// stops the shell's own idle heartbeat, which the presence lock needs while Caffeine is on. An app inhibit always
// gets one, so the compositor's idle state follows it.
void IdleInhibitor::syncInhibitor(bool logTransitions) {
  if (m_enabled) {
    syncLogindInhibit(logTransitions);
  } else {
    releaseLogindInhibit();
  }
  const bool caffeineNeedsWayland = m_enabled && (m_logind == nullptr || !m_logind->hasIdleInhibit());
  if (m_appInhibited || caffeineNeedsWayland) {
    syncWaylandInhibitors(logTransitions);
  } else {
    destroyWaylandInhibitors(false);
  }
}

void IdleInhibitor::setAppInhibited(bool inhibited) {
  if (m_appInhibited == inhibited) {
    return;
  }
  m_appInhibited = inhibited;
  syncInhibitor(false);
}

void IdleInhibitor::syncWaylandInhibitors(bool logTransitions) {
  if (m_manager == nullptr) {
    destroyWaylandInhibitors(false);
    return;
  }
  if (!m_anchorSurfacesProvider) {
    destroyWaylandInhibitors(false);
    return;
  }

  const std::vector<wl_surface*> surfaces = m_anchorSurfacesProvider();
  for (auto it = m_inhibitors.begin(); it != m_inhibitors.end();) {
    if (!std::ranges::contains(surfaces, it->first)) {
      zwp_idle_inhibitor_v1_destroy(it->second);
      it = m_inhibitors.erase(it);
    } else {
      ++it;
    }
  }

  for (wl_surface* surface : surfaces) {
    if (surface == nullptr || m_inhibitors.contains(surface)) {
      continue;
    }
    zwp_idle_inhibitor_v1* inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(m_manager, surface);
    if (inhibitor == nullptr) {
      continue;
    }
    m_inhibitors.emplace(surface, inhibitor);
  }

  if (!m_inhibitors.empty() && logTransitions && !m_loggedWaylandEnable) {
    kLog.info("idle inhibitor enabled via wayland ({} surface(s))", m_inhibitors.size());
    m_loggedWaylandEnable = true;
  }
}

void IdleInhibitor::syncLogindInhibit(bool logTransitions) {
  if (m_logind == nullptr || !m_logind->supportsIdleInhibit()) {
    releaseLogindInhibit();
    return;
  }

  m_logind->acquireIdleInhibit();
  if (m_logind->hasIdleInhibit() && logTransitions && !m_loggedLogindEnable) {
    kLog.info("idle inhibitor enabled via logind");
    m_loggedLogindEnable = true;
  }
}

void IdleInhibitor::destroyWaylandInhibitors(bool /*logDisable*/) {
  if (m_inhibitors.empty()) {
    return;
  }

  for (auto& [_, inhibitor] : m_inhibitors) {
    (void)_;
    zwp_idle_inhibitor_v1_destroy(inhibitor);
  }
  m_inhibitors.clear();
  m_loggedWaylandEnable = false;
}

void IdleInhibitor::releaseLogindInhibit() {
  if (m_logind == nullptr) {
    return;
  }
  m_logind->releaseIdleInhibit();
  m_loggedLogindEnable = false;
}

void IdleInhibitor::syncLidInhibitor(bool logTransitions) {
  if (!m_lidKeepAwake || m_logind == nullptr || !m_logind->supportsLidInhibit()) {
    releaseLidInhibit();
    return;
  }
  m_logind->acquireLidInhibit();
  if (m_logind->hasLidInhibit() && logTransitions && !m_loggedLidEnable) {
    kLog.info("lid keep-awake inhibitor enabled via logind");
    m_loggedLidEnable = true;
  }
}

void IdleInhibitor::releaseLidInhibit() {
  if (m_logind == nullptr) {
    return;
  }
  m_logind->releaseLidInhibit();
  m_loggedLidEnable = false;
}

void IdleInhibitor::notifyChanged() {
  if (m_changeCallback) {
    m_changeCallback();
  }
}

void IdleInhibitor::notifyLidChanged() {
  if (m_lidChangeCallback) {
    m_lidChangeCallback();
  }
}

void IdleInhibitor::onOutputChange() {
  destroyWaylandInhibitors(false);
  if (m_enabled || m_appInhibited) {
    syncInhibitor(false);
  }
}

void IdleInhibitor::resyncAnchorSurfaces() {
  if (!m_enabled && !m_appInhibited) {
    return;
  }
  syncInhibitor(false);
}

void IdleInhibitor::registerIpc(IpcService& ipc, const StateFeedbackCallback& stateFeedback) {
  ipc.bind(noctalia::cli::msg::caffeineEnable, [this, stateFeedback](const std::string&) -> std::string {
    if (!available())
      return "error: caffeine protocol unavailable\n";
    if (m_enabled) {
      return "ok\n";
    }
    setEnabled(true);
    if (stateFeedback) {
      stateFeedback(true);
    }
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::caffeineDisable, [this, stateFeedback](const std::string&) -> std::string {
    if (!available())
      return "error: caffeine protocol unavailable\n";
    if (!m_enabled) {
      return "ok\n";
    }
    setEnabled(false);
    if (stateFeedback) {
      stateFeedback(false);
    }
    return "ok\n";
  });

  ipc.bind(noctalia::cli::msg::caffeineToggle, [this, stateFeedback](const std::string&) -> std::string {
    if (!available())
      return "error: caffeine protocol unavailable\n";
    const bool nextState = !m_enabled;
    setEnabled(nextState);
    if (stateFeedback) {
      stateFeedback(nextState);
    }
    return "ok\n";
  });
}
