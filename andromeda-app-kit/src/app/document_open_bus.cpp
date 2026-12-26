#include "app/document_open_bus.h"

#include "dbus/caller.h"
#include "dbus/session_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <utility>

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

  Lookup findPlayer(SessionBus& bus) {
    Offer offer;
    try {
      auto daemon = sdbus::createProxy(
          bus.connection(), sdbus::ServiceName{busname::kDaemon}, sdbus::ObjectPath{busname::kDaemonPath}
      );
      daemon->callMethod("GetNameOwner").onInterface(busname::kDaemon)
          .withTimeout(kTimeoutUs).withArguments(std::string{kPlayer}).storeResultsTo(offer.owner);
    } catch (const sdbus::Error& error) {
      return {error.getName() == "org.freedesktop.DBus.Error.NameHasNoOwner" ? Probe::AbsentOrLegacy : Probe::Ineligible, {}};
    }
    if (!offer.owner.starts_with(':')) return {};
    try {
      playerPeer(bus, offer.owner)->callMethod("Registration").onInterface(kInterface)
          .withTimeout(kTimeoutUs).storeResultsTo(offer.registration);
    } catch (const sdbus::Error& error) {
      const bool unsupported = error.getName() == "org.freedesktop.DBus.Error.UnknownMethod"
          || error.getName() == "org.freedesktop.DBus.Error.UnknownInterface";
      return {unsupported && isNameOwner(bus.connection(), kPlayer, offer.owner)
          ? Probe::AbsentOrLegacy : Probe::Ineligible, {}};
    }
    if (!boundedGrant(offer.registration) || !isNameOwner(bus.connection(), kPlayer, offer.owner)) return {};
    return {Probe::Ready, std::move(offer)};
  }

  bool send(
      SessionBus& bus, const Offer& offer, const std::vector<std::string>& uris, const std::string& activationToken,
      std::function<void(bool)> terminal
  ) {
    if (!terminal || !offer.owner.starts_with(':') || !boundedGrant(offer.registration)
        || !boundedRequest(uris, activationToken) || !isNameOwner(bus.connection(), kPlayer, offer.owner)) {
      return false;
    }
    try {
      auto peer = std::shared_ptr<sdbus::IProxy>(playerPeer(bus, offer.owner));
      peer->callMethodAsync("OpenGuarded").onInterface(kInterface).withTimeout(32'000'000)
          .withArguments(uris, activationToken, offer.registration)
          .uponReplyInvoke([peer, terminal = std::move(terminal)](std::optional<sdbus::Error> error, bool opened) {
            terminal(!error && opened);
          });
      return true; // Delivery initiated, NOT opened.
    } catch (const sdbus::Error&) {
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
              sdbus::Result<bool>&& result, std::vector<std::string> uris, std::string token, std::string registration
        ) {
          // D-Bus's own sender metadata names the real caller. This is
          // separate from the compositor's subsequent purpose/gesture check.
          requireNameOwner(bus.connection(), kFiles);
          if (!isNameOwner(bus.connection(), kPlayer, bus.connection().getUniqueName())
              || !boundedRequest(uris, token) || !boundedGrant(registration)
              || registration != callbacks.registration()) {
            result.returnResults(false);
            return;
          }
          auto terminal = std::make_shared<std::optional<sdbus::Result<bool>>>(std::move(result));
          callbacks.guardedOpen(uris, token, [terminal](bool opened) {
            if (auto reply = std::exchange(*terminal, std::nullopt)) {
              try {
                reply->returnResults(opened);
              } catch (const sdbus::Error&) {
                // The originating connection is gone. Never retry an Open.
              }
            }
          });
        })
    ).forInterface(kInterface);
  }

} // namespace document_open_bus
