#pragma once

#include "protocols/backoff.h"
#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "dbus/name_owner_watch.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class SessionBus;

namespace sdbus {
  class Error;
  class IObject;
  class IProxy;
  class Variant;
} // namespace sdbus

// MPRIS PlaybackStatus; Unknown until the player reports one of the three spec values.
enum class PlaybackStatus : std::uint8_t { Unknown, Playing, Paused, Stopped };
[[nodiscard]] PlaybackStatus parsePlaybackStatus(std::string_view name) noexcept;
// The MPRIS name ("Playing", "Paused", "Stopped"); empty for Unknown.
[[nodiscard]] std::string_view playbackStatusName(PlaybackStatus status) noexcept;

struct MprisPlayerInfo {
  std::string busName;
  std::string identity;
  std::string desktopEntry;
  PlaybackStatus playbackStatus = PlaybackStatus::Unknown;
  std::string trackId;
  std::string title;
  std::vector<std::string> artists;
  std::string album;
  std::string sourceUrl;
  std::string artUrl;
  std::string loopStatus{"None"};

  bool shuffle{false};
  double volume{1.0};
  int64_t positionUs{0};
  int64_t lengthUs{0};
  bool canControl{false};
  bool canPlay{false};
  bool canPause{false};
  bool canGoNext{false};
  bool canGoPrevious{false};
  bool canSeek{false};
  bool canRaise{false};
  // The player offers org.mpris.MediaPlayer2.TrackList.
  bool hasTrackList{false};
  // Internal, not part of the exported MPRIS aggregate. Bound to the card snapshot, not its app id.
  std::string nativePresentOwner;
  std::uint64_t nativePresentEpoch = 0;

  bool operator==(const MprisPlayerInfo&) const = default;
};

// A track of a player's track list.
struct MprisTrack {
  std::string title;
  std::vector<std::string> artists;

  bool operator==(const MprisTrack&) const = default;
};

// The shell.mpris.blacklist match: a token (trimmed, any case) equals the bus
// name, identity or desktop entry, or is part of the bus name after
// "org.mpris.MediaPlayer2.".
[[nodiscard]] bool mprisPlayerBlacklisted(const std::vector<std::string>& blacklist, const MprisPlayerInfo& player);
// The token that hides this player and no other app's: its desktop entry when
// it says one.
[[nodiscard]] std::string
mprisPlayerBlacklistToken(const MprisPlayerInfo &player);

// Joins artist names with ", ".
[[nodiscard]] std::string joinedArtists(const std::vector<std::string>& artists);

// One line for a track: "title — artists" (artists first on request), or whichever part is not empty.
[[nodiscard]] std::string trackLine(std::string_view title, std::string_view artists, bool artistFirst = false);

// Identity of the track a player is on, independent of the display strings that churn while a
// player seeks or buffers. Prefers the track id plus a source URL normalized against playback
// position parameters, and falls back to the metadata strings when there is no source URL.
[[nodiscard]] std::string logicalTrackSignature(const MprisPlayerInfo& info);

class MprisService {
public:
  // Without `serveControlApi` the service is a client only: it does not own dev.andromeda.Mpris, which the shell
  // serves, and emits none of its signals.
  explicit MprisService(SessionBus& bus, bool serveControlApi = true);

  [[nodiscard]] const std::unordered_map<std::string, MprisPlayerInfo>& players() const noexcept;
  [[nodiscard]] std::vector<MprisPlayerInfo> listPlayers() const;
  [[nodiscard]] std::optional<MprisPlayerInfo> activePlayer() const;
  // The track after the player's current one; empty without a track list, at its end and in shuffle,
  // whose order a player does not tell.
  [[nodiscard]] std::optional<MprisTrack> nextTrack(const std::string& busName) const;
  void refreshPlayers();
  // Moves the active player's volume one step up (direction 1) or down (-1); false without an active player
  // that reports a volume.
  bool stepActiveVolume(int direction, float step);
  bool cycleActivePlayer(int direction);

  bool playPause(const std::string& busName);
  bool play(const std::string& busName);
  bool pause(const std::string& busName);
  bool stop(const std::string& busName);
  // Asks the player to show its window (MediaPlayer2.Raise); false when it cannot.
  bool raise(const std::string& busName);
  void presentNative(const MprisPlayerInfo& selected, std::string token);
  bool next(const std::string& busName);
  bool previous(const std::string& busName);
  bool playPauseActive();
  bool playActive();
  bool pauseActive();
  bool stopActive();
  bool nextActive();
  bool previousActive();
  bool seek(const std::string& busName, int64_t offsetUs);
  bool seekActive(int64_t offsetUs);
  bool setPosition(const std::string& busName, int64_t positionUs);
  bool setPositionActive(int64_t positionUs);
  bool setVolume(const std::string& busName, double volume);
  bool setVolumeActive(double volume);
  bool setShuffle(const std::string& busName, bool shuffle);
  bool setShuffleActive(bool shuffle);
  bool setLoopStatus(const std::string& busName, const std::string& loopStatus);
  bool setLoopStatusActive(const std::string& loopStatus);
  [[nodiscard]] std::optional<int64_t> position(const std::string& busName) const;
  [[nodiscard]] std::optional<int64_t> positionActive() const;
  [[nodiscard]] std::optional<double> volume(const std::string& busName) const;
  [[nodiscard]] std::optional<double> volumeActive() const;
  [[nodiscard]] std::optional<bool> shuffle(const std::string& busName) const;
  [[nodiscard]] std::optional<bool> shuffleActive() const;
  [[nodiscard]] std::optional<std::string> loopStatus(const std::string& busName) const;
  [[nodiscard]] std::optional<std::string> loopStatusActive() const;

  bool setPinnedPlayerPreference(const std::string& busName);
  void clearPinnedPlayerPreference();
  void setPreferredPlayers(std::vector<std::string> preferredBusNames);
  void setBlacklist(const std::vector<std::string>& blacklist);
  void setChangeCallback(std::function<void()> callback);
  [[nodiscard]] std::optional<std::string> pinnedPlayerPreference() const;
  [[nodiscard]] const std::vector<std::string>& preferredPlayers() const noexcept;
  [[nodiscard]] const std::vector<std::string>& blacklist() const noexcept;

private:
  void registerControlApi();
  void emitPlayersChanged();
  void emitActivePlayerChanged();
  void emitTrackChanged(const MprisPlayerInfo& player);
  void syncSignals(const std::optional<MprisPlayerInfo>& previousActive);
  void registerBusSignals();
  struct NativePresent {
    std::string owner;
    LatestRequest::Ticket epoch;
    std::string token;
  };
  [[nodiscard]] bool nativePresentCurrent(const NativePresent& request) const;
  void checkNativePresentOwner(NativePresent request, bool mprisChecked);
  void discoverPlayers();
  void scheduleDiscoveryDrain();
  void scheduleStartupRediscovery();
  void scheduleRecoveryDiscovery();
  void addOrRefreshPlayer(const std::string& busName);
  void applyPlayerSnapshot(
      const std::string& busName, const MprisPlayerInfo& info, bool hadPositionSignal, bool hadFullRefreshFailure
  );
  [[nodiscard]] bool shouldRetryPropertiesRefresh(const std::string& busName) const;
  [[nodiscard]] std::chrono::milliseconds propertiesRefreshRetryInterval(
      const std::string& busName, std::chrono::milliseconds fallback, bool usePropertiesBackoff
  ) const;
  void schedulePositionRefreshRetry(
      const std::string& busName, std::chrono::milliseconds fallback, bool usePropertiesBackoff
  );
  void refreshPlayerPosition(const std::string& busName, bool notifyChange);
  void applyPositionSample(const std::string& busName, int64_t rawPositionUs, bool notifyChange);
  void clearPlayerState(const std::string& busName);
  void removePlayer(const std::string& busName);
  void removePlayerCacheEntry(const std::string& busName);
  // Reads the next track when the current one, or the player's track list support, changed.
  void syncTrackList(const std::string& busName);
  void scheduleNextTrackRead(const std::string& busName);
  void readNextTrack(const std::string& busName);
  void setNextTrack(const std::string& busName, std::optional<MprisTrack> next);
  [[nodiscard]] MprisPlayerInfo readPlayerInfoFromProperties(
      const std::string& busName, const std::map<std::string, sdbus::Variant>& rootProps,
      const std::map<std::string, sdbus::Variant>& playerProps
  ) const;
  // The picture's address as the player gives it; empty when it is on the web and the player's sandbox has no network,
  // or the shell would send data out for it.
  [[nodiscard]] std::string artUrlOf(const std::string& busName, std::string url) const;
  mutable std::unordered_map<std::string, bool> m_fetchesArt; // by bus name; asked of the bus once
  [[nodiscard]] MprisPlayerInfo projectedPlayerInfo(const MprisPlayerInfo& player) const;
  [[nodiscard]] std::int64_t projectedPositionUs(const MprisPlayerInfo& player) const;
  [[nodiscard]] std::optional<std::string> chooseActivePlayer() const;
  [[nodiscard]] bool isBlacklisted(const MprisPlayerInfo& player) const;
  std::function<void(std::optional<sdbus::Error>)> makeAsyncReplyHandler(std::string op, std::string busName);
  std::function<void(std::optional<sdbus::Error>)>
  makeAsyncReplyHandler(std::string op, std::string busName, std::string_view method);
  [[nodiscard]] bool callPlayerMethod(const std::string& busName, const char* methodName);
  [[nodiscard]] bool canInvoke(const MprisPlayerInfo& player, const char* methodName) const;
  void dismissPlayer(const std::string& busName);

  bool onPlayPausePlayer(const std::string& busName);
  bool onPlayPlayer(const std::string& busName);
  bool onPausePlayer(const std::string& busName);
  bool onStopPlayer(const std::string& busName);
  bool onNextPlayer(const std::string& busName);
  bool onPreviousPlayer(const std::string& busName);
  bool onPlayPauseActive();
  bool onPlayActive();
  bool onPauseActive();
  bool onStopActive();
  bool onNextActive();
  bool onPreviousActive();
  bool onSeekPlayer(const std::string& busName, int64_t offsetUs);
  bool onSeekActive(int64_t offsetUs);
  bool onSetPositionPlayer(const std::string& busName, int64_t positionUs);
  bool onSetPositionActive(int64_t positionUs);
  bool onSetVolumePlayer(const std::string& busName, double volume);
  bool onSetVolumeActive(double volume);
  bool onSetShufflePlayer(const std::string& busName, bool shuffle);
  bool onSetShuffleActive(bool shuffle);
  bool onSetLoopStatusPlayer(const std::string& busName, const std::string& loopStatus);
  bool onSetLoopStatusActive(const std::string& loopStatus);
  int64_t onGetPositionPlayer(const std::string& busName) const;
  int64_t onGetPositionActive() const;
  double onGetVolumePlayer(const std::string& busName) const;
  double onGetVolumeActive() const;
  bool onGetShufflePlayer(const std::string& busName) const;
  bool onGetShuffleActive() const;
  std::string onGetLoopStatusPlayer(const std::string& busName) const;
  std::string onGetLoopStatusActive() const;
  bool onSetActivePlayerPreference(const std::string& busName);
  bool onClearActivePlayerPreference();
  bool onSetPreferredPlayers(const std::vector<std::string>& preferredBusNames);
  [[nodiscard]] std::tuple<bool, std::string, std::vector<std::string>> onGetPlayerPreferences() const;

  /// @see PipeWireService::relativeAdjustTarget
  [[nodiscard]] float relativeAdjustTarget(
      const std::string& busName, int gesture, float baseStep, float direction, float current, float maxVolume
  );
  struct RelativeAdjust {
    std::chrono::steady_clock::time_point lastAt;
    float target = 0.0F;
    int gesture = 0;
  };
  std::unordered_map<std::string, RelativeAdjust> m_relativeAdjust;

  SessionBus& m_bus;
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);
  std::unique_ptr<sdbus::IObject> m_controlObject;
  std::unique_ptr<sdbus::IProxy> m_dbusProxy;
  NameOwnerWatch m_ownerWatch;
  RequestEpoch m_nativePresentEpoch;
  std::unordered_map<std::string, std::unique_ptr<sdbus::IProxy>> m_playerProxies;
  std::unordered_map<std::string, MprisPlayerInfo> m_players;
  struct TrackList {
    // The current track the next one was last read for.
    std::string currentId;
    LatestRequest request;
    bool readScheduled = false;
    std::optional<MprisTrack> next;
  };
  std::unordered_map<std::string, TrackList> m_trackLists;
  std::unordered_map<std::string, std::string> m_logicalTrackSignatures;
  std::unordered_map<std::string, std::int64_t> m_positionOffsetsUs;
  std::unordered_map<std::string, std::uint64_t> m_positionResyncTimers;
  std::unordered_map<std::string, bool> m_pendingPositionSignalRefresh;
  std::unordered_map<std::string, bool> m_hasAuthoritativePositionSample;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastLogicalTrackChangeAt;
  std::unordered_map<std::string, std::int64_t> m_previousTrackRawPositionUs;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastSeekCommandAt;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_recentNoSignalPauseAt;
  std::unordered_map<std::string, std::int64_t> m_pendingPositionCandidateUs;
  std::unordered_map<std::string, int> m_pendingPositionCandidateMatches;
  std::unordered_map<std::string, int> m_positionCandidateMisses;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_pendingPositionCandidateAt;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastPositionSampleAt;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastPropertiesUpdate;
  std::unordered_map<std::string, TimerManager::TimerId> m_propertiesRefreshTimers;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastPlayingUpdate;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_lastStrongMetadataUpdate;
  std::unordered_map<std::string, int> m_playerPropertiesFailures;
  struct PropertiesRetry {
    retry::Backoff backoff;
    std::chrono::milliseconds interval{};
  };
  std::unordered_map<std::string, PropertiesRetry> m_playerPropertiesRetry;
  std::unordered_set<std::string> m_stoppedPlayers;
  std::deque<std::string> m_pendingDiscoveryBusNames;
  std::string m_lastActivePlayer;
  std::string m_lastEmittedActivePlayer;
  std::optional<std::string> m_pinnedPlayerPreference;
  std::vector<std::string> m_preferredPlayers;
  std::vector<std::string> m_blacklist;
  std::function<void()> m_changeCallback;
  int m_startupRediscoveryPassesRemaining = 4;
  Timer m_recoveryTimer;
  retry::Backoff m_recoveryBackoff{std::chrono::milliseconds(500), std::chrono::seconds(30)};
  bool m_discoveryDrainScheduled = false;
};
