#include "system/location_agent.h"

#include "core/log.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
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

  // The accuracies the permission store names, as GClueAccuracyLevel numbers them.
  constexpr std::array<std::pair<std::string_view, std::uint32_t>, 6> kLevels = {{
      {"NONE", kNone},
      {"COUNTRY", 1},
      {"CITY", 4},
      {"NEIGHBORHOOD", 5},
      {"STREET", 6},
      {"EXACT", kExact},
  }};

  // What `app` gets when it asks for `requested`: never finer than its stored accuracy, and nothing when either of the
  // two is not a known accuracy.
  std::uint32_t allowedLevel(const AppPermissions::Grants& grants, const std::string& app, std::uint32_t requested) {
    const auto grant = std::ranges::find(grants, app, &AppPermissions::Grant::app);
    if (grant == grants.end() || grant->values.empty() || grant->values.front().empty()) {
      return kNone;
    }
    const auto stored = std::ranges::find(kLevels, grant->values.front().front(), [](const auto& l) { return l.first; });
    const bool known = std::ranges::any_of(kLevels, [requested](const auto& l) { return l.second == requested; });
    return stored != kLevels.end() && known ? std::min(stored->second, requested) : kNone;
  }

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
                  const std::uint32_t allowed = allowedLevel(grants, app, level);
                  kLog.info("{} asked for location accuracy {} and gets {}", app, level, allowed);
                  reply->returnResults(allowed != kNone, allowed);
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
