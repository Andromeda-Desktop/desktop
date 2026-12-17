// Runs on a private, real session bus. The registration is a fixture value;
// this test is evidence for authenticated delivery, never for placement.
#include "app/document_open_bus.h"
#include "app/single_instance.h"
#include "dbus/session_bus.h"

#include <atomic>
#include <cstdlib>
#include <map>

int main() {
  using namespace document_open_bus;
  SessionBus playerBus;
  SessionBus filesBus{sdbus::ServiceName{kFiles}};
  SessionBus foreignBus;
  std::atomic<int> guarded = 0;
  std::atomic<int> ordinary = 0;
  const std::vector<std::string> expected{"file:///tmp/fixture%20clip.mkv"};
  SingleInstance primary(&playerBus, kPlayer);
  const auto role = primary.claim({}, {
      .open = [&](const auto&, const auto&) { ++ordinary; },
      .documentOpen = {
          .registration = [] { return std::string{"private-bus-test-registration"}; },
          .guardedOpen = [&](const auto& uris, const auto& token) {
            ++guarded;
            return uris == expected && token == "fixture-not-an-activation-grant";
          },
      },
  });
  if (role != SingleInstance::Role::Primary) return EXIT_FAILURE;
  playerBus.connection().enterEventLoopAsync();

  const auto offer = findPlayer(filesBus);
  const bool delivery = offer && offer->owner == playerBus.connection().getUniqueName()
      && send(filesBus, *offer, expected, "fixture-not-an-activation-grant");
  const bool foreignDenied = !findPlayer(foreignBus)
      && (!offer || !send(foreignBus, *offer, expected, "fixture-not-an-activation-grant"));
  const bool staleRegistrationDenied = !offer
      || !send(filesBus, {offer->owner, "old-registration"}, expected, "fixture-not-an-activation-grant");

  auto ordinaryProxy = sdbus::createProxy(
      foreignBus.connection(), sdbus::ServiceName{kPlayer}, sdbus::ObjectPath{kPath}
  );
  ordinaryProxy->callMethod("Open").onInterface("org.freedesktop.Application")
      .withArguments(expected, std::map<std::string, sdbus::Variant>{});

  // The old object still exists under its unique name. Neither it nor the new
  // well-known owner should receive the already-pinned guarded request.
  playerBus.connection().releaseName(sdbus::ServiceName{kPlayer});
  SessionBus replacement{sdbus::ServiceName{kPlayer}};
  const bool reassignedOwnerDenied = !offer
      || !send(filesBus, *offer, expected, "fixture-not-an-activation-grant");

  playerBus.connection().leaveEventLoop();
  return delivery && foreignDenied && staleRegistrationDenied && reassignedOwnerDenied
      && guarded == 1 && ordinary == 1 ? EXIT_SUCCESS : EXIT_FAILURE;
}
