#include "app/document_open_bus.h"

#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <cstdint>

namespace document_open_bus {

  namespace {
    constexpr uint64_t kTimeoutUs = 750'000;
    constexpr std::size_t kMaxGrantSize = 256;
    constexpr std::size_t kMaxUris = 256;
    constexpr std::size_t kMaxUriSize = 16'384;

    bool boundedGrant(const std::string& grant) {
      return !grant.empty() && grant.size() <= kMaxGrantSize;
    }

    bool boundedRequest(const std::vector<std::string>& uris, const std::string& token) {
      return boundedGrant(token) && !uris.empty() && uris.size() <= kMaxUris
          && std::ranges::all_of(uris, [](const std::string& uri) {
               return uri.starts_with("file://") && uri.size() <= kMaxUriSize;
             });
    }

    auto playerPeer(SessionBus& bus, const std::string& uniqueOwner) {
      return sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{uniqueOwner}, sdbus::ObjectPath{kPath}
      );
    }
  } // namespace

  std::optional<Offer> findPlayer(SessionBus& bus) {
    try {
      Offer offer;
      auto daemon = sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
      );
      // GetNameOwner does not auto-start Player. Pin all subsequent requests
      // to this connection; a same-name replacement must not receive the grant.
      daemon->callMethod("GetNameOwner").onInterface(busname::kDaemon)
          .withTimeout(kTimeoutUs).withArguments(std::string{kPlayer}).storeResultsTo(offer.owner);
      if (!offer.owner.starts_with(':')) return std::nullopt;
      playerPeer(bus, offer.owner)->callMethod("Registration").onInterface(kInterface)
          .withTimeout(kTimeoutUs).storeResultsTo(offer.registration);
      if (boundedGrant(offer.registration) && isNameOwner(bus.connection(), kPlayer, offer.owner)) return offer;
    } catch (const sdbus::Error&) {
      // No guard was sent; the original GIO operation can still be used.
    }
    return std::nullopt;
  }

  bool send(
      SessionBus& bus, const Offer& offer, const std::vector<std::string>& uris, const std::string& activationToken
  ) {
    if (!offer.owner.starts_with(':') || !boundedGrant(offer.registration) || !boundedRequest(uris, activationToken)
        || !isNameOwner(bus.connection(), kPlayer, offer.owner)) {
      return false;
    }
    try {
      bool queued = false;
      playerPeer(bus, offer.owner)->callMethod("OpenGuarded").onInterface(kInterface).withTimeout(kTimeoutUs)
          .withArguments(uris, activationToken, offer.registration).storeResultsTo(queued);
      return queued;
    } catch (const sdbus::Error&) {
      // A timed-out call may already be in flight. No legacy fallback here.
      return false;
    }
  }

  void serve(sdbus::IObject& object, SessionBus& bus, Callbacks& callbacks) {
    object.addVTable(
        sdbus::registerMethod("Registration").implementedAs([&bus, &callbacks] {
          requireNameOwner(bus.connection(), kFiles);
          return callbacks.registration();
        }),
        sdbus::registerMethod("OpenGuarded").implementedAs([&bus, &callbacks](
              const std::vector<std::string>& uris, const std::string& token, const std::string& registration
        ) {
          // D-Bus's own sender metadata names the real caller. This is
          // separate from the compositor's subsequent purpose/gesture check.
          requireNameOwner(bus.connection(), kFiles);
          if (!isNameOwner(bus.connection(), kPlayer, bus.connection().getUniqueName())
              || !boundedRequest(uris, token) || !boundedGrant(registration)
              || registration != callbacks.registration()) {
            return false;
          }
          return callbacks.guardedOpen(uris, token);
        })
    ).forInterface(kInterface);
  }

} // namespace document_open_bus
