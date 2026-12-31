// The search behind an open list of networks: it repeats by itself, asks again when a request started nothing, and
// leaves a running scan and a join alone.
#include "dbus/network/wifi_search.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace {

  class FakeService final : public INetworkService {
  public:
    NetworkState now{.wirelessEnabled = true};
    int scans = 0;

    void setChangeCallback(ChangeCallback /*callback*/) override {}
    void refresh() override {}
    [[nodiscard]] const NetworkState& state() const noexcept override { return now; }
    [[nodiscard]] bool hasStateSnapshot() const noexcept override { return true; }
    [[nodiscard]] const std::vector<AccessPointInfo>& accessPoints() const noexcept override { return m_aps; }
    [[nodiscard]] const std::vector<VpnConnectionInfo>& vpnConnections() const noexcept override { return m_vpns; }
    [[nodiscard]] const std::vector<SavedNetwork>& savedNetworks() const noexcept override { return m_saved; }
    void requestScan() override { ++scans; }
    bool activateAccessPoint(const AccessPointInfo& /*ap*/) override { return false; }
    bool activateAccessPoint(const AccessPointInfo& /*ap*/, const std::string& /*psk*/) override { return false; }
    bool activateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    bool deactivateVpnConnection(const VpnConnectionInfo& /*vpn*/) override { return false; }
    void setWirelessEnabled(bool /*enabled*/, WirelessEnabledCompletion onComplete) override {
      (void)onComplete;
    }
    void disconnect() override {}
    void forgetSsid(const std::string& /*ssid*/) override {}
    [[nodiscard]] bool hasSavedConnection(const std::string& /*ssid*/) const override { return false; }
    void requestConnectionDetails(ConnectionDetailsCallback callback) override { callback(std::nullopt); }
    [[nodiscard]] bool supportsAutoconnect() const noexcept override { return false; }
    bool setAutoconnect(const std::string& /*ssid*/, bool /*enabled*/, AutoconnectCompletion /*onComplete*/) override {
      return false;
    }

  private:
    std::vector<AccessPointInfo> m_aps;
    std::vector<VpnConnectionInfo> m_vpns;
    std::vector<SavedNetwork> m_saved;
  };

  void tick(WifiSearch& search, int seconds) {
    for (int i = 0; i < seconds; ++i) {
      search.tick();
    }
  }

} // namespace

TEST_MAIN(wifi_search) {
  FakeService network;
  WifiSearch search;
  search.start(&network);
  TEST_CHECK(network.scans == 1);
  search.start(&network);
  TEST_CHECK(network.scans == 1);

  tick(search, WifiSearch::kRetryTicks + 1); // refused: nothing scans
  TEST_CHECK(network.scans == 2);

  network.now.scanning = true;
  tick(search, 60);
  TEST_CHECK(network.scans == 2);
  network.now.scanning = false;
  tick(search, WifiSearch::kRestTicks);
  TEST_CHECK(network.scans == 2);
  tick(search, 1);
  TEST_CHECK(network.scans == 3);

  network.now.resolving = true;
  tick(search, 60);
  TEST_CHECK(network.scans == 3);
  network.now.resolving = false;

  network.now.wirelessEnabled = false;
  tick(search, 60);
  TEST_CHECK(network.scans == 3);
  network.now.wirelessEnabled = true;
  tick(search, 1);
  TEST_CHECK(network.scans == 4);

  search.stop();
  tick(search, 60);
  TEST_CHECK(network.scans == 4);
  return EXIT_SUCCESS;
}
