#pragma once

#include "app/service_host.h"
#include "core/timer_manager.h"
#include "shell/live_activity/came_back.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

class LinkService;
class MprisService;
class NotificationManager;
class PeopleService;
class PipeWireService;
class ScreenRecorder;

// Switch user, seen from this user's session: what stops while somebody else is at the screen, the card of what stopped
// after coming back, and another person's timer or alarm that rings here.
class AwayModule final : public ServiceModule {
public:
  struct Hooks {
    // Each returns null while its service is not there.
    std::function<PipeWireService*()> pipewire;
    std::function<MprisService*()> mpris;
    std::function<ScreenRecorder*()> screenRecorder;
    std::function<LinkService*()> link;
    std::function<PeopleService*()> people;
    // What the lock screen, idle and a refused sleep do about it.
    std::function<void(bool away)> screenAway;
    std::function<void(bool away, std::vector<std::uint32_t> clients)> camerasAway;
    std::function<bool()> somebodyElse; // is at the screen
    std::function<bool()> lockShown;
    std::function<void()> cardChanged;
    std::function<void()> ringSound;
    // The computer woke for another's ring: it sleeps again once the ringing stops, unless a sleep waits already.
    std::function<void()> wokeForRing;
    std::function<void()> ringingStopped;
    std::function<void(const std::string& login, const std::string& name)> switchUser;
  };

  AwayModule(NotificationManager& notifications, Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "away"; }
  void start(const Config& /*config*/) override {}
  void stop() override;

  // Somebody else came to the screen, or this user is back.
  void onAway(bool away);
  // Shows the card once per absence; nothing while somebody else is still at the screen.
  void showCameBack();
  [[nodiscard]] const std::optional<LiveActivity>& cameBackCard() const noexcept { return m_cameBack; }
  void onOthersRing(std::uint32_t uid, const std::string& name, bool alarm);
  // Another person's timer or alarm rings here now.
  [[nodiscard]] bool othersRinging() const noexcept { return m_othersRingEnd.active(); }
  // The computer woke from a sleep.
  void resumed() { m_resumedAt = std::chrono::steady_clock::now(); }

private:
  // By uid: when it last rang here and its notification.
  struct OthersRing {
    std::chrono::steady_clock::time_point last;
    std::uint32_t notification = 0;
  };

  NotificationManager& m_notifications;
  Hooks m_hooks;
  std::optional<std::chrono::steady_clock::time_point> m_resumedAt;
  Timer m_othersRingEnd; // runs while another person's timer or alarm rings here
  // What stopped when this user left the screen; shown once after the unlock that brings them back.
  std::optional<LeftScreen> m_leftScreen;
  std::optional<LiveActivity> m_cameBack;
  Timer m_cameBackTimer;
  std::map<std::uint32_t, OthersRing> m_othersRings;
};
