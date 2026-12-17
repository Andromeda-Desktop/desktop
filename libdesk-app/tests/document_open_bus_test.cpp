// Runs on a private, real session bus. The registration is a fixture value;
// this test is evidence for authenticated delivery, never for placement.
#include "app/document_open_bus.h"
#include "app/single_instance.h"
#include "dbus/session_bus.h"

#include <atomic>
#include <cstdlib>
#include <map>
#include <chrono>
#include <future>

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
          .guardedOpen = [&](const auto& uris, const auto& token, auto terminal) {
            ++guarded;
            terminal(uris == expected && token == "fixture-not-an-activation-grant");
          },
      },
  });
  if (role != SingleInstance::Role::Primary) return EXIT_FAILURE;
  playerBus.connection().enterEventLoopAsync();

  const auto lookup = findPlayer(filesBus);
  const auto& offer = lookup.offer;
  filesBus.connection().enterEventLoopAsync();
  foreignBus.connection().enterEventLoopAsync();
  auto delivered = [&](SessionBus& bus, const Offer& target) {
    auto terminal = std::make_shared<std::promise<bool>>();
    auto result = terminal->get_future();
    return send(bus, target, expected, "fixture-not-an-activation-grant",
                [terminal](bool opened) { terminal->set_value(opened); })
        && result.wait_for(std::chrono::seconds(2)) == std::future_status::ready && result.get();
  };
  const bool delivery = offer && offer->owner == playerBus.connection().getUniqueName() && delivered(filesBus, *offer);
  const bool foreignDenied = findPlayer(foreignBus).probe == Probe::Ineligible && (!offer || !delivered(foreignBus, *offer));
  const bool staleRegistrationDenied = !offer || !delivered(filesBus, {offer->owner, "old-registration"});

  auto ordinaryProxy = sdbus::createProxy(
      foreignBus.connection(), sdbus::ServiceName{kPlayer}, sdbus::ObjectPath{kPath}
  );
  ordinaryProxy->callMethod("Open").onInterface("org.freedesktop.Application")
      .withArguments(expected, std::map<std::string, sdbus::Variant>{});

  // The old object still exists under its unique name. Neither it nor the new
  // well-known owner should receive the already-pinned guarded request.
  playerBus.connection().releaseName(sdbus::ServiceName{kPlayer});
  SessionBus replacement{sdbus::ServiceName{kPlayer}};
  const bool reassignedOwnerDenied = !offer || !delivered(filesBus, *offer);

  foreignBus.connection().leaveEventLoop();
  filesBus.connection().leaveEventLoop();
  playerBus.connection().leaveEventLoop();
  return delivery && foreignDenied && staleRegistrationDenied && reassignedOwnerDenied
      && guarded == 1 && ordinary == 1 ? EXIT_SUCCESS : EXIT_FAILURE;
}
