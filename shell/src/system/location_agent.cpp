#include "system/location_agent.h"

#include "core/log.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <utility>

namespace {

  constexpr Logger kLog("location-agent");
  const sdbus::ServiceName kGeoclueName{"org.freedesktop.GeoClue2"};
  const sdbus::ObjectPath kManagerPath{"/org/freedesktop/GeoClue2/Manager"};
  const sdbus::ObjectPath kAgentPath{"/org/freedesktop/GeoClue2/Agent"};
  constexpr auto kManager = "org.freedesktop.GeoClue2.Manager";
  constexpr auto kAgent = "org.freedesktop.GeoClue2.Agent";
  constexpr std::uint32_t kNone = 0;
  constexpr std::uint32_t kExact = 8;

} // namespace

LocationAgent::LocationAgent(sdbus::IConnection& system, SessionBus* session) : m_system(system) {
  if (session != nullptr) {
    m_permissions = std::make_unique<AppPermissions>(*session);
  }
  m_object = sdbus::createObject(m_system, kAgentPath);
  m_object
      ->addVTable(
          sdbus::registerProperty("MaxAccuracyLevel").withGetter([] { return kExact; }),
          sdbus::registerMethod("AuthorizeApp")
              .withInputParamNames("desktop_id", "req_accuracy_level")
              .withOutputParamNames("authorized", "allowed_accuracy_level")
              .implementedAs([this](sdbus::Result<bool, std::uint32_t>&& result, std::string app, std::uint32_t level) {
                if (m_permissions == nullptr) {
                  result.returnResults(false, kNone);
                  return;
                }
                const auto& kinds = AppPermissions::kinds();
                const auto kind = std::ranges::find(kinds, "location", &AppPermissions::Kind::table);
                auto reply = std::make_shared<sdbus::Result<bool, std::uint32_t>>(std::move(result));
                m_permissions->load(*kind, [reply, app = std::move(app), level](AppPermissions::Grants grants) {
                  const auto grant = std::ranges::find(grants, app, &AppPermissions::Grant::app);
                  const bool allowed = grant != grants.end() && grant->allowed;
                  kLog.info("{} {}", app, allowed ? "may use the location" : "has no permission for the location");
                  reply->returnResults(allowed, allowed ? level : kNone);
                });
              })
      )
      .forInterface(kAgent);
  // GeoClue leaves when nobody needs it and forgets its agents; an app then starts it and waits for one.
  m_owner = NameOwnerWatch::name(
      m_system, std::string{kGeoclueName},
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        if (newOwner.empty()) {
          m_manager.reset();
          return;
        }
        registerAgent();
      }
  );
}

LocationAgent::~LocationAgent() = default;

void LocationAgent::registerAgent() {
  m_manager = sdbus::createProxy(m_system, kGeoclueName, kManagerPath);
  m_manager->callMethodAsync("AddAgent")
      .onInterface(kManager)
      .withArguments(std::string{kDesktopId})
      .uponReplyInvoke([](std::optional<sdbus::Error> error) {
        if (error.has_value()) {
          kLog.warn("GeoClue refused the agent, so apps get no location: {}", error->what());
        }
      });
}
