#include "dbus/portal/inhibit_portal.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "dbus/logind/logind_service.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <utility>

namespace {

  constexpr Logger kLog("inhibit-portal");

  const sdbus::ObjectPath kObjectPath{"/org/freedesktop/portal/desktop"};
  constexpr auto kInterface = "org.freedesktop.impl.portal.Inhibit";
  constexpr auto kRequestInterface = "org.freedesktop.impl.portal.Request";
  constexpr auto kSessionInterface = "org.freedesktop.impl.portal.Session";
  constexpr std::uint32_t kVersion = 3;
  constexpr std::uint32_t kFlagLogout = 1;
  constexpr std::uint32_t kFlagSuspend = 4;
  constexpr std::uint32_t kFlagIdle = 8;

} // namespace

InhibitPortal::InhibitPortal(SessionBus& bus, LogindService* logind) : m_bus(bus), m_logind(logind) {
  m_frontendWatch = NameOwnerWatch::changes(
      m_bus.connection(), busname::kPortalFrontend,
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& /*newOwner*/) {
        // Only the frontend that made a request can close it.
        if (!oldOwner.empty()) {
          closeAll();
        }
      }
  );
  m_object = sdbus::createObject(m_bus.connection(), kObjectPath);
  m_object
      ->addVTable(
          sdbus::registerMethod("Inhibit")
              .withInputParamNames("handle", "app_id", "window", "flags", "options")
              .implementedAs([this](
                                 const sdbus::ObjectPath& handle, const std::string& appId,
                                 const std::string& /*window*/, std::uint32_t flags,
                                 const std::map<std::string, sdbus::Variant>& options
                             ) {
                requirePortalFrontend(m_bus.connection());
                std::string reason;
                if (const auto it = options.find("reason"); it != options.end()) {
                  try {
                    reason = it->second.get<std::string>();
                  } catch (const sdbus::Error&) {
                  }
                }
                inhibit(handle, appId, flags, reason);
              }),
          sdbus::registerMethod("CreateMonitor")
              .withInputParamNames("handle", "session_handle", "app_id", "window")
              .withOutputParamNames("response")
              .implementedAs([this](
                                 const sdbus::ObjectPath& /*handle*/, const sdbus::ObjectPath& sessionHandle,
                                 const std::string& /*appId*/, const std::string& /*window*/
                             ) {
                requirePortalFrontend(m_bus.connection());
                createMonitor(sessionHandle);
                return std::uint32_t{0};
              }),
          sdbus::registerMethod("QueryEndResponse")
              .withInputParamNames("session_handle")
              .implementedAs([this](const sdbus::ObjectPath& sessionHandle) {
                requirePortalFrontend(m_bus.connection());
                answered(sessionHandle);
              }),
          sdbus::registerSignal("StateChanged")
              .withParameters<sdbus::ObjectPath, std::map<std::string, sdbus::Variant>>("session_handle", "state"),
          sdbus::registerProperty("version").withGetter([]() { return kVersion; })
      )
      .forInterface(kInterface);
  kLog.info("serving {}", kInterface);
}

InhibitPortal::~InhibitPortal() = default;

void InhibitPortal::inhibit(
    const std::string& handle, const std::string& appId, std::uint32_t flags, const std::string& reason
) {
  Handle entry;
  entry.appId = appId;
  entry.reason = reason;
  entry.flags = flags;
  entry.object = sdbus::createObject(m_bus.connection(), sdbus::ObjectPath{handle});
  entry.object->addVTable(
                  sdbus::registerMethod("Close").implementedAs([this, handle]() {
                    requirePortalFrontend(m_bus.connection());
                    close(handle);
                  })
  ).forInterface(kRequestInterface);

  entry.serial = ++m_nextEntryId;
  const std::string who = appId.empty() ? std::string("an app") : appId;
  for (const auto& [flag, what] : {std::pair{kFlagIdle, "idle"}, std::pair{kFlagSuspend, "sleep"}}) {
    if ((flags & flag) == 0 || m_logind == nullptr) {
      continue;
    }
    m_logind->inhibit(
        what, who, "Inhibited through the portal", "block",
        [this, alive = std::weak_ptr<int>(m_aliveToken), handle, serial = entry.serial](ipc::Fd fd) {
          if (alive.expired() || !fd) {
            return;
          }
          const auto it = m_handles.find(handle);
          if (it != m_handles.end() && it->second.serial == serial) {
            it->second.inhibitors.push_back(std::move(fd));
          }
        }
    );
  }
  kLog.info("{} inhibits flags {}", who, flags);
  m_handles.insert_or_assign(handle, std::move(entry));
  if ((flags & (kFlagLogout | kFlagSuspend | kFlagIdle)) != 0 && m_changeCallback) {
    m_changeCallback();
  }
}

std::vector<InhibitPortal::LogoutInhibitor> InhibitPortal::logoutInhibitors() const {
  std::vector<LogoutInhibitor> out;
  for (const auto& [handle, entry] : m_handles) {
    if (!entry.monitor && (entry.flags & kFlagLogout) != 0) {
      out.push_back({.appId = entry.appId, .reason = entry.reason});
    }
  }
  return out;
}

std::int64_t InhibitPortal::idleInhibitorCount() const {
  return std::ranges::count_if(m_handles, [](const auto& entry) {
    return !entry.second.monitor && (entry.second.flags & kFlagIdle) != 0;
  });
}

std::vector<std::string> InhibitPortal::sleepInhibitorAppIds() const {
  std::vector<std::string> out;
  for (const auto& [handle, entry] : m_handles) {
    if (!entry.monitor && (entry.flags & kFlagSuspend) != 0 && !entry.appId.empty()) {
      out.push_back(entry.appId);
    }
  }
  return out;
}

void InhibitPortal::setSessionState(SessionState state) {
  if (state == m_state) {
    return;
  }
  m_state = state;
  for (auto& [handle, entry] : m_handles) {
    if (entry.monitor) {
      entry.awaited = state == SessionState::QueryEnd;
      emitState(handle);
    }
  }
}

bool InhibitPortal::awaitingAnswers() const {
  return std::ranges::any_of(m_handles, [](const auto& entry) { return entry.second.awaited; });
}

void InhibitPortal::answered(const std::string& sessionHandle) {
  const auto it = m_handles.find(sessionHandle);
  if (it == m_handles.end() || !it->second.awaited) {
    return;
  }
  it->second.awaited = false;
  if (!awaitingAnswers() && m_answeredCallback) {
    m_answeredCallback();
  }
}

void InhibitPortal::emitState(const std::string& sessionHandle) {
  const std::map<std::string, sdbus::Variant> state{
      {"screensaver-active", sdbus::Variant{false}},
      {"session-state", sdbus::Variant{static_cast<std::uint32_t>(m_state)}}
  };
  m_object->emitSignal("StateChanged").onInterface(kInterface).withArguments(sdbus::ObjectPath{sessionHandle}, state);
}

void InhibitPortal::createMonitor(const std::string& sessionHandle) {
  Handle entry;
  entry.object = sdbus::createObject(m_bus.connection(), sdbus::ObjectPath{sessionHandle});
  entry.object
      ->addVTable(
          sdbus::registerMethod("Close").implementedAs([this, sessionHandle]() {
            requirePortalFrontend(m_bus.connection());
            close(sessionHandle);
          }),
          sdbus::registerSignal("Closed"), sdbus::registerProperty("version").withGetter([]() { return 1U; })
      )
      .forInterface(kSessionInterface);
  entry.monitor = true;
  m_handles.insert_or_assign(sessionHandle, std::move(entry));

  // xdg-desktop-portal registers the session only once CreateMonitor has replied.
  DeferredCall::callLaterIfAlive(m_aliveToken, [this, sessionHandle]() {
    if (m_handles.contains(sessionHandle)) {
      emitState(sessionHandle);
    }
  });
}

void InhibitPortal::close(const std::string& handle) {
  const auto it = m_handles.find(handle);
  if (it == m_handles.end()) {
    return;
  }
  it->second.inhibitors.clear();
  const bool notify = !it->second.monitor && (it->second.flags & (kFlagLogout | kFlagSuspend | kFlagIdle)) != 0;
  const bool awaited = it->second.awaited;
  // The object is running this Close call; destroy it once the call has returned.
  DeferredCall::callLaterIfAlive(m_aliveToken, [this, handle, notify, awaited]() {
    m_handles.erase(handle);
    if (notify && m_changeCallback) {
      m_changeCallback();
    }
    // A monitor whose app is gone answers no more.
    if (awaited && !awaitingAnswers() && m_answeredCallback) {
      m_answeredCallback();
    }
  });
}

void InhibitPortal::closeAll() {
  if (m_handles.empty()) {
    return;
  }
  const bool awaited = awaitingAnswers();
  m_handles.clear();
  if (m_changeCallback) {
    m_changeCallback();
  }
  if (awaited && m_answeredCallback) {
    m_answeredCallback();
  }
}
