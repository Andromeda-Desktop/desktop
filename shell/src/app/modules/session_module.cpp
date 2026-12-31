#include "app/modules/session_module.h"

#include "config/config_types.h"
#include "core/log.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/logind/logind_service.h"
#include "dbus/logind/power_config_service.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"
#include "idle/away_cameras.h"
#include "idle/away_watch.h"
#include "protocols/bus_names.h"

#include <exception>
#include <sdbus-c++/IProxy.h>
#include <string>
#include <utility>

namespace {
  constexpr Logger kLog("app");
} // namespace

SessionModule::SessionModule(
    const std::unique_ptr<SystemBus>& systemBus, const std::unique_ptr<SessionBus>& sessionBus, IpcService& ipc,
    Hooks hooks
)
    : m_systemBus(systemBus), m_sessionBus(sessionBus), m_ipc(ipc), m_hooks(std::move(hooks)) {}

SessionModule::~SessionModule() = default;

void SessionModule::start(const Config& /*config*/) {
  if (m_systemBus == nullptr) {
    return;
  }
  startLogind();
  startPeople();
}

void SessionModule::startLogind() {
  if (!m_systemBus->nameHasOwner(LogindService::kBusName)) {
    kLog.info("logind not available on system bus");
    return;
  }
  try {
    m_logind = std::make_unique<LogindService>(*m_systemBus);
    m_powerConfig = std::make_unique<PowerConfigService>(*m_systemBus);
    // logind changes BlockInhibited on every inhibitor start and stop; System1 relays the change.
    m_system1Login = sdbus::createProxy(
        m_systemBus->connection(), sdbus::ServiceName{busname::kSystem1},
        sdbus::ObjectPath{"/org/andromeda/System1/Login"}
    );
    m_system1Login->uponSignal("ManagerPropertiesChanged")
        .onInterface("org.andromeda.System1.Login")
        .call([this](const std::vector<std::string>& names) {
          if (std::ranges::contains(names, "BlockInhibited")) {
            m_hooks.inhibitorsChanged();
          }
        });
    // A restarted System1 tells only later changes.
    m_system1Watch = NameOwnerWatch::changes(
        m_systemBus->connection(), std::string(busname::kSystem1),
        [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
          if (!newOwner.empty()) {
            m_hooks.inhibitorsChanged();
          }
        }
    );
    m_hooks.inhibitorsChanged();
    m_hooks.powerStarted(*m_logind, *m_powerConfig);
    m_guard.initialize(m_systemBus.get(), &m_ipc);
    m_hooks.logindStarted(*m_logind);
  } catch (const std::exception& e) {
    kLog.warn("logind service disabled: {}", e.what());
    m_logind.reset();
  }
}

void SessionModule::startPeople() {
  try {
    m_awayWatch = std::make_unique<AwayWatch>(*m_systemBus, m_hooks.away);
    m_people = std::make_unique<PeopleService>(*m_systemBus);
    m_hooks.peopleStarted(*m_people);
  } catch (const std::exception& e) {
    kLog.warn("switch user is not followed: {}", e.what());
  }
}

bool SessionModule::away() const noexcept { return m_awayWatch != nullptr && m_awayWatch->away(); }

void SessionModule::setCamerasAway(bool away, std::vector<std::uint32_t> clients) {
  if (m_awayCameras == nullptr && m_sessionBus != nullptr) {
    m_awayCameras = std::make_unique<AwayCameras>(m_sessionBus->connection());
  }
  if (m_awayCameras != nullptr) {
    m_awayCameras->setAway(away, std::move(clients));
  }
}
