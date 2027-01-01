#pragma once

#include "core/poll_source.h"
#include "dbus/name_owner_watch.h"

#include <cstdint>
#include <memory>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <utility>
#include <vector>

// The shell's one connection to the accessibility bus, for everything that reads other apps through it. While a client
// is attached it keeps org.a11y.Status IsEnabled on; with none it holds no connection and no watch.
class AccessibilityBus final : public PollSource {
public:
  class Client {
  public:
    // A connection is up. It may go and come again.
    virtual void accessibilityConnected(sdbus::IConnection& bus) = 0;
    // The registry of that connection (re)started and knows no listener yet.
    virtual void accessibilityRegistryStarted() {}
    // The connection goes away: drop every proxy and match on it.
    virtual void accessibilityDisconnected() = 0;

  protected:
    ~Client() = default;
  };

  AccessibilityBus() = default;
  ~AccessibilityBus() override = default;
  AccessibilityBus(const AccessibilityBus&) = delete;
  AccessibilityBus& operator=(const AccessibilityBus&) = delete;

  void attach(sdbus::IConnection& sessionBus, Client& client);
  // The client has dropped its own proxies and matches.
  void detach(Client& client);

  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  void open(sdbus::IConnection& sessionBus);
  void start();
  void disconnect();
  void stop();
  void enableAccessibility();
  void connect(const std::string& address);
  void listen();
  void registryStarted();
  // Finds out whether anyone else listens to the accessibility bus.
  void queryListeners();

  std::vector<Client*> m_clients;
  // Replies of an earlier connection are dropped.
  std::uint64_t m_generation = 0;
  // This owner turned org.a11y.Status IsEnabled on, so it turns it off again unless m_shared.
  bool m_enabledHere = false;
  // Another listener, such as a screen reader, is registered.
  bool m_shared = false;
  bool m_registryStarted = false;
  std::unique_ptr<sdbus::IProxy> m_status;
  NameOwnerWatch m_busWatch;
  std::unique_ptr<sdbus::IConnection> m_connection;
  NameOwnerWatch m_registryWatch;
  std::unique_ptr<sdbus::IProxy> m_registry;
  sdbus::Slot m_registryMatch;
};

// Keeps accessibility on while another process reads the apps through it.
class AccessibilityHold final : public AccessibilityBus::Client {
public:
  explicit AccessibilityHold(AccessibilityBus& bus) : m_bus(bus) {}
  ~AccessibilityHold() { release(); }
  AccessibilityHold(const AccessibilityHold&) = delete;
  AccessibilityHold& operator=(const AccessibilityHold&) = delete;

  void hold(sdbus::IConnection& sessionBus) {
    if (!std::exchange(m_held, true)) {
      m_bus.attach(sessionBus, *this);
    }
  }
  void release() {
    if (std::exchange(m_held, false)) {
      m_bus.detach(*this);
    }
  }

  void accessibilityConnected(sdbus::IConnection& /*bus*/) override {}
  void accessibilityDisconnected() override {}

private:
  AccessibilityBus& m_bus;
  bool m_held = false;
};
