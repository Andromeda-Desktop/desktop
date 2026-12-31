#include "dbus/idle/screensaver_service.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "dbus/logind/logind_service.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("screensaver");

  const sdbus::ServiceName kBusName{"org.freedesktop.ScreenSaver"};
  const sdbus::ServiceName kSystem1BusName{busname::kSystem1};
  const sdbus::ObjectPath kLoginObjectPath{"/org/andromeda/System1/Login"};
  constexpr auto kInterface = "org.freedesktop.ScreenSaver";
  constexpr auto kLoginInterface = "org.andromeda.System1.Login";
  constexpr auto kFileExistsError = "org.freedesktop.DBus.Error.FileExists";

  constexpr int kMaxEventsPerDispatch = 16;
  constexpr auto kMaxDispatchBudget = std::chrono::milliseconds(4);

  const sdbus::ObjectPath kObjectPaths[] = {
      sdbus::ObjectPath{"/org/freedesktop/ScreenSaver"},
      sdbus::ObjectPath{"/ScreenSaver"},
  };

} // namespace

ScreenSaverService::ScreenSaverService(SystemBus* systemBus, SessionBus* sessionBus) {
  try {
    if (sessionBus != nullptr) {
      sessionBus->connection().requestName(kBusName);
      m_connection = &sessionBus->connection();
      m_ownsBusName = true;
    } else {
      m_ownedConnection = sdbus::createSessionBusConnection(kBusName);
      m_connection = m_ownedConnection.get();
    }
    registerScreenSaver();
  } catch (const sdbus::Error& e) {
    if (e.getName() != kFileExistsError) {
      kLog.warn("screensaver D-Bus registration failed: {}", e.what());
    }
    m_ownerWatch = {};
    m_objects.clear();
    if (m_ownsBusName && m_connection != nullptr) {
      try {
        m_connection->releaseName(kBusName);
      } catch (...) {
      }
    }
    m_ownsBusName = false;
    m_connection = nullptr;
    m_ownedConnection.reset();
  } catch (const std::exception& e) {
    kLog.warn("screensaver D-Bus registration failed: {}", e.what());
    m_ownerWatch = {};
    m_objects.clear();
    if (m_ownsBusName && m_connection != nullptr) {
      try {
        m_connection->releaseName(kBusName);
      } catch (...) {
      }
    }
    m_ownsBusName = false;
    m_connection = nullptr;
    m_ownedConnection.reset();
  }

  registerLogindIdleMonitor(systemBus);
  if (!m_active && m_logindProxy == nullptr) {
    kLog.warn("no idle inhibit sources available");
  }
}

ScreenSaverService::~ScreenSaverService() {
  m_system1Watch = {};
  m_logindProxy.reset();
  m_ownerWatch = {};
  m_objects.clear();
  if (m_ownsBusName && m_connection != nullptr) {
    try {
      m_connection->releaseName(kBusName);
    } catch (...) {
    }
  }
  m_ownsBusName = false;
  m_connection = nullptr;
  m_ownedConnection.reset();
}

void ScreenSaverService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void ScreenSaverService::emitActiveChanged(bool active) {
  if (!m_active) {
    return;
  }
  for (const auto& object : m_objects) {
    try {
      object->emitSignal("ActiveChanged").onInterface(kInterface).withArguments(active);
    } catch (const std::exception& e) {
      kLog.debug("ActiveChanged emit failed: {}", e.what());
    }
  }
}

sdbus::IConnection::PollData ScreenSaverService::getPollData() const {
  if (m_ownedConnection == nullptr) {
    return {};
  }
  return m_ownedConnection->getEventLoopPollData();
}

void ScreenSaverService::processPendingEvents() {
  if (m_ownedConnection == nullptr) {
    m_hasPendingEvents = false;
    return;
  }

  m_hasPendingEvents = false;
  const auto batchStart = std::chrono::steady_clock::now();
  for (int processed = 0; processed < kMaxEventsPerDispatch; ++processed) {
    if (!m_ownedConnection->processPendingEvent()) {
      return;
    }
    if (processed + 1 >= kMaxEventsPerDispatch || std::chrono::steady_clock::now() - batchStart >= kMaxDispatchBudget) {
      m_hasPendingEvents = true;
      return;
    }
  }
}

void ScreenSaverService::registerScreenSaver() {
  if (m_connection == nullptr) {
    return;
  }

  m_ownerWatch = NameOwnerWatch::all(
      *m_connection, [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& newOwner) {
        if (!newOwner.empty()) {
          return;
        }
        const std::size_t removed = unregisterOwnerCookies(oldOwner);
        if (removed > 0) {
          kLog.info("screensaver: cleared {} inhibit(s) after client disconnect", removed);
        }
      }
  );

  for (const auto& path : kObjectPaths) {
    try {
      auto object = sdbus::createObject(*m_connection, path);
      object
          ->addVTable(
              sdbus::registerMethod("Inhibit")
                  .withInputParamNames("application_name", "reason_for_inhibit")
                  .withOutputParamNames("cookie")
                  .implementedAs([this, objectPtr = object.get()](std::string app, std::string reason) {
                    return onInhibit(
                        std::move(app), std::move(reason), objectPtr->getCurrentlyProcessedMessage().getSender()
                    );
                  }),
              sdbus::registerMethod("UnInhibit")
                  .withInputParamNames("cookie")
                  .implementedAs([this, objectPtr = object.get()](std::uint32_t cookie) {
                    onUninhibit(cookie, objectPtr->getCurrentlyProcessedMessage().getSender());
                  }),
              sdbus::registerSignal("ActiveChanged").withParameters<bool>("active")
          )
          .forInterface(kInterface);
      m_objects.push_back(std::move(object));
    } catch (const std::exception& e) {
      kLog.warn("failed to register ScreenSaver at {}: {}", std::string{path}, e.what());
    }
  }

  if (m_objects.empty()) {
    throw sdbus::Error(sdbus::Error::Name{kFileExistsError}, "no ScreenSaver object paths registered");
  }

  m_active = true;
  kLog.info("listening on org.freedesktop.ScreenSaver ({} object path(s))", m_objects.size());
}

void ScreenSaverService::registerLogindIdleMonitor(SystemBus* systemBus) {
  if (systemBus == nullptr) {
    return;
  }
  if (!systemBus->nameHasOwner(LogindService::kBusName)) {
    kLog.debug("logind unavailable; systemd idle inhibit monitor disabled");
    return;
  }

  try {
    m_logindProxy = sdbus::createProxy(systemBus->connection(), kSystem1BusName, kLoginObjectPath);
    m_logindProxy->uponSignal("ManagerPropertiesChanged")
        .onInterface(kLoginInterface)
        .call([this](const std::vector<std::string>& names) {
          if (!std::ranges::contains(names, "BlockInhibited")) {
            return;
          }
          // Any peer can send this signal directly to us, so read the value instead.
          readLogindBlockInhibited();
        });

    // A restarted System1 tells only later changes, so what changed while it was away is read here.
    m_system1Watch = NameOwnerWatch::changes(
        systemBus->connection(), busname::kSystem1,
        [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
          if (!newOwner.empty()) {
            readLogindBlockInhibited();
          }
        }
    );

    readLogindBlockInhibited();
    kLog.info("logind idle inhibit monitor active");
  } catch (const std::exception& e) {
    kLog.warn("logind idle inhibit monitor disabled: {}", e.what());
    m_system1Watch = {};
    m_logindProxy.reset();
  }
}

void ScreenSaverService::readLogindBlockInhibited() {
  const std::weak_ptr<int> aliveToken = m_aliveToken;
  const std::uint64_t read = ++m_blockInhibitedReads;
  m_logindProxy->callMethodAsync("ListInhibitors")
      .onInterface(kLoginInterface)
      .uponReplyInvoke([this, aliveToken, read](
                           std::optional<sdbus::Error> e,
                           const std::vector<sdbus::Struct<std::string, std::string, std::string, std::string,
                                                           std::uint32_t, std::uint32_t>>& inhibitors
                       ) {
        // Only the newest read applies, so a late reply cannot undo a newer state.
        if (aliveToken.expired() || read != m_blockInhibitedReads) {
          return;
        }
        if (e.has_value()) {
          kLog.warn("logind idle inhibit read failed: {}", e->what());
          return;
        }
        // This process's own inhibitor (Caffeine) is not an app inhibit; IdleManager gets it directly.
        const auto self = static_cast<std::uint32_t>(::getpid());
        applyLogindBlockInhibited(std::ranges::any_of(inhibitors, [self](const auto& inhibitor) {
          const auto& [what, who, why, mode, uid, pid] = inhibitor;
          return pid != self && mode == "block" && (":" + what + ":").contains(":idle:");
        }));
      });
}

void ScreenSaverService::applyLogindBlockInhibited(bool idleBlocked) {
  if (idleBlocked && !m_logindIdleInhibited) {
    m_logindIdleInhibited = true;
    onInhibitDelta(1);
    kLog.info("systemd idle inhibit active");
  } else if (!idleBlocked && m_logindIdleInhibited) {
    m_logindIdleInhibited = false;
    onInhibitDelta(-1);
    kLog.info("systemd idle inhibit released");
  }
}

std::uint32_t ScreenSaverService::onInhibit(std::string app, std::string reason, const char* sender) {
  onInhibitDelta(1);
  kLog.debug(
      "screensaver inhibit from {} ({}): {} (locks={})", app, sender != nullptr ? sender : "?", Private{reason}, m_inhibitLocks
  );

  const auto cookie = m_nextCookieId++;
  m_cookies.push_back(
      InhibitCookie{
          .cookie = cookie,
          .app = std::move(app),
          .reason = std::move(reason),
          .ownerId = sender != nullptr ? std::string(sender) : std::string{},
      }
  );
  return cookie;
}

void ScreenSaverService::onUninhibit(std::uint32_t cookie, const char* sender) {
  // Cookies are plain counters: one kept from before a restart of the shell can now name another app's inhibit.
  const std::string ownerId = sender != nullptr ? std::string(sender) : std::string{};
  const auto it = std::ranges::find_if(m_cookies, [&](const InhibitCookie& held) {
    return held.cookie == cookie && held.ownerId == ownerId;
  });
  if (it == m_cookies.end()) {
    kLog.warn("screensaver uninhibit: unknown cookie {} from {}", cookie, sender != nullptr ? sender : "?");
    return;
  }

  const InhibitCookie released = std::move(*it);
  m_cookies.erase(it);
  onInhibitDelta(-1);
  kLog.debug(
      "screensaver uninhibit from {} ({}): {} (locks={})", released.app, sender != nullptr ? sender : "?",
      Private{released.reason}, m_inhibitLocks
  );
}

void ScreenSaverService::onInhibitDelta(std::int64_t delta) {
  m_inhibitLocks = std::max<std::int64_t>(0, m_inhibitLocks + delta);
  if (m_changeCallback) {
    m_changeCallback(m_inhibitLocks);
  }
}

std::size_t ScreenSaverService::unregisterOwnerCookies(const std::string& ownerId) {
  if (ownerId.empty()) {
    return 0;
  }

  std::size_t removed = 0;
  for (auto it = m_cookies.begin(); it != m_cookies.end();) {
    if (it->ownerId != ownerId) {
      ++it;
      continue;
    }
    ++removed;
    it = m_cookies.erase(it);
    onInhibitDelta(-1);
  }
  return removed;
}
