#include "dbus/network/vpn_keeper.h"

#include <algorithm>
#include <array>
#include <utility>

namespace {

  using namespace std::chrono_literals;

  // A joined network needs a moment for its addresses and name servers.
  constexpr auto kAfterJoin = 1500ms;
  constexpr std::array<std::chrono::milliseconds, VpnKeeper::kTries> kDelays{2s, 10s, 30s};

} // namespace

void VpnKeeper::setRules(std::map<std::string, VpnTurnOn> rules) {
  std::erase_if(m_vpns, [&rules](const auto& entry) { return !rules.contains(entry.first); });
  bool changed = false;
  for (const auto& [path, rule] : rules) {
    Vpn& vpn = m_vpns[path];
    changed = changed || vpn.rule != rule;
    vpn.rule = rule;
  }
  if (changed) {
    applyRules();
  }
}

void VpnKeeper::forgetAll() {
  m_vpns.clear();
  m_link = {};
}

void VpnKeeper::setLink(const Link& link) {
  if (link == m_link) {
    return;
  }
  const bool joined = link.online && (!m_link.online || link.id != m_link.id);
  m_link = link;
  if (!link.online) {
    for (auto& [path, vpn] : m_vpns) {
      vpn.retry.stop();
      vpn.trying = false;
      vpn.tell = false;
      vpn.lost = false;
    }
    return;
  }
  if (joined) {
    for (auto& [path, vpn] : m_vpns) {
      vpn.refused = false;
      vpn.lost = false;
      vpn.tries = 0;
      if (vpn.wanted) {
        tryLater(path, vpn, kAfterJoin);
      }
    }
  }
  applyRules();
}

void VpnKeeper::applyRules() {
  if (!m_link.online) {
    return;
  }
  for (auto& [path, vpn] : m_vpns) {
    const bool asked = vpn.rule == VpnTurnOn::Always || (vpn.rule == VpnTurnOn::OpenWifi && m_link.openWifi);
    if (asked && !vpn.up && !vpn.refused && !vpn.wanted && !vpn.trying && !vpn.retry.active()) {
      vpn.tries = 0;
      tryLater(path, vpn, kAfterJoin);
    }
  }
}

void VpnKeeper::tryLater(const std::string& path, Vpn& vpn, std::chrono::milliseconds delay) {
  vpn.retry.start(delay, [this, path] {
    const auto it = m_vpns.find(path);
    if (it == m_vpns.end() || it->second.up || !m_link.online) {
      return;
    }
    it->second.trying = true;
    ++it->second.tries;
    if (std::exchange(it->second.tell, false)) {
      m_hooks.dropped(path);
    }
    m_hooks.connect(path);
  });
}

void VpnKeeper::cameUp(const std::string& path) {
  Vpn& vpn = m_vpns[path];
  vpn.retry.stop();
  vpn.up = true;
  vpn.wanted = false;
  vpn.trying = false;
  vpn.refused = false;
  vpn.tell = false;
  vpn.lost = false;
  vpn.tries = 0;
}

void VpnKeeper::ended(const std::string& path) {
  const auto it = m_vpns.find(path);
  if (it == m_vpns.end() || !it->second.up) {
    return;
  }
  Vpn& vpn = it->second;
  vpn.up = false;
  vpn.wanted = true;
  vpn.tries = 0;
  // Offline nothing goes past the VPN, and it comes back with the network. The VPN can end a moment before the network
  // does, as when the computer goes to sleep, so nothing is said at once.
  if (m_link.online) {
    vpn.tell = true;
    tryLater(path, vpn, kDelays.front());
  }
}

void VpnKeeper::userOn(const std::string& path) {
  Vpn& vpn = m_vpns[path];
  vpn.retry.stop();
  vpn.tell = false;
  vpn.lost = false;
  vpn.wanted = false;
  vpn.trying = false;
  vpn.refused = false;
}

void VpnKeeper::userOff(const std::string& path) {
  Vpn& vpn = m_vpns[path];
  vpn.retry.stop();
  vpn.up = false;
  vpn.tell = false;
  vpn.lost = false;
  vpn.wanted = false;
  vpn.trying = false;
  vpn.refused = true;
}

bool VpnKeeper::failed(const std::string& path, VpnFailureKind kind) {
  const auto it = m_vpns.find(path);
  if (it == m_vpns.end() || !it->second.trying) {
    return false;
  }
  Vpn& vpn = it->second;
  vpn.trying = false;
  // Asking again gives the same answer to these.
  const bool final = kind == VpnFailureKind::NoSecret
      || kind == VpnFailureKind::Rejected
      || kind == VpnFailureKind::ProgramMissing
      || kind == VpnFailureKind::NotAllowed;
  if (!final && m_link.online && vpn.tries < kTries) {
    tryLater(path, vpn, kDelays[static_cast<std::size_t>(vpn.tries)]);
    return true;
  }
  if (!final && !m_link.online) {
    return true; // Tried again once a network is joined.
  }
  vpn.lost = std::exchange(vpn.wanted, false);
  // Not again on this network.
  vpn.refused = true;
  m_hooks.gaveUp(path, kind);
  return true;
}

bool VpnKeeper::dropped(const std::string& path) const {
  const auto it = m_vpns.find(path);
  return it != m_vpns.end() && (it->second.wanted || it->second.lost);
}
