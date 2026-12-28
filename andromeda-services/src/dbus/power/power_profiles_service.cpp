#include "dbus/power/power_profiles_service.h"

#include "dbus/reply_log.h"
#include "protocols/bus_names.h"

#include "core/log.h"
#include "dbus/system_bus.h"
#include "i18n/i18n.h"
#include "util/string_utils.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <sdbus-c++/IProxy.h>
#include <sdbus-c++/Types.h>
#include <span>
#include <utility>
#include <vector>

std::string profileLabel(std::string_view profile) {
  if (profile == "power-saver") {
    return i18n::tr("power.profiles.power-saver");
  }
  if (profile == "balanced") {
    return i18n::tr("power.profiles.balanced");
  }
  if (profile == "performance") {
    return i18n::tr("power.profiles.performance");
  }
  return std::string(profile);
}

namespace {

  constexpr Logger kLog("power");

  // andromeda-system (docs/system-health.md) wraps power-profiles-daemon; the shell reads only its API.
  const sdbus::ServiceName kPowerProfilesBusName{busname::kSystem1};
  const sdbus::ObjectPath kPowerProfilesObjectPath{"/org/andromeda/System1/Power"};
  const sdbus::ObjectPath kKnobsPath{"/org/andromeda/System1/Knobs"};
  constexpr auto kPowerProfilesInterface = "org.andromeda.System1.Power";
  constexpr auto kKnobsInterface = "org.andromeda.System1.Knobs";
  constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";
  using VariantMap = std::map<std::string, sdbus::Variant>;

  std::vector<std::string> decodeProfiles(const sdbus::Variant& value) {
    std::vector<std::string> profiles;

    try {
      for (auto& profile : value.get<std::vector<std::string>>()) {
        if (!profile.empty()) {
          profiles.push_back(std::move(profile));
        }
      }
    } catch (const sdbus::Error&) {
    }

    std::ranges::sort(profiles);
    profiles.erase(std::ranges::unique(profiles).begin(), profiles.end());
    return profiles;
  }

  std::string stringProperty(const VariantMap& properties, std::string_view name) {
    const auto it = properties.find(std::string{name});
    if (it == properties.end()) {
      return {};
    }

    try {
      return it->second.get<std::string>();
    } catch (const sdbus::Error&) {
      return {};
    }
  }

  PowerProfilesState decodeState(const VariantMap& properties) {
    PowerProfilesState next;
    next.activeProfile = stringProperty(properties, "Profile");
    next.performanceInhibited = stringProperty(properties, "PerformanceDegraded");

    const auto profilesIt = properties.find("ProfileChoices");
    if (profilesIt != properties.end()) {
      next.profiles = decodeProfiles(profilesIt->second);
    }

    return next;
  }

  bool isTimeoutError(const sdbus::Error& error) {
    const auto& name = error.getName();
    return (
        name == sdbus::Error::Name{"org.freedesktop.DBus.Error.NoReply"}
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.Timeout"}
        || name == sdbus::Error::Name{"org.freedesktop.DBus.Error.TimedOut"}
    );
  }

  void appendCanonicalCycleSequence(std::vector<std::string_view>& seq) {
    for (const auto& candidate : powerProfileOrder()) {
      seq.push_back(candidate);
    }
  }

  std::vector<std::string_view>
  cycleSequenceFor(const std::vector<std::string>& profs, std::string_view activeProfile) {
    std::vector<std::string_view> seq;
    if (!profs.empty()) {
      for (const auto& candidate : powerProfileOrder()) {
        if (std::ranges::contains(profs, candidate)) {
          seq.push_back(candidate);
        }
      }
      if (seq.empty()) {
        seq.assign(profs.begin(), profs.end());
      }
      return seq;
    }
    if (!activeProfile.empty()) {
      appendCanonicalCycleSequence(seq);
    }
    return seq;
  }

} // namespace

std::string_view profileGlyphName(std::string_view profile) {
  if (profile == "performance") {
    return "performance";
  }
  if (profile == "power-saver") {
    return "powersaver";
  }
  return "balanced";
}

std::span<const std::string_view> powerProfileOrder() {
  static constexpr std::array<std::string_view, 3> kOrder = {"power-saver", "balanced", "performance"};
  return kOrder;
}

PowerProfilesService::PowerProfilesService(SystemBus& bus) : m_bus(bus) {
  m_proxy = sdbus::createProxy(m_bus.connection(), kPowerProfilesBusName, kPowerProfilesObjectPath);

  m_proxy->uponSignal("PropertiesChanged")
      .onInterface(kPropertiesInterface)
      .call([this](
                const std::string& interfaceName, const std::map<std::string, sdbus::Variant>& changedProperties,
                const std::vector<std::string>& invalidatedProperties
            ) {
        if (interfaceName != kPowerProfilesInterface) {
          return;
        }

        bool relevant = changedProperties.contains("Profile")
            || changedProperties.contains("ProfileChoices")
            || changedProperties.contains("PerformanceDegraded");

        if (!relevant) {
          relevant = std::ranges::contains(invalidatedProperties, "Profile")
              || std::ranges::contains(invalidatedProperties, "ProfileChoices")
              || std::ranges::contains(invalidatedProperties, "PerformanceDegraded");
        }

        if (relevant) {
          refresh();
        }
      });
  m_ownerWatch = NameOwnerWatch::changes(
      m_bus.connection(), std::string(kPowerProfilesBusName),
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        if (!m_request.pending().empty()) {
          reportFailure();
        }
        if (newOwner.empty()) {
          if (m_hold.has_value()) {
            m_hold->id.reset();
          }
          return;
        }
        refresh();
        if (m_hold.has_value() && !m_hold->id.has_value()) {
          sendHold();
        }
      });
  m_knobsProxy = sdbus::createProxy(m_bus.connection(), kPowerProfilesBusName, kKnobsPath);
  m_knobsProxy->uponSignal("Released")
      .onInterface(kKnobsInterface)
      .call([this](const std::string& id, const std::string& /*owner*/) {
        if (m_hold.has_value() && m_hold->id == id) {
          m_hold.reset();
        }
      });

  refresh();
}

PowerProfilesService::~PowerProfilesService() { m_lifetimeToken.reset(); }

void PowerProfilesService::setChangeCallback(ChangeCallback callback) { m_changeCallback = std::move(callback); }

void PowerProfilesService::refresh() {
  if (m_refreshInFlight) {
    m_refreshQueued = true;
    return;
  }

  m_refreshInFlight = true;
  const auto ticket = m_request.readTicket();
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;

  try {
    m_proxy->callMethodAsync("GetAll")
        .onInterface(kPropertiesInterface)
        .withArguments(std::string{kPowerProfilesInterface})
        .uponReplyInvoke([this, lifetimeToken, ticket](std::optional<sdbus::Error> err, const VariantMap& properties) {
          if (lifetimeToken.expired()) {
            return;
          }

          if (err.has_value()) {
            kLog.debug("power profiles refresh failed: {}", err->what());
            if (m_request.needsRead(ticket)) {
              reportFailure();
            }
            if (!m_hasStateSnapshot && isTimeoutError(*err)) {
              m_refreshQueued = true;
            }
          } else if (m_request.current(ticket)) {
            PowerProfilesState next = decodeState(properties);
            // Keep the optimistic target while Set is still outstanding. Its
            // reply schedules the confirming read even if no signal follows.
            if (m_request.pending().empty() || m_request.needsRead(ticket)) {
              const bool notify = m_request.read(ticket, next.activeProfile);
              emitChangedIfNeeded(std::move(next), true, notify);
            }
          }

          m_refreshInFlight = false;
          if (m_refreshQueued) {
            m_refreshQueued = false;
            refresh();
          }
        });
  } catch (const sdbus::Error& e) {
    kLog.debug("power profiles refresh dispatch failed: {}", e.what());
    if (m_request.needsRead(ticket)) {
      reportFailure();
    }
    m_refreshInFlight = false;
    if (m_refreshQueued) {
      m_refreshQueued = false;
      refresh();
    }
  }
}

void PowerProfilesService::holdProfile(std::string profile, std::string reason) {
  if (m_hold.has_value() && m_hold->id.has_value()) {
    try {
      const std::shared_ptr<sdbus::IProxy> knobs =
          sdbus::createProxy(m_bus.connection(), kPowerProfilesBusName, kKnobsPath);
      knobs->callMethodAsync("Release")
          .onInterface(kKnobsInterface)
          .withArguments(*m_hold->id)
          .uponReplyInvoke([knobs, log = logReply(kLog, "Release", ReplyFailure::Debug)](std::optional<sdbus::Error> e) {
            log(std::move(e));
          });
    } catch (const sdbus::Error& e) {
      kLog.warn("power profile release dispatch failed: {}", e.what());
    }
  }
  m_hold.reset();
  if (profile.empty()) {
    m_holdRequest.cancel();
    return;
  }
  m_hold = ProfileHold{.profile = std::move(profile), .reason = std::move(reason), .id = std::nullopt};
  sendHold();
}

void PowerProfilesService::sendHold() {
  const auto ticket = m_holdRequest.begin();
  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    const std::shared_ptr<sdbus::IProxy> knobs =
        sdbus::createProxy(m_bus.connection(), kPowerProfilesBusName, kKnobsPath);
    knobs->callMethodAsync("Hold")
        .onInterface(kKnobsInterface)
        .withArguments(std::string("power.profile"), sdbus::Variant(m_hold->profile), m_hold->reason)
        .uponReplyInvoke([this, lifetimeToken, ticket, knobs](std::optional<sdbus::Error> err, std::string id) {
          if (lifetimeToken.expired() || err.has_value()) {
            if (err.has_value()) {
              kLog.warn("power profile hold failed: {}", err->what());
            }
            return;
          }
          if (!m_holdRequest.current(ticket)) {
            knobs->callMethodAsync("Release").onInterface(kKnobsInterface).withArguments(id).uponReplyInvoke(
                [knobs, log = logReply(kLog, "Release", ReplyFailure::Debug)](std::optional<sdbus::Error> e) {
                  log(std::move(e));
                }
            );
            return;
          }
          m_hold->id = std::move(id);
        });
  } catch (const sdbus::Error& e) {
    kLog.warn("power profile hold dispatch failed: {}", e.what());
  }
}

bool PowerProfilesService::setActiveProfile(std::string_view profile) {
  if (profile.empty()) {
    return false;
  }

  const std::string requested(profile);
  const auto ticket = m_request.begin(requested);
  if (requested != m_state.activeProfile) {
    m_pendingLocalActiveProfile = requested;
  }

  const std::weak_ptr<int> lifetimeToken = m_lifetimeToken;
  try {
    const std::shared_ptr<sdbus::IProxy> knobs =
        sdbus::createProxy(m_bus.connection(), kPowerProfilesBusName, kKnobsPath);
    knobs->callMethodAsync("Set")
        .onInterface(kKnobsInterface)
        .withArguments(std::string("power.profile"), sdbus::Variant(requested))
        .uponReplyInvoke([this, lifetimeToken, requested, knobs, ticket](std::optional<sdbus::Error> err) {
          if (lifetimeToken.expired() || !m_request.current(ticket)) {
            return;
          }
          if (err.has_value()) {
            kLog.warn("power profile change failed profile={} err={}", requested, err->what());
            reportFailure();
          } else {
            m_request.accepted();
          }
          refresh();
        });
  } catch (const sdbus::Error& e) {
    if (m_pendingLocalActiveProfile.has_value() && *m_pendingLocalActiveProfile == requested) {
      m_pendingLocalActiveProfile.reset();
    }
    kLog.warn("power profile change dispatch failed profile={} err={}", requested, e.what());
    reportFailure();
    return false;
  }

  PowerProfilesState next = m_state;
  next.activeProfile = requested;
  emitChangedIfNeeded(std::move(next), false, true);
  return true;
}

bool PowerProfilesService::cycleActiveProfile(int direction) {
  const std::vector<std::string_view> seq = cycleSequenceFor(profiles(), activeProfile());
  if (seq.empty()) {
    return false;
  }

  const long n = static_cast<long>(seq.size());
  const int step = direction >= 0 ? 1 : -1;
  const auto it = std::ranges::find(seq, activeProfile());
  if (it == seq.end()) {
    // Current profile unknown: land on the end matching the requested direction.
    return setActiveProfile(seq[step > 0 ? 0U : static_cast<std::size_t>(n - 1)]);
  }
  long target = std::distance(seq.begin(), it) + step;
  target %= n;
  if (target < 0) {
    target += n;
  }
  return setActiveProfile(seq[static_cast<std::size_t>(target)]);
}

PowerProfilesChangeOrigin PowerProfilesService::consumeActiveProfileChangeOrigin(std::string_view profile) {
  if (!m_pendingLocalActiveProfile.has_value()) {
    return PowerProfilesChangeOrigin::External;
  }
  const bool matchesLocalRequest = *m_pendingLocalActiveProfile == profile;
  m_pendingLocalActiveProfile.reset();
  return matchesLocalRequest ? PowerProfilesChangeOrigin::Noctalia : PowerProfilesChangeOrigin::External;
}

void PowerProfilesService::reportFailure() {
  m_request.fail();
  PowerProfilesState next = m_state;
  next.activeProfile = m_request.confirmed();
  emitChangedIfNeeded(std::move(next), false, true);
}

void PowerProfilesService::emitChangedIfNeeded(PowerProfilesState next, bool stateSnapshot, bool forceNotify) {
  if (stateSnapshot && next.profiles.empty() && !m_state.profiles.empty()) {
    next.profiles = m_state.profiles;
  }

  const bool firstSnapshot = stateSnapshot && !m_hasStateSnapshot;
  const bool stateChanged = next != m_state;
  const bool activeProfileChanged = next.activeProfile != m_state.activeProfile;
  const PowerProfilesChangeOrigin origin =
      activeProfileChanged ? consumeActiveProfileChangeOrigin(next.activeProfile) : PowerProfilesChangeOrigin::External;

  m_state = std::move(next);
  if (stateSnapshot) {
    m_hasStateSnapshot = true;
  }

  if ((firstSnapshot || stateChanged || forceNotify) && m_changeCallback) {
    m_changeCallback(m_state, origin);
  }
}

