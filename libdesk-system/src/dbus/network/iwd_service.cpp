#include "dbus/network/iwd_service.h"

#include "core/log.h"
#include "dbus/network/iwd_diagnostics.h"
#include "dbus/network/iwd_secret_agent.h"
#include "dbus/network/property_read.h"
#include "dbus/system_bus.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("iwd");

  const sdbus::ServiceName kIwdBusName{"net.connman.iwd"};
  const sdbus::ObjectPath kRootPath{"/"};
  constexpr auto kDeviceInterface = "net.connman.iwd.Device";
  constexpr auto kStationInterface = "net.connman.iwd.Station";
  constexpr auto kStationDiagnosticInterface = "net.connman.iwd.StationDiagnostic";
  constexpr auto kNetworkInterface = "net.connman.iwd.Network";
  constexpr auto kKnownNetworkInterface = "net.connman.iwd.KnownNetwork";
  constexpr auto kObjectManagerInterface = "org.freedesktop.DBus.ObjectManager";

  using VariantMap = std::map<std::string, sdbus::Variant>;
  using ObjectInterfaces = std::map<std::string, VariantMap>;
  using ManagedObjects = std::map<sdbus::ObjectPath, ObjectInterfaces>;
  using OrderedNetwork = sdbus::Struct<sdbus::ObjectPath, std::int16_t>;

  template <typename T> std::optional<T> variantGet(const sdbus::Variant& value) {
    try {
      return value.get<T>();
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";

  std::uint8_t signalFromIwdStrength(std::int16_t centiDbm) { return iwd_diagnostics::signalToPercent(centiDbm / 100); }

  std::optional<std::string> stringProp(const VariantMap& props, std::string_view name) {
    const auto it = props.find(std::string{name});
    if (it == props.end()) {
      return std::nullopt;
    }
    return variantGet<std::string>(it->second);
  }

  std::optional<bool> boolProp(const VariantMap& props, std::string_view name) {
    const auto it = props.find(std::string{name});
    if (it == props.end()) {
      return std::nullopt;
    }
    return variantGet<bool>(it->second);
  }

  std::optional<sdbus::ObjectPath> objectPathProp(const VariantMap& props, std::string_view name) {
    const auto it = props.find(std::string{name});
    if (it == props.end()) {
      return std::nullopt;
    }
    return variantGet<sdbus::ObjectPath>(it->second);
  }

  bool isRootPath(const sdbus::ObjectPath& path) { return std::string(path) == "/"; }

} // namespace

IwdService::IwdService(SystemBus& bus, standalone_wireless::RadioSwitch radioSwitch)
    : m_bus(bus), m_radioSwitch(std::move(radioSwitch)) {
  if (!bus.nameHasOwner("net.connman.iwd")) {
    throw sdbus::Error(
        sdbus::Error::Name{"org.freedesktop.DBus.Error.ServiceUnknown"},
        "The name net.connman.iwd was not provided by any .service files"
    );
  }

  m_iwd = sdbus::createProxy(m_bus.connection(), kIwdBusName, kRootPath);
  m_iwd->uponSignal("InterfacesAdded")
      .onInterface(kObjectManagerInterface)
      .call([this](const sdbus::ObjectPath&, const ObjectInterfaces&) { refresh(); });
  m_iwd->uponSignal("InterfacesRemoved")
      .onInterface(kObjectManagerInterface)
      .call([this](const sdbus::ObjectPath&, const std::vector<std::string>&) { refresh(); });
  // An iwd restart makes new objects: forget the old ones. No call while it is gone, as a call would start it again.
  m_iwdOwner = NameOwnerWatch::changes(
      m_bus.connection(), std::string(kIwdBusName),
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        m_refreshRequest.cancel();
        m_refresh.reset();
        m_refreshQueued = false;
        m_objectProxies.clear();
        m_connectProxy.reset();
        m_pendingPsk.reset(); // its Connect went with the old iwd; no later passphrase request may get it
        m_knownNetworks.clear();
        m_deviceNames.clear();
        m_ownerAvailable = !newOwner.empty();
        if (newOwner.empty()) {
          m_accessPoints.clear();
          emitChangedIfNeeded(NetworkState{});
        } else {
          refresh();
        }
        m_wirelessWrites.ownerChanged();
      });

  refresh();
}

IwdService::~IwdService() = default;

void IwdService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void IwdService::setSecretAgent(std::unique_ptr<IwdSecretAgent> agent) {
  m_secretAgent = std::move(agent);
  if (m_secretAgent != nullptr) {
    m_secretAgent->setRequestCallback([this](const IwdSecretAgent::SecretRequest& request) {
      if (pendingPskIsFor(request.networkPath)) {
        m_secretAgent->submitSecret(m_pendingPsk->psk.text());
        m_pendingPsk.reset();
      } else {
        m_secretAgent->cancelSecret();
      }
    });
  }
}

void IwdService::subscribeObject(const std::string& path, const ObjectInterfaces& interfaces) {
  if (m_objectProxies.contains(path)) {
    return;
  }
  if (!interfaces.contains(kDeviceInterface)
      && !interfaces.contains(kStationInterface)
      && !interfaces.contains(kNetworkInterface)
      && !interfaces.contains(kKnownNetworkInterface)) {
    return;
  }

  try {
    auto proxy = sdbus::createProxy(m_bus.connection(), kIwdBusName, sdbus::ObjectPath{path});
    proxy->uponSignal("PropertiesChanged")
        .onInterface(kPropertiesInterface)
        .call([this](const std::string& interfaceName, const VariantMap&, const std::vector<std::string>&) {
          if (interfaceName == kDeviceInterface
              || interfaceName == kStationInterface
              || interfaceName == kNetworkInterface
              || interfaceName == kKnownNetworkInterface) {
            refresh();
          }
        });
    m_objectProxies.emplace(path, std::move(proxy));
  } catch (const sdbus::Error& e) {
    kLog.debug("failed to subscribe IWD object {}: {}", Private{path}, e.what());
  }
}

struct IwdService::RefreshPass {
  ManagedObjects objects;
  std::map<sdbus::ObjectPath, std::vector<OrderedNetwork>> ordered;
  std::map<sdbus::ObjectPath, VariantMap> diagnostics;
  std::size_t pending = 0; // station replies still out
};

void IwdService::refresh() {
  if (m_refresh != nullptr) {
    m_refreshQueued = true;
    return;
  }
  m_refresh = std::make_unique<RefreshPass>();
  const LatestRequest::Ticket ticket = m_refreshRequest.begin();
  try {
    m_iwd->callMethodAsync("GetManagedObjects")
        .onInterface(kObjectManagerInterface)
        .uponReplyInvoke([this, ticket](std::optional<sdbus::Error> error, ManagedObjects objects) {
          if (!m_refreshRequest.current(ticket)) {
            return;
          }
          if (error) {
            kLog.warn("GetManagedObjects failed: {}", error->what());
            m_refresh.reset();
            // A change that arrived during the failed pass still needs its own pass.
            if (std::exchange(m_refreshQueued, false)) {
              refresh();
            }
            return;
          }
          applyObjects(ticket, std::move(objects));
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("GetManagedObjects failed: {}", e.what());
    m_refresh.reset();
  }
}

void IwdService::applyObjects(LatestRequest::Ticket ticket, ManagedObjects objects) {
  RefreshPass& pass = *m_refresh;
  pass.objects = std::move(objects);
  m_knownNetworks.clear();
  m_deviceNames.clear();
  std::vector<std::string> liveObjects;
  for (const auto& [path, interfaces] : pass.objects) {
    const std::string pathString = std::string(path);
    subscribeObject(pathString, interfaces);
    liveObjects.push_back(pathString);

    if (const auto it = interfaces.find(kDeviceInterface); it != interfaces.end()) {
      const auto name = stringProp(it->second, "Name").value_or("");
      if (!name.empty()) {
        m_deviceNames[pathString] = name;
      }
    }
    if (const auto it = interfaces.find(kKnownNetworkInterface); it != interfaces.end()) {
      if (auto name = stringProp(it->second, "Name"); name.has_value() && !name->empty()) {
        m_knownNetworks[*name] = pathString;
      }
    }
  }
  for (auto it = m_objectProxies.begin(); it != m_objectProxies.end();) {
    if (std::ranges::find(liveObjects, it->first) == liveObjects.end()) {
      it = m_objectProxies.erase(it);
    } else {
      ++it;
    }
  }

  // Station replies land on m_objectProxies, which only an iwd restart clears, and that drops this pass too.
  const auto dispatch = [&](const sdbus::ObjectPath& stationPath, auto&& call) {
    const auto proxy = m_objectProxies.find(std::string(stationPath));
    if (proxy == m_objectProxies.end()) {
      kLog.debug("no proxy for IWD station {}", std::string(stationPath));
      return;
    }
    ++pass.pending;
    try {
      call(*proxy->second);
    } catch (const sdbus::Error& e) {
      --pass.pending;
      kLog.debug("station call failed on {}: {}", std::string(stationPath), e.what());
    }
  };
  for (const auto& [stationPath, interfaces] : pass.objects) {
    const auto stationIt = interfaces.find(kStationInterface);
    if (stationIt == interfaces.end()) {
      continue;
    }
    dispatch(stationPath, [&](sdbus::IProxy& proxy) {
      proxy.callMethodAsync("GetOrderedNetworks")
          .onInterface(kStationInterface)
          .uponReplyInvoke([this, ticket, stationPath](
                               std::optional<sdbus::Error> error, std::vector<OrderedNetwork> networks
                           ) {
            if (!m_refreshRequest.current(ticket)) {
              return;
            }
            if (error) {
              kLog.debug("GetOrderedNetworks failed on {}: {}", std::string(stationPath), error->what());
            } else {
              m_refresh->ordered[stationPath] = std::move(networks);
            }
            stationReplyDone();
          });
    });
    if (stringProp(stationIt->second, "State").value_or("") == "connected") {
      dispatch(stationPath, [&](sdbus::IProxy& proxy) {
        proxy.callMethodAsync("GetDiagnostics")
            .onInterface(kStationDiagnosticInterface)
            .uponReplyInvoke([this, ticket, stationPath](std::optional<sdbus::Error> error, VariantMap diagnostics) {
              if (!m_refreshRequest.current(ticket)) {
                return;
              }
              if (error) {
                kLog.debug("GetDiagnostics failed on {}: {}", std::string(stationPath), error->what());
              } else {
                m_refresh->diagnostics[stationPath] = std::move(diagnostics);
              }
              stationReplyDone();
            });
      });
    }
  }
  if (pass.pending == 0) {
    finishRefresh();
  }
}

void IwdService::stationReplyDone() {
  if (--m_refresh->pending == 0) {
    finishRefresh();
  }
}

void IwdService::finishRefresh() {
  const RefreshPass& pass = *m_refresh;
  NetworkState next;
  std::vector<AccessPointInfo> aps;
  for (const auto& [path, interfaces] : pass.objects) {
    if (const auto it = interfaces.find(kDeviceInterface); it != interfaces.end()) {
      next.wirelessEnabled = next.wirelessEnabled || boolProp(it->second, "Powered").value_or(true);
    }
  }

  for (const auto& [stationPath, interfaces] : pass.objects) {
    const auto stationIt = interfaces.find(kStationInterface);
    if (stationIt == interfaces.end()) {
      continue;
    }
    const auto state = stringProp(stationIt->second, "State").value_or("");
    const bool connected = state == "connected";
    const bool connecting = state == "connecting" || state == "associating" || state == "authenticating";
    next.scanning = next.scanning || boolProp(stationIt->second, "Scanning").value_or(false);

    std::string connectedNetworkPath;
    if (auto connectedNetwork = objectPathProp(stationIt->second, "ConnectedNetwork");
        connectedNetwork.has_value() && !isRootPath(*connectedNetwork)) {
      connectedNetworkPath = std::string(*connectedNetwork);
    }

    if (connected || connecting) {
      next.kind = NetworkConnectivity::Wireless;
      next.connected = connected;
      next.resolving = connecting;
      next.interfaceName = m_deviceNames[std::string(stationPath)];
    }

    static const std::vector<OrderedNetwork> kNoNetworks;
    const auto ordered = pass.ordered.find(stationPath);
    for (const auto& [networkPath, signal] : ordered != pass.ordered.end() ? ordered->second : kNoNetworks) {
      const auto objectIt = pass.objects.find(networkPath);
      if (objectIt == pass.objects.end()) {
        continue;
      }
      const auto networkIt = objectIt->second.find(kNetworkInterface);
      if (networkIt == objectIt->second.end()) {
        continue;
      }

      const auto ssid = stringProp(networkIt->second, "Name").value_or("");
      if (ssid.empty()) {
        continue;
      }
      const auto type = stringProp(networkIt->second, "Type").value_or("");
      const bool active = boolProp(networkIt->second, "Connected").value_or(false)
          || (!connectedNetworkPath.empty() && connectedNetworkPath == std::string(networkPath));
      const std::uint8_t strength = signalFromIwdStrength(signal);

      auto existing = std::ranges::find(aps, ssid, &AccessPointInfo::ssid);
      if (existing != aps.end()) {
        existing->strength = std::max(existing->strength, strength);
        existing->active = existing->active || active;
        existing->secured = existing->secured || type != "open";
      } else {
        AccessPointInfo ap;
        ap.path = std::string(networkPath);
        ap.devicePath = std::string(stationPath);
        ap.ssid = ssid;
        ap.strength = strength;
        ap.secured = type != "open";
        ap.active = active;
        aps.push_back(std::move(ap));
      }

      if (active) {
        next.ssid = ssid;
        next.signalStrength = std::max(next.signalStrength, strength);
      }
    }

    if (const auto diagnostics = pass.diagnostics.find(stationPath);
        connected && diagnostics != pass.diagnostics.end()) {
      iwd_diagnostics::applyStationDiagnostics(next, diagnostics->second);
    }
  }

  std::ranges::sort(aps, [](const AccessPointInfo& a, const AccessPointInfo& b) {
    if (a.active != b.active) {
      return a.active > b.active;
    }
    return a.strength > b.strength;
  });

  m_refresh.reset();
  m_accessPoints = std::move(aps);
  emitChangedIfNeeded(std::move(next));
  if (m_refreshQueued) {
    m_refreshQueued = false;
    refresh();
  }
}

void IwdService::callOnObject(const std::string& path, const char* interface, const char* method) {
  const auto proxy = m_objectProxies.find(path);
  if (proxy == m_objectProxies.end()) {
    kLog.debug("{} skipped: no proxy for IWD object {}", method, Private{path});
    return;
  }
  try {
    proxy->second->callMethodAsync(method).onInterface(interface).uponReplyInvoke(
        [path, method = std::string(method)](std::optional<sdbus::Error> error) {
          if (error) {
            kLog.debug("{} failed on {}: {}", method, Private{path}, error->what());
          }
        }
    );
  } catch (const sdbus::Error& e) {
    kLog.debug("{} failed on {}: {}", method, Private{path}, e.what());
  }
}

void IwdService::requestScan() {
  for (const auto& [stationPath, ifname] : m_deviceNames) {
    (void)ifname;
    callOnObject(stationPath, kStationInterface, "Scan");
  }
  refresh();
}

bool IwdService::pendingPskIsFor(const std::string& networkPath) const {
  if (!m_pendingPsk.has_value()) {
    return false;
  }
  if (!m_pendingPsk->networkPath.empty()) {
    return m_pendingPsk->networkPath == networkPath;
  }
  const auto listed = std::ranges::find(m_accessPoints, networkPath, &AccessPointInfo::path);
  return listed == m_accessPoints.end() || listed->ssid == m_pendingPsk->ssid;
}

bool IwdService::activateAccessPoint(const AccessPointInfo& ap) {
  m_pendingPsk.reset();
  return connectNetwork(ap);
}

bool IwdService::connectNetwork(const AccessPointInfo& ap) {
  try {
    // Starting a new connect supersedes any previous in-flight one.
    m_connectProxy = sdbus::createProxy(m_bus.connection(), kIwdBusName, sdbus::ObjectPath{ap.path});
    m_connectProxy->callMethodAsync("Connect")
        .onInterface(kNetworkInterface)
        .uponReplyInvoke([this, ssid = ap.ssid](std::optional<sdbus::Error> error) {
          // consumed by the agent, or abandoned, never keep it around
          m_pendingPsk.reset();
          if (error) {
            kLog.warn("Connect failed for {}: {}", Private{ssid}, error->what());
          }
          refresh();
        });
    // dispatched; real result arrives via the change callback
    return true;
  } catch (const sdbus::Error& e) {
    m_pendingPsk.reset();
    kLog.warn("Connect dispatch failed for {}: {}", Private{ap.ssid}, e.what());
    return false;
  }
}

bool IwdService::activateAccessPoint(const AccessPointInfo& ap, const std::string& psk) {
  if (psk.empty()) {
    return activateAccessPoint(ap);
  }
  if (m_secretAgent == nullptr) {
    kLog.warn("IWD secret agent not available; cannot connect to secured network");
    return false;
  }
  // Store the PSK for the agent to submit when RequestPassphrase is called
  m_pendingPsk.emplace(
      PendingPsk{.networkPath = ap.path, .ssid = ap.ssid, .psk = security::SecureBuffer(std::string_view(psk))}
  );
  return connectNetwork(ap);
}

bool IwdService::joinHiddenNetwork(const std::string& ssid, HiddenSecurity security, const std::string& psk) {
  if (ssid.empty() || m_deviceNames.empty()) {
    return false;
  }
  if (security == HiddenSecurity::Password) {
    if (psk.empty()) {
      return false;
    }
    if (m_secretAgent == nullptr) {
      kLog.warn("IWD secret agent not available; cannot connect to secured network");
      return false;
    }
    m_pendingPsk.emplace(
        PendingPsk{.networkPath = {}, .ssid = ssid, .psk = security::SecureBuffer(std::string_view(psk))}
    );
  } else {
    m_pendingPsk.reset();
  }
  try {
    m_connectProxy =
        sdbus::createProxy(m_bus.connection(), kIwdBusName, sdbus::ObjectPath{m_deviceNames.begin()->first});
    m_connectProxy->callMethodAsync("ConnectHiddenNetwork")
        .onInterface(kStationInterface)
        .withArguments(ssid)
        .uponReplyInvoke([this, ssid](std::optional<sdbus::Error> error) {
          m_pendingPsk.reset();
          if (error) {
            kLog.warn("ConnectHiddenNetwork failed for {}: {}", Private{ssid}, error->what());
          }
          refresh();
        });
    return true;
  } catch (const sdbus::Error& e) {
    m_pendingPsk.reset();
    kLog.warn("ConnectHiddenNetwork dispatch failed for {}: {}", Private{ssid}, e.what());
    return false;
  }
}

void IwdService::setWirelessEnabled(bool enabled, WirelessEnabledCompletion onComplete) {
  if (!m_ownerAvailable) {
    if (onComplete) {
      onComplete(false);
    }
    return;
  }

  std::vector<std::string> names;
  std::vector<std::string> paths;
  for (const auto& [path, name] : m_deviceNames) {
    names.push_back(name);
    paths.push_back(path);
  }
  const bool radioChanged = m_radioSwitch(names, !enabled);
  m_wirelessWrites.start(
      m_bus.connection(), kIwdBusName, paths, radioChanged,
      [enabled](sdbus::IProxy& proxy, standalone_wireless::Writes::Reply reply) {
        proxy.setPropertyAsync("Powered").onInterface(kDeviceInterface).toValue(enabled).uponReplyInvoke(std::move(reply));
      },
      [this, done = std::move(onComplete)](bool success) {
        if (m_ownerAvailable) {
          refresh();
        }
        if (done) {
          done(success);
        }
      }
  );
}

void IwdService::disconnect() {
  for (const auto& [stationPath, ifname] : m_deviceNames) {
    (void)ifname;
    callOnObject(stationPath, kStationInterface, "Disconnect");
  }
  refresh();
}

void IwdService::forgetSsid(const std::string& ssid) {
  const auto it = m_knownNetworks.find(ssid);
  if (it == m_knownNetworks.end()) {
    return;
  }
  callOnObject(it->second, kKnownNetworkInterface, "Forget");
  m_knownNetworks.erase(it);
  refresh();
}

bool IwdService::hasSavedConnection(const std::string& ssid) const { return m_knownNetworks.contains(ssid); }

void IwdService::requestConnectionDetails(ConnectionDetailsCallback callback) {
  if (!callback) {
    return;
  }
  std::string devicePath;
  if (m_state.kind == NetworkConnectivity::Wireless && m_state.connected) {
    for (const auto& [path, name] : m_deviceNames) {
      if (name == m_state.interfaceName) {
        devicePath = path;
        break;
      }
    }
  }
  if (devicePath.empty()) {
    callback(std::nullopt);
    return;
  }

  auto gather = std::make_shared<network_dbus::DetailsGather>();
  gather->callback = std::move(callback);
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  const auto read = [this, lifetimeToken, gather](
                        const std::string& path, const char* interface,
                        std::function<void(const network_dbus::PropertyMap&)> apply
                    ) {
    network_dbus::gatherProperties(m_bus, kIwdBusName, lifetimeToken, gather, path, interface, std::move(apply));
  };

  read(devicePath, kDeviceInterface, [gather](const network_dbus::PropertyMap& props) {
    if (const auto address = network_dbus::propertyAs<std::string>(props, "Address")) {
      gather->details.macAddress = *address;
    }
  });

  const auto network = std::ranges::find_if(m_accessPoints, [&](const AccessPointInfo& ap) {
    return ap.active && ap.ssid == m_state.ssid;
  });
  if (network != m_accessPoints.end()) {
    read(network->path, kNetworkInterface, [gather](const network_dbus::PropertyMap& props) {
      const auto type = network_dbus::propertyAs<std::string>(props, "Type").value_or("");
      if (type == "open" || type == "psk" || type == "wep") {
        gather->details.security = type;
      } else if (type == "8021x") {
        gather->details.security = "wpa-eap";
      }
    });
  }

  if (const auto known = m_knownNetworks.find(m_state.ssid); known != m_knownNetworks.end()) {
    read(known->second, kKnownNetworkInterface, [gather](const network_dbus::PropertyMap& props) {
      if (const auto autoconnect = network_dbus::propertyAs<bool>(props, "AutoConnect")) {
        gather->details.autoconnect = *autoconnect;
      }
    });
  }

  ++gather->pending;
  try {
    std::shared_ptr<sdbus::IProxy> proxy =
        sdbus::createProxy(m_bus.connection(), kIwdBusName, sdbus::ObjectPath{devicePath});
    proxy->callMethodAsync("GetDiagnostics")
        .onInterface(kStationDiagnosticInterface)
        .uponReplyInvoke([lifetimeToken, gather, proxy](std::optional<sdbus::Error> error, VariantMap diagnostics) {
          if (lifetimeToken.expired()) {
            return;
          }
          if (error) {
            kLog.debug("GetDiagnostics for details failed: {}", error->what());
          } else {
            if (const auto mhz = network_dbus::propertyAs<std::uint32_t>(diagnostics, "Frequency"); mhz && *mhz != 0U) {
              gather->details.frequencyMhz = *mhz;
            }
            // TxBitrate is in units of 100 kbit/s.
            if (const auto rate = network_dbus::propertyAs<std::uint32_t>(diagnostics, "TxBitrate");
                rate && *rate >= 10U) {
              gather->details.linkSpeedMbps = *rate / 10U;
            }
          }
          gather->release();
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("GetDiagnostics for details dispatch failed: {}", e.what());
    gather->release();
  }
  gather->release();
}

bool IwdService::setAutoconnect(const std::string& ssid, bool enabled, AutoconnectCompletion onComplete) {
  const auto known = m_knownNetworks.find(ssid);
  if (known == m_knownNetworks.end()) {
    return false;
  }
  try {
    std::shared_ptr<sdbus::IProxy> proxy =
        sdbus::createProxy(m_bus.connection(), kIwdBusName, sdbus::ObjectPath{known->second});
    const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
    proxy->setPropertyAsync("AutoConnect")
        .onInterface(kKnownNetworkInterface)
        .toValue(enabled)
        .uponReplyInvoke([lifetimeToken, proxy, ssid, onComplete = std::move(onComplete)](
                             std::optional<sdbus::Error> error
                         ) {
          if (error) {
            kLog.warn("setting AutoConnect failed for {}: {}", Private{ssid}, error->what());
          }
          if (!lifetimeToken.expired() && onComplete) {
            onComplete(!error.has_value());
          }
        });
    return true;
  } catch (const sdbus::Error& e) {
    kLog.warn("setting AutoConnect dispatch failed for {}: {}", Private{ssid}, e.what());
    return false;
  }
}

void IwdService::emitChangedIfNeeded(NetworkState next) {
  const bool firstSnapshot = !m_hasStateSnapshot;
  const bool stateChanged = next != m_state;
  m_state = std::move(next);
  m_hasStateSnapshot = true;
  if ((firstSnapshot || stateChanged) && m_changeCallback) {
    m_changeCallback(m_state, NetworkChangeOrigin::External);
  }
}
