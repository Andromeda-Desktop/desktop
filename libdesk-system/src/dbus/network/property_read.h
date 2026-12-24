#pragma once

#include "core/log.h"
#include "dbus/network/inetwork_service.h"
#include "dbus/system_bus.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <string>

namespace network_dbus {

  using PropertyMap = std::map<std::string, sdbus::Variant>;

  template <typename T> std::optional<T> variantAs(const sdbus::Variant& value) {
    try {
      return value.get<T>();
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

  template <typename T> std::optional<T> propertyAs(const PropertyMap& props, const char* key) {
    const auto it = props.find(key);
    if (it == props.end()) {
      return std::nullopt;
    }
    return variantAs<T>(it->second);
  }

  // Properties.GetAll on a proxy that lives until the reply. done runs once, from the reply or at once when the call
  // cannot be sent; nullopt on any error.
  inline void getAllAsync(
      SystemBus& bus, const sdbus::ServiceName& service, const std::string& path, const char* interface,
      std::function<void(std::optional<PropertyMap>)> done
  ) {
    static constexpr Logger kLog("network");
    try {
      std::shared_ptr<sdbus::IProxy> proxy = sdbus::createProxy(bus.connection(), service, sdbus::ObjectPath{path});
      proxy->callMethodAsync("GetAll")
          .onInterface("org.freedesktop.DBus.Properties")
          .withArguments(interface)
          .uponReplyInvoke([proxy, path, done](std::optional<sdbus::Error> err, PropertyMap props) {
            if (err.has_value()) {
              kLog.debug("GetAll {} failed: {}", path, PrivateQuotes{err->what()});
              done(std::nullopt);
              return;
            }
            done(std::move(props));
          });
    } catch (const sdbus::Error& e) {
      kLog.debug("GetAll {} dispatch failed: {}", path, PrivateQuotes{e.what()});
      done(std::nullopt);
    }
  }

  // Collects the reads behind one requestConnectionDetails call; the callback runs when the last hold is released.
  struct DetailsGather {
    ConnectionDetails details;
    int pending = 1; // the starter's own hold
    bool valid = true;
    std::function<void(ConnectionDetails&)> finalize;
    INetworkService::ConnectionDetailsCallback callback;

    void release() {
      if (--pending != 0) {
        return;
      }
      if (!valid) {
        callback(std::nullopt);
        return;
      }
      if (finalize) {
        finalize(details);
      }
      callback(std::move(details));
    }
  };

  // One GetAll feeding the gather. apply runs only on success; an empty path starts nothing.
  inline void gatherProperties(
      SystemBus& bus, const sdbus::ServiceName& service, const std::weak_ptr<int>& lifetimeToken,
      const std::shared_ptr<DetailsGather>& gather, const std::string& path, const char* interface,
      std::function<void(const PropertyMap&)> apply
  ) {
    if (path.empty() || path == "/") {
      return;
    }
    ++gather->pending;
    getAllAsync(
        bus, service, path, interface,
        [lifetimeToken, gather, apply = std::move(apply)](std::optional<PropertyMap> props) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (props.has_value()) {
            apply(*props);
          }
          gather->release();
        }
    );
  }

} // namespace network_dbus
