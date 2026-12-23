#include "dbus/share_grants.h"

#include <chrono>
#include <cstdio>
#include <map>
#include <sdbus-c++/sdbus-c++.h>
#include <vector>

namespace xdpu {

  namespace {

    constexpr char kInterface[] = "org.freedesktop.impl.portal.PermissionStore";
    constexpr char kTable[] = "screencast";
    // The user waits for the picker meanwhile.
    constexpr auto kTimeout = std::chrono::seconds(2);

    using Permissions = std::map<std::string, std::vector<std::string>>;

    std::string entryId(const std::string& appId) { return "andromeda-app-" + appId; }

    void report(const std::optional<sdbus::Error>& error) {
      if (error) {
        std::fprintf(stderr, "share-grants: %s\n", error->what());
      }
    }

  } // namespace

  ShareGrants::ShareGrants(sdbus::IConnection& connection)
      : m_store(sdbus::createProxy(
            connection, sdbus::ServiceName{kInterface},
            sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"}
        )) {}

  ShareGrants::~ShareGrants() = default;

  void ShareGrants::load(const std::string& appId, std::function<void(std::optional<sdbus::Variant>)> done) {
    try {
      m_store->callMethodAsync("Lookup")
          .onInterface(kInterface)
          .withTimeout(kTimeout)
          .withArguments(std::string{kTable}, entryId(appId))
          .uponReplyInvoke([done, appId](
                               std::optional<sdbus::Error> error, const Permissions& permissions,
                               const sdbus::Variant& data
                           ) {
            // An app without an entry is an error reply too.
            done(!error && permissions.contains(appId) ? std::optional(data) : std::nullopt);
          });
    } catch (const sdbus::Error& error) {
      report(error);
      done(std::nullopt);
    }
  }

  void ShareGrants::save(const std::string& appId, const sdbus::Variant& restoreData) {
    try {
      m_store->callMethodAsync("Set")
          .onInterface(kInterface)
          .withArguments(std::string{kTable}, true, entryId(appId), Permissions{{appId, {"yes"}}}, restoreData)
          .uponReplyInvoke([](std::optional<sdbus::Error> error) { report(error); });
    } catch (const sdbus::Error& error) {
      report(error);
    }
  }

  void ShareGrants::forget(const std::string& appId) {
    try {
      m_store->callMethodAsync("Delete")
          .onInterface(kInterface)
          .withArguments(std::string{kTable}, entryId(appId))
          .uponReplyInvoke([](std::optional<sdbus::Error> error) { report(error); });
    } catch (const sdbus::Error& error) {
      report(error);
    }
  }

} // namespace xdpu
