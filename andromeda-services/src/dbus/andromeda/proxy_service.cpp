#include "dbus/andromeda/proxy_service.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <chrono>
#include <map>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <utility>

namespace {

  constexpr Logger kLog("proxy");
  constexpr auto kName = "org.andromeda.Proxy1";
  const sdbus::ServiceName kService{kName};
  const sdbus::ObjectPath kPath{"/org/andromeda/Proxy1"};
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  // A check connects through the proxy.
  constexpr auto kCheckTimeout = std::chrono::seconds(60);
  // A change can wait for the user to unlock the keyring.
  constexpr auto kChangeTimeout = std::chrono::seconds(120);

  using VariantMap = std::map<std::string, sdbus::Variant>;

  template <typename T> T field(const VariantMap& map, const std::string& key) {
    const auto it = map.find(key);
    return it != map.end() && it->second.containsValueOfType<T>() ? it->second.get<T>() : T{};
  }

  ProxyKind kindFrom(const std::string& kind) {
    if (kind == "https") {
      return ProxyKind::Https;
    }
    if (kind == "socks5") {
      return ProxyKind::Socks5;
    }
    if (kind == "setup-file") {
      return ProxyKind::SetupFile;
    }
    return kind == "direct" ? ProxyKind::Direct : ProxyKind::Http;
  }

  ProxyState stateFrom(const std::string& state) {
    if (state == "waiting") {
      return ProxyState::Waiting;
    }
    if (state == "in-use") {
      return ProxyState::InUse;
    }
    return state == "failing" ? ProxyState::Failing : ProxyState::Off;
  }

  // A reason this shell has no words for reads as a proxy that does not answer.
  ProxyReason reasonFrom(const std::string& reason) {
    if (reason.empty()) {
      return ProxyReason::None;
    }
    if (reason == "wrong-password") {
      return ProxyReason::WrongPassword;
    }
    if (reason == "needs-password") {
      return ProxyReason::NeedsPassword;
    }
    if (reason == "windows-sign-in") {
      return ProxyReason::WindowsSignIn;
    }
    return reason == "setup-file" ? ProxyReason::SetupFile : ProxyReason::NoAnswer;
  }

  ProxyEntry entryFrom(const VariantMap& map) {
    using Names = std::vector<std::string>;
    ProxyEntry entry{
        .id = field<std::string>(map, "id"),
        .name = field<std::string>(map, "name"),
        .address = field<std::string>(map, "address"),
        .kind = kindFrom(field<std::string>(map, "kind")),
        .networks = field<Names>(map, "networks"),
        .direct = field<Names>(map, "direct"),
        .user = field<std::string>(map, "user"),
        .on = field<bool>(map, "on"),
        .state = stateFrom(field<std::string>(map, "state")),
        .reason = reasonFrom(field<std::string>(map, "reason")),
        .asks = field<std::string>(map, "asks"),
    };
    if (entry.state == ProxyState::Failing && entry.reason == ProxyReason::None) {
      entry.reason = ProxyReason::NoAnswer;
    }
    return entry;
  }

  void apply(const VariantMap& properties, ProxyList& list) {
    if (const auto it = properties.find("Proxies"); it != properties.end()) {
      list.proxies.clear();
      for (const auto& map : it->second.get<std::vector<VariantMap>>()) {
        list.proxies.push_back(entryFrom(map));
      }
    }
    if (const auto it = properties.find("ListProblem"); it != properties.end()) {
      list.unreadable = !it->second.get<std::string>().empty();
    }
    if (const auto it = properties.find("Address"); it != properties.end()) {
      list.address = it->second.get<std::string>();
    }
    if (const auto it = properties.find("ForeignProxy"); it != properties.end()) {
      list.foreignProxy = it->second.get<std::string>();
    }
    if (const auto it = properties.find("ForeignGnomeProxy"); it != properties.end()) {
      list.foreignGnomeProxy = it->second.get<std::string>();
    }
  }

  ProxyError errorFrom(const sdbus::Error& error) {
    return {
        .invalid = error.getName() == "org.freedesktop.DBus.Error.InvalidArgs",
        .message = error.getMessage(),
    };
  }

  void appendEncoded(std::string& out, std::string_view text) {
    constexpr std::string_view kHex = "0123456789ABCDEF";
    for (const char c : text) {
      const bool plain = (c >= 'a' && c <= 'z')
          || (c >= 'A' && c <= 'Z')
          || (c >= '0' && c <= '9')
          || c == '-'
          || c == '.'
          || c == '_'
          || c == '~';
      if (plain) {
        out += c;
      } else {
        const auto byte = static_cast<unsigned char>(c);
        out += '%';
        out += kHex[byte >> 4];
        out += kHex[byte & 0x0F];
      }
    }
  }

  // `address` with this sign-in as its userinfo, in place of any it carries.
  std::string withSignIn(std::string_view address, std::string_view user, std::string_view password) {
    const std::size_t scheme = address.find("://");
    const std::size_t start = scheme == std::string_view::npos ? 0 : scheme + 3;
    const std::size_t found = address.find_first_of("/?#", start);
    const std::size_t end = found == std::string_view::npos ? address.size() : found;
    const std::size_t at = address.substr(start, end - start).rfind('@');
    const std::size_t host = at == std::string_view::npos ? start : start + at + 1;
    std::string out;
    // One allocation, so no copy of the password is left behind.
    out.reserve(address.size() + 3 * (user.size() + password.size()) + 2);
    out += address.substr(0, start);
    appendEncoded(out, user);
    out += ':';
    appendEncoded(out, password);
    out += '@';
    out += address.substr(host);
    return out;
  }

  VariantMap toMap(const ProxyFields& fields) {
    VariantMap map;
    if (fields.name.has_value()) {
      map.emplace("name", sdbus::Variant(*fields.name));
    }
    if (fields.address.has_value()) {
      if (fields.password.empty()) {
        map.emplace("address", sdbus::Variant(*fields.address));
      } else {
        std::string address = withSignIn(*fields.address, fields.user.value_or(""), fields.password.text());
        map.emplace("address", sdbus::Variant(address));
        util::secureWipe(address);
      }
    }
    if (fields.networks.has_value()) {
      map.emplace("networks", sdbus::Variant(*fields.networks));
    }
    if (fields.direct.has_value()) {
      map.emplace("direct", sdbus::Variant(*fields.direct));
    }
    if (fields.user.has_value()) {
      map.emplace("user", sdbus::Variant(*fields.user));
    }
    return map;
  }

} // namespace

ProxyBusService::ProxyBusService(SessionBus& bus) : m_proxy(sdbus::createProxy(bus.connection(), kService, kPath)) {
  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](const std::string& iface, const VariantMap& changed, const std::vector<std::string>& invalidated) {
        if (iface != kName) {
          return;
        }
        if (!invalidated.empty()) {
          refresh();
        }
        // Before the first answer there is nothing to change; that answer holds these values.
        if (!m_list.has_value()) {
          return;
        }
        ProxyList next = *m_list;
        try {
          apply(changed, next);
        } catch (const sdbus::Error& e) {
          kLog.warn("proxy state: {}", e.what());
          return;
        }
        set(std::move(next));
      });
  // Follows the service without starting it.
  m_owner = NameOwnerWatch::name(
      bus.connection(), kName,
      [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& owner) {
        if (!oldOwner.empty()) {
          ++m_generation;
        }
        if (!owner.empty()) {
          refresh();
          return;
        }
        // With no proxies the service leaves when idle, and what it said still holds.
        if (!oldOwner.empty() && m_list.has_value() && !(m_list->proxies.empty() && m_list->address.empty())) {
          set(std::nullopt);
        }
      }
  );
}

ProxyBusService::~ProxyBusService() = default;

void ProxyBusService::set(std::optional<ProxyList> list) {
  if (list == m_list) {
    return;
  }
  m_list = std::move(list);
  if (m_onChange) {
    m_onChange();
  }
}

void ProxyBusService::refresh() {
  const std::weak_ptr<int> alive = m_alive;
  const std::uint64_t generation = m_generation;
  try {
    m_proxy->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string(kName))
        .uponReplyInvoke([this, alive, generation](std::optional<sdbus::Error> error, const VariantMap& properties) {
          if (alive.expired() || generation != m_generation) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("proxy state: {}", error->what());
            set(std::nullopt);
            return;
          }
          ProxyList list;
          try {
            apply(properties, list);
          } catch (const sdbus::Error& e) {
            kLog.warn("proxy state: {}", e.what());
            set(std::nullopt);
            return;
          }
          set(std::move(list));
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("proxy state: {}", e.what());
    set(std::nullopt);
  }
}

template <typename... In> void ProxyBusService::send(const char* method, Done done, const In&... args) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync(method)
        .onInterface(kName)
        .withTimeout(kChangeTimeout)
        .withArguments(args...)
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("proxy call: {}", error->what());
            done(errorFrom(*error));
            return;
          }
          done(std::nullopt);
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("proxy call: {}", e.what());
    done(errorFrom(e));
  }
}

void ProxyBusService::add(ProxyFields fields, Done done) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Add")
        .onInterface(kName)
        .withTimeout(kChangeTimeout)
        .withArguments(toMap(fields))
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error, const std::string& /*id*/) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("proxy add: {}", error->what());
            done(errorFrom(*error));
            return;
          }
          done(std::nullopt);
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("proxy add: {}", e.what());
    done(errorFrom(e));
  }
}

void ProxyBusService::change(const std::string& id, ProxyFields fields, Done done) {
  send("Change", std::move(done), id, toMap(fields));
}

void ProxyBusService::remove(const std::string& id, Done done) { send("Remove", std::move(done), id); }

void ProxyBusService::setSwitch(const std::string& id, bool on, Done done) { send("Switch", std::move(done), id, on); }

void ProxyBusService::setPassword(
    const std::string& id, const std::string& user, security::SecureBuffer password, const std::string& host, Done done
) {
  std::string plain(password.text());
  send("SetPassword", std::move(done), id, user, plain, host);
  util::secureWipe(plain);
}

void ProxyBusService::check(std::string address, Checked done) {
  const std::weak_ptr<int> alive = m_alive;
  try {
    m_proxy->callMethodAsync("Check")
        .onInterface(kName)
        .withTimeout(kCheckTimeout)
        .withArguments(address)
        .uponReplyInvoke([alive, done](std::optional<sdbus::Error> error, const VariantMap& result) {
          if (alive.expired()) {
            return;
          }
          if (error.has_value()) {
            kLog.debug("proxy check: {}", error->what());
            done(std::unexpected(errorFrom(*error)));
            return;
          }
          done(
              ProxyCheck{
                  .kind = kindFrom(field<std::string>(result, "kind")),
                  .answers = field<bool>(result, "answers"),
                  .reason = reasonFrom(field<std::string>(result, "reason")),
                  .wantsPassword = field<bool>(result, "wants-password"),
              }
          );
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("proxy check: {}", e.what());
    done(std::unexpected(errorFrom(e)));
  }
  util::secureWipe(address);
}
