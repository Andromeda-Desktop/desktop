#pragma once

#include "core/timer_manager.h"
#include "dbus/network/nm_profile.h"
#include "dbus/network/vpn_setup.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class NmVpnActivation;
class SystemBus;

namespace sdbus {
  class IProxy;
}

// VpnSetup over NetworkManager. Reads and the trial go to NetworkManager; every write to a saved profile goes through
// org.andromeda.System1, like the other network writes.
class NmVpnSetup final : public VpnSetup {
public:
  struct Hooks {
    std::function<bool()> online; // This computer is connected to a network.
    // The saved profiles changed.
    std::function<void()> changed;
    std::function<const std::vector<VpnConnectionInfo>&()> connections;
    // Bytes that arrived through a WireGuard interface; nullopt when it does not exist. It counts only what passed
    // the keys, so any byte is an answer from the server.
    std::function<std::optional<std::uint64_t>(const std::string& interfaceName)> received = receivedBytes;
  };

  NmVpnSetup(SystemBus& bus, NmVpnActivation& activation, Hooks hooks);
  ~NmVpnSetup() override;

  void checkAndAdd(const VpnDraft& draft, CheckCallbacks callbacks) override;
  void cancelCheck() override;
  void addUnchecked(const VpnDraft& draft, Done done, std::function<void()> ruleNotSaved) override;
  void remove(const std::string& path, Done done) override;
  void change(const std::string& path, const VpnChange& change, Done done) override;
  void requestDetails(const std::string& path, std::function<void(std::optional<VpnDetails>)> done) override;

  // The profile a running check holds in NetworkManager's memory; empty when there is none.
  [[nodiscard]] std::string uncheckedProfile() const;

  [[nodiscard]] static std::optional<std::uint64_t> receivedBytes(const std::string& interfaceName);

private:
  struct Check;

  // The check with this id still runs: a late answer to an earlier one must not touch it.
  [[nodiscard]] bool checking(std::uint64_t id) const;
  void beginStep(VpnCheckStep step);
  void connect();
  void onTrialEnded(std::optional<VpnFailureKind> failure);
  void awaitAnswer();
  void failCheck(VpnFailureKind kind);
  void keep();
  void write(const char* method, const std::string& path, const nm_profile::Settings& settings, Done done);
  void deleteProfile(const std::string& path, Done done);
  void readSettings(const std::string& path, std::function<void(std::optional<nm_profile::Settings>)> done);
  // `done` while this object lives.
  [[nodiscard]] Done guarded(Done done) const;
  [[nodiscard]] nm_profile::Settings settingsFor(const VpnDraft& draft) const;

  SystemBus& m_bus;
  NmVpnActivation& m_activation;
  Hooks m_hooks;
  std::string m_login;
  std::unique_ptr<Check> m_check;
  std::uint64_t m_lastCheck = 0;
  Timer m_answerTimer;
  std::shared_ptr<int> m_alive;
};
