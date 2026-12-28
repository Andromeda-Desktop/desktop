#pragma once

#include "core/requested.h"
#include "core/timer_manager.h"
#include "dbus/network/hotspot_clients.h"
#include "dbus/network/hotspot_state.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class SystemBus;

namespace sdbus {
  class IProxy;
}

// A Wi-Fi hotspot through NetworkManager: activates the first access-point-mode profile (GNOME's "Hotspot" counts),
// creating one with a shared IPv4 network and a random WPA2 key when none exists. Every D-Bus call is async.
// When the card can run an access point beside the connected Wi-Fi client, System1 adds an interface for it and
// a volatile copy of the profile runs there on the client's channel.
class NmHotspot {
public:
  explicit NmHotspot(SystemBus& bus);
  ~NmHotspot();

  NmHotspot(const NmHotspot&) = delete;
  NmHotspot& operator=(const NmHotspot&) = delete;

  // Cached; never blocks. NetworkManager's ActiveConnections signal refreshes it.
  [[nodiscard]] HotspotState state() const noexcept { return m_machine.state(); }
  // The requested state while a request is in flight, else the real one.
  [[nodiscard]] bool active() const noexcept {
    return m_wish.value(state() == HotspotState::On || state() == HotspotState::Activating);
  }
  // Also true until the first plan reply, so no request takes the wrong path.
  [[nodiscard]] bool pending() const noexcept {
    return state() == HotspotState::Activating || state() == HotspotState::Deactivating || !m_machine.planKnown()
           || m_passwordBusy;
  }
  // The last failed request's message; cleared by the next request or an observed change.
  [[nodiscard]] const std::string& lastError() const noexcept { return m_machine.error(); }
  // The target of the last request; Try Again passes it to setEnabled.
  [[nodiscard]] bool requestedOn() const noexcept { return m_machine.requestedOn(); }
  // Turning the hotspot on now drops the connected Wi-Fi client.
  [[nodiscard]] bool turnsOffWifi() const noexcept { return m_plan.kind == ClientPlan::Kind::TurnsOffClient; }
  // While another call is out, the request waits for it and is sent then; the newest one wins.
  void setEnabled(bool enabled);
  // Runs after every state, error or details change.
  void setChangeCallback(std::function<void()> callback) { m_onChange = std::move(callback); }

  // The network name and key of the running hotspot as of the last refreshDetails(); empty `psk`: NetworkManager did
  // not give the key. Unset unless the hotspot is On.
  struct Credentials {
    std::string ssid;
    std::string psk;

    bool operator==(const Credentials&) const = default;
  };
  [[nodiscard]] const std::optional<Credentials>& credentials() const noexcept { return m_credentials; }
  // The devices on the running hotspot as of the last refreshDetails(); empty unless the hotspot is On.
  [[nodiscard]] const std::vector<hotspot_clients::Client>& clients() const noexcept { return m_clients; }
  // Reads the credentials (async) and the connected devices (now) of the running hotspot and runs the change callback
  // when either changed. The owner calls it while a page shows them: nothing polls. Does nothing unless the hotspot
  // is On; after a restart (state changes) it must be called again.
  void refreshDetails();
  // Gives the hotspot's saved profile a new random key and, while the hotspot is On, restarts it with the new key.
  // `done` runs once the key is saved (the restart then still runs) with the failure message, if any. Returns false
  // while a request is in flight or a key change is running.
  bool regeneratePassword(std::function<void(std::optional<std::string> error)> done = {});

private:
  // How a hotspot starts now. TurnsOffClient: the connected Wi-Fi client drops (no second interface on its card,
  // or a 6 GHz client). BesideClient: on a new access-point interface on the client's channel.
  struct ClientPlan {
    enum class Kind : std::uint8_t { NoClient, TurnsOffClient, BesideClient };
    Kind kind = Kind::NoClient;
    std::string client;
    HotspotChannel channel;
  };

  // The access-point interface of the current beside-the-client request, or of an adopted one, and its
  // NetworkManager device. Channel 0: not known (adopted).
  struct ApRun {
    std::string client;
    HotspotChannel channel;
    std::string interface;
    std::string device;
  };

  // Drops the details of a hotspot that is not On, then runs the change callback.
  void notify(bool changed);
  // Notifies, then starts the work the machine's last transition asks for.
  void advance(bool changed);
  // Turns the hotspot on again once a restart for a new key has switched it off.
  void resumeRestart();
  // Sends the user's wish once no call is out, or ends it when it is reached or its call was refused.
  void followWish();
  // False when the machine takes no such request now.
  bool send(bool enabled);
  void clearDetails();
  void refreshClients();
  void run(HotspotWork work);
  void startQuery();
  void startPlan();
  void setPlan(ClientPlan plan);
  // Watches a Wi-Fi device's ActiveAccessPoint, also while it has none, and that access point's Frequency; a change
  // queries the plan.
  void watchClient(const std::string& device, const std::string& ap);
  // Restarts a hotspot beside the client on the plan's channel when the client roamed to another one.
  void followClientChannel();
  void startActivate();
  void finishActivate(std::optional<std::string> error, const std::string& active);
  void startDeactivate();
  void startCreateInterface();
  void startAwaitDevice();
  void checkApDevice();
  void startActivateOnInterface();
  void startRemoveInterface();
  void watchActive(const std::string& path);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_nm;
  // Shared: async replies keep it alive.
  std::shared_ptr<sdbus::IProxy> m_system1;
  ClientPlan m_plan;
  // Drops plan replies that a newer plan query replaced.
  std::uint64_t m_planToken = 0;
  ApRun m_ap;
  std::unique_ptr<sdbus::IProxy> m_clientDeviceWatch;
  std::unique_ptr<sdbus::IProxy> m_clientApWatch;
  // The hotspot's active connection from the last query; empty when none.
  std::string m_activePath;
  // The network interface the active hotspot runs on; empty unless it is activated.
  std::string m_activeInterface;
  std::optional<Credentials> m_credentials;
  std::vector<hotspot_clients::Client> m_clients;
  // Drops credential replies that a newer refresh or a stop of the hotspot replaced.
  std::uint64_t m_detailsToken = 0;
  Requested<bool> m_wish; // never accepted, so never timed out: the state machine ends it
  bool m_wishSent = false; // the call that reaches m_wish is out or has ended
  // A new key is being saved: a request waits for it.
  bool m_passwordBusy = false;
  // The hotspot is switching off to come back with the new key.
  bool m_restartPending = false;
  std::unique_ptr<sdbus::IProxy> m_apDeviceWatch;
  Timer m_deviceTimeout;
  Timer m_queryRetry;
  // The activated connection; its StateChanged signal ends the Activating state.
  std::unique_ptr<sdbus::IProxy> m_activeWatch;
  // NM's reason from the last StateChanged to Deactivated of the watched connection.
  std::string m_failReason;
  HotspotMachine m_machine;
  std::function<void()> m_onChange;
  std::shared_ptr<int> m_lifetime = std::make_shared<int>(0);
};
