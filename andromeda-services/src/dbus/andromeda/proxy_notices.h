#pragma once

#include "dbus/andromeda/proxy_service.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Why a proxy fails, in the words the user reads.
[[nodiscard]] std::string proxyReasonWords(ProxyReason reason);

// Says once that the proxy in use began to fail: not again until it was in use without failing or the network changed,
// and not while there is no network.
class ProxyNotices {
public:
  struct Link {
    bool online = false;
    // Another network has another id.
    std::string id;

    bool operator==(const Link&) const = default;
  };
  using Tell = std::function<void(const std::string& name, ProxyReason reason)>;

  explicit ProxyNotices(Tell tell) : m_tell(std::move(tell)) {}

  void setLink(const Link& link);
  void setProxies(const std::vector<ProxyEntry>& proxies);

private:
  struct Seen {
    std::string name;
    ProxyReason reason = ProxyReason::None;
    bool failing = false;
    bool told = false;
  };

  void tell(Seen& seen);

  Tell m_tell;
  std::optional<Link> m_link;
  std::map<std::string, Seen> m_seen;
};
