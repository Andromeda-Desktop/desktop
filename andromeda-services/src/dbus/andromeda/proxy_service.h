#pragma once

#include "dbus/name_owner_watch.h"
#include "security/secure_buffer.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
}

enum class ProxyKind : std::uint8_t { Http, Https, Socks5, SetupFile, Direct };
enum class ProxyState : std::uint8_t { Off, Waiting, InUse, Failing };
enum class ProxyReason : std::uint8_t { None, NoAnswer, WrongPassword, NeedsPassword, WindowsSignIn, SetupFile };

// One proxy as org.andromeda.Proxy1 describes it.
struct ProxyEntry {
  std::string id;
  std::string name;
  // host:port, or a setup file's link.
  std::string address;
  ProxyKind kind = ProxyKind::Http;
  std::vector<std::string> networks; // NetworkManager connection UUIDs; empty is every network.
  std::vector<std::string> direct;
  std::string user;
  bool on = false;
  ProxyState state = ProxyState::Off;
  ProxyReason reason = ProxyReason::None;
  // A proxy that the setup file named and that wants the password; empty when none.
  std::string asks;

  bool operator==(const ProxyEntry&) const = default;
};

struct ProxyList {
  std::vector<ProxyEntry> proxies;
  // The saved list could not be read and was kept aside.
  bool unreadable = false;
  // The relay's own address, empty until the session has a proxy.
  std::string address;
  // A proxy that another program set in the environment.
  std::string foreignProxy;
  // One that is in GNOME's setting only.
  std::string foreignGnomeProxy;

  bool operator==(const ProxyList&) const = default;
};

struct ProxyCheck {
  ProxyKind kind = ProxyKind::Http;
  bool answers = false;
  ProxyReason reason = ProxyReason::None;
  bool wantsPassword = false;
};

struct ProxyError {
  // The service refused what was given and `message` says why.
  bool invalid = false;
  std::string message;
};

// The keys of Add and Change that are given.
struct ProxyFields {
  std::optional<std::string> name;
  std::optional<std::string> address;
  std::optional<std::vector<std::string>> networks;
  std::optional<std::vector<std::string>> direct;
  std::optional<std::string> user;
  // Travels inside `address`, and only with one.
  security::SecureBuffer password;
};

class ProxyService {
public:
  using Done = std::function<void(std::optional<ProxyError>)>;
  using Checked = std::function<void(std::expected<ProxyCheck, ProxyError>)>;

  virtual ~ProxyService() = default;

  // Empty while the service is missing or has not answered.
  [[nodiscard]] virtual const std::optional<ProxyList>& list() const = 0;
  virtual void setChangeCallback(std::function<void()> callback) = 0;
  // Reads everything again, which starts the service when it does not run.
  virtual void refresh() = 0;
  virtual void add(ProxyFields fields, Done done) = 0;
  virtual void change(const std::string& id, ProxyFields fields, Done done) = 0;
  virtual void remove(const std::string& id, Done done) = 0;
  virtual void setSwitch(const std::string& id, bool on, Done done) = 0;
  // `host` is what the user was shown as the receiver of the password; empty with an empty password.
  virtual void setPassword(
      const std::string& id, const std::string& user, security::SecureBuffer password, const std::string& host,
      Done done
  ) = 0;
  virtual void check(std::string address, Checked done) = 0;
};

class ProxyBusService final : public ProxyService {
public:
  explicit ProxyBusService(SessionBus& bus);
  ~ProxyBusService() override;

  [[nodiscard]] const std::optional<ProxyList>& list() const override { return m_list; }
  void setChangeCallback(std::function<void()> callback) override { m_onChange = std::move(callback); }
  void refresh() override;
  void add(ProxyFields fields, Done done) override;
  void change(const std::string& id, ProxyFields fields, Done done) override;
  void remove(const std::string& id, Done done) override;
  void setSwitch(const std::string& id, bool on, Done done) override;
  void setPassword(
      const std::string& id, const std::string& user, security::SecureBuffer password, const std::string& host,
      Done done
  ) override;
  void check(std::string address, Checked done) override;

private:
  void set(std::optional<ProxyList> list);
  // Calls `method`; `done` gets the error, or nothing. The message holds the arguments when this returns.
  template <typename... In> void send(const char* method, Done done, const In&... args);

  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  std::optional<ProxyList> m_list;
  std::function<void()> m_onChange;
  // Counts owners that left, so a late reply of one is dropped.
  std::uint64_t m_generation = 0;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
