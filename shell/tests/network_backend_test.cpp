#include "dbus/network/network_backend.h"
#include "dbus/service_notice.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <memory>
#include <optional>
#include <random>
#include <string>

namespace {

  int g_liveStandalones = 0;

  class FakeService final : public INetworkService {
  public:
    FakeService(std::string name, bool standalone) : m_standalone(standalone) {
      m_state.ssid = std::move(name);
      if (m_standalone) {
        ++g_liveStandalones;
      }
    }
    ~FakeService() override {
      if (m_standalone) {
        --g_liveStandalones;
      }
    }

    void emitChange() {
      if (m_callback) {
        m_callback(m_state, NetworkChangeOrigin::External);
      }
    }

    void setChangeCallback(ChangeCallback callback) override { m_callback = std::move(callback); }
    void refresh() override {}
    [[nodiscard]] const NetworkState& state() const noexcept override { return m_state; }
    [[nodiscard]] bool hasStateSnapshot() const noexcept override { return true; }
    [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_aps; }
    [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override { return m_vpns; }
    [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return m_saved; }
    void requestScan() override {}
    bool activateAccessPoint(const AccessPointInfo& /*ap*/) override { return false; }
    bool activateAccessPoint(const AccessPointInfo& /*ap*/, const std::string& /*psk*/) override { return false; }
    bool activateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    bool deactivateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    void setWirelessEnabled(bool /*enabled*/, WirelessEnabledCompletion onComplete) override {
      completion = std::move(onComplete);
    }
    WirelessEnabledCompletion completion;
    void disconnect() override {}
    void forgetSsid(const std::string& /*ssid*/) override {}
    [[nodiscard]] bool hasSavedConnection(const std::string& /*ssid*/) const override { return false; }
    void requestConnectionDetails(ConnectionDetailsCallback callback) override { callback(std::nullopt); }
    [[nodiscard]] bool supportsAutoconnect() const noexcept override { return false; }
    bool setAutoconnect(const std::string& /*ssid*/, bool /*enabled*/, AutoconnectCompletion /*onComplete*/) override {
      return false;
    }

  private:
    bool m_standalone;
    NetworkState m_state;
    std::vector<AccessPointInfo> m_aps;
    std::vector<VpnConnectionInfo> m_vpns;
    std::vector<SavedNetwork> m_saved;
    ChangeCallback m_callback;
  };

} // namespace

TEST_MAIN(network_backend) {
  {
    auto nm = std::make_unique<FakeService>("nm", false);
    auto* manager = nm.get();
    FakeService* standalone = nullptr;
    NetworkBackend backend(std::move(nm), [&] {
      auto service = std::make_unique<FakeService>("wpa", true);
      standalone = service.get();
      return service;
    });
    backend.setNetworkManagerOwned(true);
    int changes = 0;
    int notices = 0;
    int replies = 0;
    backend.setChangeCallback([&](const NetworkState& state, NetworkChangeOrigin) {
      TEST_CHECK(state.ssid == backend.state().ssid);
      ++changes;
    });
    service_notice::setSink([&](service_notice::Level level, std::string, std::string, std::string, NoticeTarget) {
      TEST_CHECK(level == service_notice::Level::Error);
      ++notices;
    });
    backend.setWirelessEnabled(false, [&](bool ok) {
      TEST_CHECK(!ok);
      ++replies;
    });
    TEST_CHECK(manager->completion && changes == 1 && replies == 0);
    manager->completion(false);
    TEST_CHECK(changes == 2 && replies == 1 && notices == 0);
    backend.setNetworkManagerOwned(false);
    backend.setWirelessEnabled(true);
    TEST_CHECK(standalone && standalone->completion && changes == 4);
    TEST_CHECK(backend.wirelessWanted() && !backend.state().wirelessEnabled);
    standalone->completion(false);
    TEST_CHECK(changes == 5 && notices == 1 && !backend.wirelessWanted());
    backend.setWirelessEnabled(true);
    standalone->completion(true);
    TEST_CHECK(changes == 6 && notices == 1 && backend.wirelessWanted());

    backend.setWirelessEnabled(false, [&](bool ok) {
      TEST_CHECK(!ok);
      ++replies;
    });
    auto stale = std::move(standalone->completion);
    backend.setWirelessEnabled(true, [&](bool ok) {
      TEST_CHECK(ok);
      ++replies;
    });
    TEST_CHECK(replies == 2);
    stale(false);
    TEST_CHECK(replies == 2 && changes == 8 && notices == 1);
    standalone->completion(true);
    TEST_CHECK(replies == 3 && changes == 8 && notices == 1);
    service_notice::setSink({});
  }
  // Random event sequences against the model: the shown service is NetworkManager exactly while its name has an
  // owner, one standalone service lives exactly while it is shown, and only the shown service reaches the callback.
  for (unsigned seed = 1; seed <= 200; ++seed) {
    std::mt19937 rng(seed);
    auto nmOwned = std::optional<bool>{};
    bool standaloneOnBus = false;
    FakeService* standalone = nullptr;

    auto nmService = std::make_unique<FakeService>("nm", false);
    FakeService* nm = nmService.get();
    NetworkBackend backend(std::move(nmService), [&]() -> std::unique_ptr<INetworkService> {
      if (!standaloneOnBus) {
        return nullptr;
      }
      auto service = std::make_unique<FakeService>("wpa", true);
      standalone = service.get();
      return service;
    });
    std::string lastEmitted;
    int emits = 0;
    backend.setChangeCallback([&](const NetworkState& state, NetworkChangeOrigin /*origin*/) {
      lastEmitted = state.ssid;
      ++emits;
    });

    for (int step = 0; step < 60; ++step) {
      const int before = emits;
      switch (rng() % 5) {
      case 0:
        nmOwned = true;
        backend.setNetworkManagerOwned(true);
        break;
      case 1:
        nmOwned = false;
        backend.setNetworkManagerOwned(false);
        break;
      case 2:
        standaloneOnBus = !standaloneOnBus;
        if (standaloneOnBus) {
          backend.standaloneAppeared();
          TEST_CHECK(backend.active() != NetworkBackend::Active::None);
        }
        break;
      case 3:
        nm->emitChange();
        TEST_CHECK((emits > before) == (backend.active() != NetworkBackend::Active::Standalone));
        break;
      default:
        if (g_liveStandalones == 1) {
          standalone->emitChange();
          TEST_CHECK(emits > before);
        }
        break;
      }

      using Active = NetworkBackend::Active;
      if (!nmOwned.has_value()) {
        TEST_CHECK(backend.active() == Active::Pending);
      } else if (*nmOwned) {
        TEST_CHECK(backend.active() == Active::NetworkManager);
      } else {
        TEST_CHECK(backend.active() == Active::Standalone || backend.active() == Active::None);
      }
      TEST_CHECK(g_liveStandalones == (backend.active() == Active::Standalone ? 1 : 0));
      TEST_CHECK(backend.state().ssid == (backend.active() == Active::Standalone ? "wpa" : "nm"));
      if (emits > before) {
        TEST_CHECK(lastEmitted == backend.state().ssid);
      }
    }
  }
  TEST_CHECK(g_liveStandalones == 0);
  return 0;
}
