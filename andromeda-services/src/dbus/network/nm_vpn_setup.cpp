#include "dbus/network/nm_vpn_setup.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "dbus/network/nm_vpn_activation.h"
#include "dbus/network/nm_vpn_settings.h"
#include "dbus/network/vpn_notes.h"
#include "dbus/network/wireguard_config.h"
#include "dbus/system_bus.h"
#include "protocols/bus_names.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <netdb.h>
#include <netinet/in.h>
#include <pwd.h>
#include <sdbus-c++/sdbus-c++.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {

  constexpr Logger kLog("network");

  const sdbus::ServiceName kNmBusName{"org.freedesktop.NetworkManager"};
  constexpr auto kConnectionInterface = "org.freedesktop.NetworkManager.Settings.Connection";
  const sdbus::ServiceName kSystem1BusName{busname::kSystem1};
  const sdbus::ObjectPath kSystem1NetworkPath{"/org/andromeda/System1/Network"};
  constexpr auto kSystem1NetworkInterface = "org.andromeda.System1.Network";
  constexpr std::uint32_t kUpdateToDisk = 0x1; // NMSettingsUpdate2Flags

  using Options = std::map<std::string, sdbus::Variant>;

  // WireGuard sends its handshake again every 5 s; a server that answers does so on the first or second one.
  constexpr auto kAnswerTimeout = std::chrono::seconds(12);
  constexpr auto kAnswerPoll = std::chrono::milliseconds(250);
  constexpr int kPokesEvery = 8; // polls

  std::string loginName() {
    const passwd* user = ::getpwuid(::getuid());
    return user != nullptr ? user->pw_name : std::string{};
  }

  std::vector<std::string> serverHosts(const VpnDraft& draft) {
    std::vector<std::string> endpoints;
    if (const auto* config = std::get_if<wireguard_config::Config>(&draft.config)) {
      std::ranges::transform(config->peers, std::back_inserter(endpoints), &wireguard_config::Peer::endpoint);
    } else {
      endpoints = std::get<OpenVpnDraft>(draft.config).servers;
    }
    std::vector<std::string> hosts;
    for (const std::string& endpoint : endpoints) {
      if (auto parts = wireguard_config::splitEndpoint(endpoint)) {
        hosts.push_back(std::move(parts->host));
      }
    }
    return hosts;
  }

  enum class Lookup : std::uint8_t { Found, NotFound, NoResolver };

  // Found when one of the names has an address. Blocks.
  Lookup lookUp(const std::vector<std::string>& hosts) {
    Lookup result = Lookup::NotFound;
    for (const std::string& host : hosts) {
      addrinfo hints{};
      hints.ai_socktype = SOCK_DGRAM;
      addrinfo* found = nullptr;
      const int error = ::getaddrinfo(host.c_str(), nullptr, &hints, &found);
      if (error == 0) {
        ::freeaddrinfo(found);
        return Lookup::Found;
      }
      if (error == EAI_AGAIN || error == EAI_SYSTEM) {
        result = Lookup::NoResolver;
      }
    }
    return result;
  }

  // The rule that a new VPN brings along, once it is saved.
  void keepRule(const VpnDraft& draft, std::weak_ptr<int> alive, std::function<void()> notSaved) {
    if (draft.turnOn == VpnTurnOn::Never) {
      return;
    }
    vpn_notes::Notes notes = vpn_notes::read(draft.uuid);
    notes.turnOn = draft.turnOn;
    vpn_notes::write(draft.uuid, notes, [alive = std::move(alive), notSaved = std::move(notSaved)](bool written) {
      if (written) {
        return;
      }
      kLog.warn("vpn saved without its rule to turn on by itself");
      if (!alive.expired() && notSaved) {
        notSaved();
      }
    });
  }

  // One byte into the VPN, to an address it takes, so that WireGuard starts its handshake: it stays silent until
  // there is something to send. Port 9 discards it.
  void poke(const std::string& interfaceName, const wireguard_config::Config& config) {
    for (const auto& peer : config.peers) {
      if (peer.endpoint.empty() || peer.allowedIps.empty()) {
        continue;
      }
      const auto& range = peer.allowedIps.front();
      // 192.0.2.1 and 2001:db8::1 are set aside for documents: nobody has them.
      const std::string target = range.prefix != 0 ? range.address : (range.v6 ? "2001:db8::1" : "192.0.2.1");
      addrinfo hints{};
      hints.ai_socktype = SOCK_DGRAM;
      hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
      addrinfo* address = nullptr;
      if (::getaddrinfo(target.c_str(), "9", &hints, &address) != 0) {
        continue;
      }
      const int fd = ::socket(address->ai_family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
      if (fd >= 0) {
        if (::setsockopt(
                fd, SOL_SOCKET, SO_BINDTODEVICE, interfaceName.c_str(), static_cast<socklen_t>(interfaceName.size())
            )
            == 0) {
          (void)::sendto(fd, "", 1, MSG_NOSIGNAL, address->ai_addr, address->ai_addrlen);
        }
        ::close(fd);
      }
      ::freeaddrinfo(address);
    }
  }

} // namespace

struct NmVpnSetup::Check {
  std::uint64_t id = 0;
  VpnDraft draft;
  CheckCallbacks callbacks;
  VpnCheckStep step = VpnCheckStep::FindingServer;
  std::string interfaceName; // WireGuard's
  std::string profilePath;   // The unsaved profile, once NetworkManager has it.
  std::uint64_t receivedBefore = 0;
  int polls = 0;
};

NmVpnSetup::NmVpnSetup(SystemBus& bus, NmVpnActivation& activation, Hooks hooks)
    : m_bus(bus), m_activation(activation), m_hooks(std::move(hooks)), m_login(loginName()),
      m_alive(std::make_shared<int>(0)) {}

NmVpnSetup::~NmVpnSetup() = default;

bool NmVpnSetup::checking(std::uint64_t id) const { return m_check != nullptr && m_check->id == id; }

std::string NmVpnSetup::uncheckedProfile() const { return m_check != nullptr ? m_check->profilePath : std::string{}; }

std::optional<std::uint64_t> NmVpnSetup::receivedBytes(const std::string& interfaceName) {
  std::ifstream in("/sys/class/net/" + interfaceName + "/statistics/rx_bytes");
  std::uint64_t bytes = 0;
  return in >> bytes ? std::optional(bytes) : std::nullopt;
}

nm_profile::Settings NmVpnSetup::settingsFor(const VpnDraft& draft) const {
  std::vector<std::string> taken;
  for (const VpnConnectionInfo& vpn : m_hooks.connections()) {
    taken.push_back(vpn.interfaceName);
  }
  std::string name = nm_vpn_settings::interfaceName(draft.name, taken);
  while (m_hooks.received(name).has_value()) {
    taken.push_back(name);
    name = nm_vpn_settings::interfaceName(draft.name, taken);
  }
  return nm_vpn_settings::fromDraft(draft, m_login, name);
}

void NmVpnSetup::checkAndAdd(const VpnDraft& draft, CheckCallbacks callbacks) {
  cancelCheck();
  m_check = std::make_unique<Check>(Check{.id = ++m_lastCheck, .draft = draft, .callbacks = std::move(callbacks)});
  const std::uint64_t check = m_check->id;
  beginStep(VpnCheckStep::FindingServer);
  if (!checking(check)) {
    return;
  }
  if (!m_hooks.online()) {
    failCheck(VpnFailureKind::NoNetwork);
    return;
  }
  BlockingPool::instance().run<Lookup>(
      m_alive, [hosts = serverHosts(draft)] { return lookUp(hosts); },
      [this, check](Lookup lookup) {
        if (!checking(check)) {
          return;
        }
        if (lookup == Lookup::Found) {
          connect();
        } else {
          failCheck(lookup == Lookup::NotFound ? VpnFailureKind::ServerNotFound : VpnFailureKind::NoNetwork);
        }
      }
  );
}

void NmVpnSetup::beginStep(VpnCheckStep step) {
  m_check->step = step;
  // A copy: the callback may end this check.
  if (const auto told = m_check->callbacks.step) {
    told(step);
  }
}

void NmVpnSetup::connect() {
  const std::uint64_t check = m_check->id;
  beginStep(VpnCheckStep::Connecting);
  if (!checking(check)) {
    return;
  }
  const nm_profile::Settings settings = settingsFor(m_check->draft);
  m_check->interfaceName = nm_profile::stringOf(settings, "connection", "interface-name").value_or("");
  m_activation.tryUnsaved(
      settings,
      {
          .added =
              [this, check](const std::string& path) {
                if (checking(check)) {
                  m_check->profilePath = path;
                } else {
                  deleteProfile(path, {});
                }
              },
          .ended =
              [this, check](std::optional<VpnFailureKind> failure) {
                if (checking(check)) {
                  onTrialEnded(failure);
                }
              },
      }
  );
}

void NmVpnSetup::onTrialEnded(std::optional<VpnFailureKind> failure) {
  if (failure.has_value()) {
    failCheck(*failure);
  } else if (std::holds_alternative<wireguard_config::Config>(m_check->draft.config)) {
    awaitAnswer();
  } else {
    keep();
  }
}

void NmVpnSetup::awaitAnswer() {
  const std::uint64_t check = m_check->id;
  beginStep(VpnCheckStep::WaitingForAnswer);
  if (!checking(check)) {
    return;
  }
  m_answerTimer.startRepeating(kAnswerPoll, [this] {
    if (m_hooks.received(m_check->interfaceName).value_or(0) > 0) {
      m_answerTimer.stop();
      keep();
      return;
    }
    if (m_check->polls * kAnswerPoll >= kAnswerTimeout) {
      m_answerTimer.stop();
      failCheck(VpnFailureKind::NoAnswer);
      return;
    }
    if (m_check->polls++ % kPokesEvery == 0) {
      poke(m_check->interfaceName, std::get<wireguard_config::Config>(m_check->draft.config));
    }
  });
}

void NmVpnSetup::failCheck(VpnFailureKind kind) {
  const std::unique_ptr<Check> check = std::move(m_check);
  if (!check->profilePath.empty()) {
    deleteProfile(check->profilePath, {});
  }
  if (check->callbacks.failed) {
    check->callbacks.failed({.at = check->step, .kind = kind});
  }
}

void NmVpnSetup::keep() {
  const std::uint64_t check = m_check->id;
  // Empty settings keep the ones NetworkManager holds and only write them to disk.
  write("UpdateConnection", m_check->profilePath, {}, [this, check](bool success) {
    if (!checking(check)) {
      return;
    }
    if (!success) {
      failCheck(VpnFailureKind::NotAllowed);
      return;
    }
    keepRule(m_check->draft, m_alive, m_check->callbacks.ruleNotSaved);
    beginStep(VpnCheckStep::Connected);
    if (checking(check)) {
      m_check.reset();
    }
    m_hooks.changed();
  });
}

void NmVpnSetup::cancelCheck() {
  m_answerTimer.stop();
  if (const std::unique_ptr<Check> check = std::move(m_check); check != nullptr && !check->profilePath.empty()) {
    deleteProfile(check->profilePath, {});
  }
}

VpnSetup::Done NmVpnSetup::guarded(Done done) const {
  return [alive = std::weak_ptr<int>(m_alive), done = std::move(done)](bool success) {
    if (!alive.expired() && done) {
      done(success);
    }
  };
}

void NmVpnSetup::addUnchecked(const VpnDraft& draft, Done done, std::function<void()> ruleNotSaved) {
  const Done tell = guarded([this, uuid = draft.uuid, turnOn = draft.turnOn, done = std::move(done),
                             ruleNotSaved = std::move(ruleNotSaved)](bool success) {
    if (success) {
      keepRule({.uuid = uuid, .turnOn = turnOn}, m_alive, ruleNotSaved);
    }
    m_hooks.changed();
    if (done) {
      done(success);
    }
  });
  try {
    auto system1 =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath));
    system1->callMethodAsync("AddConnection")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(settingsFor(draft))
        .uponReplyInvoke([system1, tell](std::optional<sdbus::Error> err, const sdbus::ObjectPath& path) {
          if (err.has_value()) {
            kLog.warn("vpn not saved: {}", std::string(err->getName()));
          } else {
            kLog.info("saved vpn path={}", std::string(path));
          }
          tell(!err.has_value());
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn not saved: {}", e.what());
    tell(false);
  }
}

void NmVpnSetup::write(const char* method, const std::string& path, const nm_profile::Settings& settings, Done done) {
  const Done tell = guarded(std::move(done));
  try {
    auto system1 =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath));
    system1->callMethodAsync(method)
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{path}, settings, kUpdateToDisk, Options{})
        .uponReplyInvoke([system1, tell, path](std::optional<sdbus::Error> err, const Options& /*result*/) {
          if (err.has_value()) {
            kLog.warn("vpn not written path={}: {}", path, std::string(err->getName()));
          }
          tell(!err.has_value());
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn not written path={}: {}", path, e.what());
    tell(false);
  }
}

void NmVpnSetup::deleteProfile(const std::string& path, Done done) {
  const Done tell = guarded(std::move(done));
  try {
    auto system1 =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kSystem1BusName, kSystem1NetworkPath));
    system1->callMethodAsync("DeleteConnection")
        .onInterface(kSystem1NetworkInterface)
        .withArguments(sdbus::ObjectPath{path})
        .uponReplyInvoke([system1, tell, path](std::optional<sdbus::Error> err) {
          if (err.has_value()) {
            kLog.warn("vpn not removed path={}: {}", path, std::string(err->getName()));
          }
          tell(!err.has_value());
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("vpn not removed path={}: {}", path, e.what());
    tell(false);
  }
}

void NmVpnSetup::readSettings(const std::string& path, std::function<void(std::optional<nm_profile::Settings>)> done) {
  try {
    auto profile =
        std::shared_ptr<sdbus::IProxy>(sdbus::createProxy(m_bus.connection(), kNmBusName, sdbus::ObjectPath{path}));
    profile->callMethodAsync("GetSettings")
        .onInterface(kConnectionInterface)
        .uponReplyInvoke([profile, alive = std::weak_ptr<int>(m_alive),
                          done](std::optional<sdbus::Error> err, const nm_profile::Settings& settings) {
          if (!alive.expired()) {
            done(err.has_value() ? std::nullopt : std::optional(settings));
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("vpn settings unreadable path={}: {}", path, e.what());
    done(std::nullopt);
  }
}

void NmVpnSetup::remove(const std::string& path, Done done) {
  readSettings(path, [this, path, done = std::move(done)](const std::optional<nm_profile::Settings>& settings) {
    const std::string uuid =
        settings.has_value() ? nm_profile::stringOf(*settings, "connection", "uuid").value_or("") : std::string{};
    deleteProfile(path, [this, uuid, done](bool success) {
      if (success) {
        openvpn_import::removeStored(uuid);
      }
      m_hooks.changed();
      if (done) {
        done(success);
      }
    });
  });
}

void NmVpnSetup::change(const std::string& path, const VpnChange& change, Done done) {
  const auto apply = [this, path, change, done = std::move(done)](
                         std::optional<nm_profile::Settings> settings, const nm_profile::Settings& secrets
                     ) {
    if (!settings.has_value()) {
      if (done) {
        done(false);
      }
      return;
    }
    const auto update = [this, path, change, done](nm_profile::Settings updated, const nm_profile::Settings& held) {
      nm_vpn_settings::apply(change, updated, held);
      write("UpdateConnection", path, updated, [this, done](bool success) {
        m_hooks.changed();
        if (done) {
          done(success);
        }
      });
    };
    if (!change.turnOn.has_value()) {
      update(std::move(*settings), secrets);
      return;
    }
    const std::string uuid = nm_profile::stringOf(*settings, "connection", "uuid").value_or("");
    vpn_notes::Notes notes = vpn_notes::read(uuid);
    notes.turnOn = *change.turnOn;
    vpn_notes::write(
        uuid, notes,
        [this, alive = std::weak_ptr<int>(m_alive), change, done, update, settings = std::move(*settings),
         secrets](bool written) {
          if (alive.expired()) {
            return;
          }
          // The rule alone does not touch the profile.
          if (!written || change == VpnChange{.turnOn = change.turnOn}) {
            m_hooks.changed();
            if (done) {
              done(written);
            }
            return;
          }
          update(settings, secrets);
        }
    );
  };
  readSettings(
      path,
      [this, path, apply,
       needsSecrets = change.password.has_value()](const std::optional<nm_profile::Settings>& settings) {
        if (!needsSecrets || !settings.has_value()) {
          apply(settings, {});
          return;
        }
        nm_profile::readWithSecrets(
            m_bus, path, "vpn",
            [alive = std::weak_ptr<int>(m_alive), apply,
             settings](std::optional<std::string> /*error*/, const nm_profile::Settings& withSecrets) {
              if (!alive.expired()) {
                apply(settings, withSecrets);
              }
            }
        );
      }
  );
}

void NmVpnSetup::requestDetails(const std::string& path, std::function<void(std::optional<VpnDetails>)> done) {
  readSettings(path, [this, path, done = std::move(done)](const std::optional<nm_profile::Settings>& settings) {
    done(settings.has_value() ? nm_vpn_settings::details(path, *settings, m_login) : std::nullopt);
  });
}
