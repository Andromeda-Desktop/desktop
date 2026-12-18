#include "media_session_macos.h"

#include "mpv_player.h"

#import <Foundation/Foundation.h>
#import <MediaPlayer/MediaPlayer.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

struct MediaSessionMacos::Impl {
  MpvPlayer* player;
  std::vector<std::pair<MPRemoteCommand*, id>> targets;
  id<NSObject> activity = nil;
  MPNowPlayingPlaybackState lastState = MPNowPlayingPlaybackStateUnknown;
  std::string lastPath;
  std::string lastTitle;
  double lastDuration = -1.0;
  double lastRate = -1.0;
  bool lastHasNext = false;
  bool lastHasPrevious = false;
  bool lastCanSeek = false;

  explicit Impl(MpvPlayer& p) : player(&p) {}

  void add(MPRemoteCommand* command, MPRemoteCommandHandlerStatus (^handler)(MPRemoteCommandEvent*)) {
    command.enabled = YES;
    targets.emplace_back(command, [command addTargetWithHandler:handler]);
  }

  [[nodiscard]] MPNowPlayingPlaybackState playbackState() const {
    const MpvPlayer::State& s = player->state();
    if (s.idle) {
      return MPNowPlayingPlaybackStateStopped;
    }
    return s.paused || s.eof ? MPNowPlayingPlaybackStatePaused : MPNowPlayingPlaybackStatePlaying;
  }
};

MediaSessionMacos::MediaSessionMacos(MpvPlayer& player) : m_impl(std::make_unique<Impl>(player)) {
  MPRemoteCommandCenter* center = MPRemoteCommandCenter.sharedCommandCenter;
  Impl* d = m_impl.get();
  using Status = MPRemoteCommandHandlerStatus;
  constexpr Status ok = MPRemoteCommandHandlerStatusSuccess;
  m_impl->add(center.playCommand, ^Status(MPRemoteCommandEvent*) { d->player->setPaused(false); return ok; });
  m_impl->add(center.pauseCommand, ^Status(MPRemoteCommandEvent*) { d->player->setPaused(true); return ok; });
  m_impl->add(center.togglePlayPauseCommand, ^Status(MPRemoteCommandEvent*) { d->player->togglePause(); return ok; });
  m_impl->add(center.stopCommand, ^Status(MPRemoteCommandEvent*) { d->player->stop(); return ok; });
  m_impl->add(center.nextTrackCommand, ^Status(MPRemoteCommandEvent*) { d->player->next(); return ok; });
  m_impl->add(center.previousTrackCommand, ^Status(MPRemoteCommandEvent*) { d->player->previous(); return ok; });
  m_impl->add(center.changePlaybackPositionCommand, ^Status(MPRemoteCommandEvent* event) {
    const double seconds = ((MPChangePlaybackPositionCommandEvent*)event).positionTime;
    if (!d->player->state().canSeekTo(seconds)) {
      return MPRemoteCommandHandlerStatusCommandFailed;
    }
    d->player->seekTo(seconds);
    return ok;
  });
  update(false);
}

MediaSessionMacos::~MediaSessionMacos() {
  setKeepDisplayAwake(false);
  for (const auto& [command, target] : m_impl->targets) {
    [command removeTarget:target];
  }
  MPNowPlayingInfoCenter* info = MPNowPlayingInfoCenter.defaultCenter;
  info.nowPlayingInfo = nil;
  info.playbackState = MPNowPlayingPlaybackStateStopped;
}

void MediaSessionMacos::select(MpvPlayer& player) {
  if (&player != m_impl->player) {
    m_impl->player = &player;
    update(true);
  }
}

void MediaSessionMacos::update(bool seeked) {
  Impl& d = *m_impl;
  const MpvPlayer::State& s = d.player->state();
  MPRemoteCommandCenter* center = MPRemoteCommandCenter.sharedCommandCenter;
  const bool hasNext = !s.idle && s.queuePos + 1 < s.queueCount;
  const bool hasPrevious = !s.idle;
  const bool canSeek = s.canSeek();
  if (hasNext != d.lastHasNext || hasPrevious != d.lastHasPrevious || canSeek != d.lastCanSeek) {
    d.lastHasNext = hasNext;
    d.lastHasPrevious = hasPrevious;
    d.lastCanSeek = canSeek;
    center.nextTrackCommand.enabled = hasNext;
    center.previousTrackCommand.enabled = hasPrevious;
    center.changePlaybackPositionCommand.enabled = canSeek;
  }

  const MPNowPlayingPlaybackState state = d.playbackState();
  const double rate = state == MPNowPlayingPlaybackStatePlaying ? s.speed : 0.0;
  // Now Playing extrapolates the elapsed time from the rate, so a playing position needs no update.
  if (!seeked && state == d.lastState && rate == d.lastRate && s.path == d.lastPath && s.title == d.lastTitle &&
      s.duration == d.lastDuration) {
    return;
  }
  d.lastState = state;
  d.lastRate = rate;
  d.lastPath = s.path;
  d.lastTitle = s.title;
  d.lastDuration = s.duration;

  MPNowPlayingInfoCenter* info = MPNowPlayingInfoCenter.defaultCenter;
  if (s.idle) {
    info.nowPlayingInfo = nil;
  } else {
    const std::string title = !s.title.empty() ? s.title : std::filesystem::path(s.path).filename().string();
    NSMutableDictionary* item = [NSMutableDictionary dictionary];
    item[MPMediaItemPropertyTitle] = [NSString stringWithUTF8String:title.c_str()] ?: @"";
    item[MPNowPlayingInfoPropertyMediaType] =
        @(s.hasVideo ? MPNowPlayingInfoMediaTypeVideo : MPNowPlayingInfoMediaTypeAudio);
    item[MPNowPlayingInfoPropertyElapsedPlaybackTime] = @(s.progress().elapsed());
    item[MPNowPlayingInfoPropertyPlaybackRate] = @(rate);
    item[MPNowPlayingInfoPropertyDefaultPlaybackRate] = @(1.0);
    if (s.duration > 0.0) {
      item[MPMediaItemPropertyPlaybackDuration] = @(s.duration);
    }
    info.nowPlayingInfo = item;
  }
  // macOS routes the media keys only to an app that reports every start and halt of playback.
  info.playbackState = state;
}

void MediaSessionMacos::setKeepDisplayAwake(bool awake) {
  Impl& d = *m_impl;
  if (awake == (d.activity != nil)) {
    return;
  }
  NSProcessInfo* process = NSProcessInfo.processInfo;
  if (awake) {
    d.activity = [process beginActivityWithOptions:NSActivityIdleDisplaySleepDisabled | NSActivityUserInitiated
                                            reason:@"Playing video"];
  } else {
    [process endActivity:d.activity];
    d.activity = nil;
  }
}
