#include "app/modules/away_module.h"

#include "capture/screen_recorder.h"
#include "dbus/andromeda/people_service.h"
#include "dbus/link/link_service.h"
#include "dbus/mpris/mpris_service.h"
#include "i18n/i18n.h"
#include "notification/notification_manager.h"
#include "pipewire/pipewire_service.h"

#include <algorithm>
#include <utility>

AwayModule::AwayModule(NotificationManager& notifications, Hooks hooks)
    : m_notifications(notifications), m_hooks(std::move(hooks)) {}

void AwayModule::stop() {
  m_othersRingEnd.stop();
  m_cameBackTimer.stop();
}

void AwayModule::onAway(bool away) {
  m_hooks.screenAway(away);
  PipeWireService* pipewire = m_hooks.pipewire();
  if (pipewire != nullptr) {
    pipewire->setAway(away);
  }
  std::vector<std::uint32_t> clients;
  if (away && pipewire != nullptr) {
    for (const PrivacyCapture& capture : pipewire->privacyState().captures) {
      if (capture.kind == PrivacyCaptureKind::Camera) {
        clients.push_back(capture.processId);
      }
    }
  }
  m_hooks.camerasAway(away, std::move(clients));
  if (!away) {
    if (!m_hooks.lockShown()) {
      showCameBack(); // otherwise after the unlock
    }
    return;
  }
  LeftScreen& left = m_leftScreen.emplace(LeftScreen{.at = std::chrono::system_clock::now()});
  m_cameBack.reset();
  // Music and videos wait where they are; they do not start again by themselves.
  if (MprisService* mpris = m_hooks.mpris(); mpris != nullptr) {
    for (const MprisPlayerInfo& player : mpris->listPlayers()) {
      if (player.playbackStatus == PlaybackStatus::Playing) {
        if (left.player.empty()) {
          left.player = player.busName;
          left.playerTitle = player.title.empty() ? player.identity : player.title;
        }
        (void)mpris->pause(player.busName);
      }
    }
  }
  if (ScreenRecorder* recorder = m_hooks.screenRecorder(); recorder != nullptr && recorder->active()) {
    (void)recorder->toggle();
    left.recording = true;
  }
  if (LinkService* link = m_hooks.link(); link != nullptr) {
    left.remoteControl = !link->remoteControlDevices().empty();
    for (const auto& [id, name] : link->remoteControlDevices()) {
      link->stopRemoteControl(id);
    }
  }
}

void AwayModule::showCameBack() {
  constexpr auto kShown = std::chrono::seconds(12);
  if (!m_leftScreen.has_value() || m_hooks.somebodyElse()) {
    return;
  }
  const LeftScreen left = *std::exchange(m_leftScreen, std::nullopt);
  m_cameBack = cameBack(left, std::chrono::system_clock::now(), [this, player = left.player] {
    if (MprisService* mpris = m_hooks.mpris(); mpris != nullptr) {
      (void)mpris->play(player);
    }
    m_cameBack.reset();
    m_hooks.cardChanged();
  });
  if (!m_cameBack.has_value()) {
    return;
  }
  m_hooks.cardChanged();
  m_cameBackTimer.start(kShown, [this] {
    m_cameBack.reset();
    m_hooks.cardChanged();
  });
}

void AwayModule::onOthersRing(std::uint32_t uid, const std::string& name, bool alarm) {
  // The timer rings on in its own session until it is answered there; here it is one ring and one notification.
  constexpr auto kSameRing = std::chrono::seconds(60);
  if (m_hooks.somebodyElse()) {
    return;
  }
  // The computer woke for it: once that session stops asking, it goes back to sleep, unless someone came. The session
  // in the background may not do that itself.
  constexpr auto kWokeForIt = std::chrono::seconds(60);
  constexpr auto kRingsEnd = std::chrono::seconds(10); // it asks again every two seconds
  if (!m_othersRingEnd.active() && m_resumedAt.has_value()
      && std::chrono::steady_clock::now() - *m_resumedAt < kWokeForIt) {
    m_hooks.wokeForRing();
  }
  m_othersRingEnd.start(kRingsEnd, [this] {
    m_othersRingEnd.stop(); // a timer still counts as active in its own callback
    m_hooks.ringingStopped();
  });
  OthersRing& ring = m_othersRings[uid];
  const auto now = std::chrono::steady_clock::now();
  const bool again = ring.notification != 0 && now - ring.last < kSameRing;
  ring.last = now;
  if (again) {
    return;
  }
  ring.notification = m_notifications.addInternal(
      {.appName = i18n::tr("notifications.internal.others-app"),
       .summary = i18n::tr(
           alarm ? "notifications.internal.others-alarm" : "notifications.internal.others-timer", "name", name
       ),
       .body = i18n::tr("notifications.internal.others-body", "name", name),
       .target = NoticeTarget::App{"dev.andromeda.Time"},
       .buttons = {
           {"switch", i18n::tr("launcher.providers.people.switch-to", "name", name),
            [this, uid](std::uint32_t, const std::string&) {
              const PeopleService* people = m_hooks.people();
              if (people == nullptr) {
                return;
              }
              const auto& others = people->others();
              if (const auto person = std::ranges::find(others, uid, &PeopleService::Person::uid);
                  person != others.end()) {
                m_hooks.switchUser(person->login, person->name);
              }
            }},
       }}
  );
  m_hooks.ringSound();
}
