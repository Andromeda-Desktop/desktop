#pragma once

#include "core/latest_request.h"
#include "core/poll_source.h"
#include "core/sys/sys.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct MpvLib;
struct mpv_handle;
struct mpv_event_property;

// One libmpv instance. mpv wakes the loop through a sys::WakeFd; dispatch() drains its events on the loop thread and
// keeps a snapshot of the observed properties.
class MpvPlayer final : public PollSource {
public:
  enum class TrackKind { Audio, Subtitle };
  struct Track {
    TrackKind kind;
    std::int64_t id;
    std::string language;
    std::string title;
    bool selected;
    bool external;
  };

  struct State {
    std::string path;
    std::string title;
    double duration = 0.0; // seconds; 0 until known
    double position = 0.0;
    bool paused = true;
    bool idle = true;      // nothing loaded
    bool hasVideo = false;
    std::int64_t width = 0; // video size in pixels
    std::int64_t height = 0;
    double volume = 100.0;
    bool muted = false;
    bool eof = false;
    bool seekable = false; // mpv's `seekable`: a seek on a file that is not would never be answered by a restart
    std::int64_t queuePos = -1; // index in mpv's playlist
    std::int64_t queueCount = 0;
    RequestEpoch media;
    std::vector<Track> tracks;
  };

  MpvPlayer();
  ~MpvPlayer() override;

  MpvPlayer(const MpvPlayer&) = delete;
  MpvPlayer& operator=(const MpvPlayer&) = delete;

  // Loads libmpv and creates the core; false when libmpv is missing. vo=libmpv: frames go to a render context.
  bool initialize();
  [[nodiscard]] bool seekPending() const noexcept { return m_seekPending; }
  [[nodiscard]] bool ready() const noexcept { return m_mpv != nullptr; }
  [[nodiscard]] mpv_handle* handle() const noexcept { return m_mpv; }
  [[nodiscard]] const MpvLib* lib() const noexcept { return m_lib; }

  void load(const std::string& path, double startSeconds);
  // A queue (album, playlist) as mpv's playlist: gapless joins, ReplayGain per album or per track.
  void loadList(const std::vector<std::string>& paths, bool albumGain, std::size_t start = 0);
  void next();
  void previous();
  void setPaused(bool paused);
  void togglePause() { setPaused(!m_state.paused); }
  void seekTo(double seconds);
  void seekBy(double seconds);
  void setVolume(double volume);
  void stop();
  // Off -> each subtitle track -> off.
  void cycleSubtitles();
  void selectTrack(TrackKind kind, std::int64_t id);
  void addSubtitle(const std::string& path);
  void toggleMute();

  [[nodiscard]] const State& state() const noexcept { return m_state; }
  // After any property change; `seeked` is true for a seek the user or MPRIS made (MPRIS Seeked).
  void setChangedCallback(std::function<void(bool seeked)> callback) { m_onChanged = std::move(callback); }

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  void seek(double seconds, const char* mode);
  void onProperty(std::uint64_t id, const mpv_event_property& property);
  bool command(std::initializer_list<const char*> args, std::uint64_t request = 0);

  const MpvLib* m_lib = nullptr;
  mpv_handle* m_mpv = nullptr;
  sys::WakeFd m_wake;
  bool m_voConfigured = false;
  bool m_albumArt = false;
  LatestRequest m_seekRequest;
  bool m_seekPending = false;
  bool m_seekAccepted = false;
  State m_state;
  std::function<void(bool)> m_onChanged;
};
