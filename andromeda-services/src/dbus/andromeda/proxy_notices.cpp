#include "dbus/andromeda/proxy_notices.h"

#include "i18n/i18n.h"

#include <algorithm>
#include <utility>

std::string proxyReasonWords(ProxyReason reason) {
  switch (reason) {
  case ProxyReason::WrongPassword:
    return i18n::tr("settings.proxy.wrong-password");
  case ProxyReason::NeedsPassword:
    return i18n::tr("settings.proxy.needs-password");
  case ProxyReason::WindowsSignIn:
    return i18n::tr("settings.proxy.windows-sign-in");
  case ProxyReason::SetupFile:
    return i18n::tr("settings.proxy.setup-file-failed");
  case ProxyReason::None:
  case ProxyReason::NoAnswer:
    break;
  }
  return i18n::tr("settings.proxy.no-answer");
}

void ProxyNotices::setLink(const Link& link) {
  if (m_link == link) {
    return;
  }
  // What failed before the first link was known has not been said yet.
  const bool first = !m_link.has_value();
  m_link = link;
  for (auto& [id, seen] : m_seen) {
    if (!seen.failing) {
      seen.told = false;
    } else if (first) {
      tell(seen);
    }
  }
}

void ProxyNotices::setProxies(const std::vector<ProxyEntry>& proxies) {
  std::erase_if(m_seen, [&proxies](const auto& item) {
    return std::ranges::find(proxies, item.first, &ProxyEntry::id) == proxies.end();
  });
  for (const ProxyEntry& proxy : proxies) {
    Seen& seen = m_seen[proxy.id];
    seen.name = proxy.name;
    seen.reason = proxy.reason;
    const bool began = proxy.state == ProxyState::Failing && !seen.failing;
    seen.failing = proxy.state == ProxyState::Failing;
    if (proxy.state == ProxyState::InUse) {
      seen.told = false;
    }
    if (began) {
      tell(seen);
    }
  }
}

void ProxyNotices::tell(Seen& seen) {
  if (seen.told || !m_link.has_value() || !m_link->online) {
    return;
  }
  seen.told = true;
  m_tell(seen.name, seen.reason);
}
