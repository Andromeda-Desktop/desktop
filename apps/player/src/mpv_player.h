#pragma once

#include "core/latest_request.h"
#include "core/poll_source.h"
#include "core/sys/sys.h"
#include "cut_view.h"
#include "transport_progress.h"
#include "video_scaling.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <thread>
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
    std::string file; // an external track's file name
    bool forced = false;
    bool hearingImpaired = false;
    int channels = 0; // as the container states it; 0 when unknown
  };

  struct SubtitleStyle {
    enum class Font { Default, Sans, Serif, Mono };
    enum class Edge { Default, Plain, Outline, Background };
    Font font = Font::Default;
    int size = 100; // percent of mpv's own size
    static constexpr int kSmallest = 70;
    static constexpr int kLargest = 160;
    Edge edge = Edge::Default;
    // Percent of the screen height above (below when negative) the track's own position. mpv keeps about 6% below
    // text subtitles: lower than kLowest would push them off the screen.
    int lift = 0;
    static constexpr int kLowest = -5;
    static constexpr int kHighest = 40;
    [[nodiscard]] const char* family() const;
    bool operator==(const SubtitleStyle&) const = default;
  };
  [[nodiscard]] const SubtitleStyle& subtitleStyle() const { return m_style; }
  bool setSubtitleStyle(SubtitleStyle style);
  [[nodiscard]] bool subtitleBoxSupported() const { return !m_defaultBorder.empty(); }

  struct Chapter {
    double start = 0.0;
    std::string title;
  };
  struct Output {
    std::string id;
    std::string description;
  };
  static constexpr double kMinRate = 0.5;
  static constexpr double kMaxRate = 2.0;

  // What plays again at its end: nothing, the file, or the whole queue.
  enum class Repeat : std::uint8_t { Off, One, All };

  struct SeekRange {
    double start;
    double end;
    [[nodiscard]] bool contains(double time) const { return start <= time && time <= end; }
  };
  struct State {
    std::string path;
    std::string title;
    double duration = 0.0; // seconds; 0 until known
    double position = 0.0;
    bool positionKnown = false; // false while a file loads or leaves: its position reads 0 then
    double cachedUntil = 0.0;
    bool seekable = false;
    bool partiallySeekable = false;
    std::vector<SeekRange> seekRanges;
    [[nodiscard]] bool fullSeek() const { return seekable && !partiallySeekable; }
    [[nodiscard]] bool canSeek() const { return !idle && (fullSeek() ? duration > 0.0 : !seekRanges.empty()); }
    [[nodiscard]] bool canScrub() const { return canSeek() && duration > 0.0; }
    [[nodiscard]] bool canSeekTo(double time) const;
    [[nodiscard]] double bufferedUntil() const;
    [[nodiscard]] TransportProgress progress() const { return {position, duration, eof && !idle}; }
    bool paused = true;
    bool idle = true;      // nothing loaded
    bool hasVideo = false;
    std::int64_t width = 0; // video size in pixels
    std::int64_t height = 0;
    double volume = 100.0;
    double subtitleDelay = 0.0;
    bool muted = false;
    bool eof = false;
    std::int64_t queuePos = -1; // index in mpv's playlist
    std::int64_t queueCount = 0;
    std::vector<std::string> queue; // the paths in mpv's playlist, in playing order
    bool shuffled = false;
    RequestEpoch media;
    std::vector<Track> tracks;
    std::vector<Chapter> chapters;
    std::uint64_t chapterRevision = 0;
    std::vector<Output> outputs;
    std::string output;
    double speed = 1.0;
    Repeat repeat = Repeat::Off;
    bool soundless = false;       // no sound output opened: a song waits, a video runs without sound
    std::uint64_t soundFails = 0; // counts the tries to open one that failed
  };

  MpvPlayer();
  ~MpvPlayer() override;

  MpvPlayer(const MpvPlayer&) = delete;
  MpvPlayer& operator=(const MpvPlayer&) = delete;

  // Loads libmpv and creates the core; false when libmpv is missing. vo=libmpv: frames go to a render context.
  bool initialize();
  [[nodiscard]] bool seekPending() const noexcept {
    return m_seekPhase != SeekPhase::Idle && m_seekPhase != SeekPhase::CacheAccepted;
  }
  [[nodiscard]] bool ready() const noexcept { return m_mpv != nullptr; }
  [[nodiscard]] mpv_handle* handle() const noexcept { return m_mpv; }
  [[nodiscard]] const MpvLib* lib() const noexcept { return m_lib; }

  // True means mpv accepted the asynchronous command, not that the media decoded.
  enum class LoadMode { ReplaceAndPlay, ReplaceAndHold, PrepareHandoff };
  enum class Handoff { None, Loading, Loaded, Ready, Failed };
  [[nodiscard]] Handoff handoff() const noexcept { return m_handoff; }
  [[nodiscard]] bool finishHandoffFrom(MpvPlayer& previous);
  [[nodiscard]] bool parkedForHandoff() const;
  bool load(const std::string& path, double startSeconds, LoadMode mode = LoadMode::ReplaceAndPlay);
  bool append(const std::string& path, double startSeconds = 0.0);
  // Puts files around the one playing, which goes on undisturbed. Until the next load every file of the queue starts at
  // its `start(path)`, asked each time it opens: the place it was left at may have moved since.
  void surround(const std::vector<std::string>& before, const std::vector<std::string>& after,
                std::function<double(const std::string&)> start);
  void playAt(std::size_t index);
  // Puts files behind the playing one, before the rest of the queue.
  void playNext(const std::vector<std::string>& paths);
  // The playing file first, then the others in a random order; off brings the old order back.
  void setShuffled(bool shuffled);
  // Off: each file of the queue stops on its last frame, as the last one always does.
  void setAutoAdvance(bool advance);
  bool append(std::span<const std::string> paths);
  // A queue (album, playlist) as mpv's playlist: gapless joins, ReplayGain per album or per track.
  void loadList(const std::vector<std::string>& paths, bool albumGain, std::size_t start = 0, bool shuffled = false);
  // The queue of the last start: it stands at `start`, `seconds` in, and waits for Play.
  void loadListPaused(const std::vector<std::string>& paths, bool albumGain, std::size_t start, double seconds, bool shuffled);
  // Another order around the playing file, which goes on undisturbed and is `paths[current]` then.
  void reorder(const std::vector<std::string>& paths, std::size_t current, bool shuffled);
  void insert(const std::vector<std::string>& paths, std::size_t at);
  void moveEntry(std::size_t from, std::size_t to); // before the one at `to`
  void removeEntry(std::size_t index);
  // Asked of mpv itself; the state follows a moment later. -1: none.
  [[nodiscard]] std::int64_t queuePosition() const;
  void next();
  void previous();
  bool setPaused(bool paused);
  void togglePause() { setPaused(!m_state.paused); }
  void seekTo(double seconds);
  void seekBy(double seconds);
  void setVolume(double volume);
  void stop();
  // Off -> each subtitle track -> off.
  void cycleSubtitles();
  // Seconds the subtitles come later than they say.
  void setSubtitleDelay(double seconds);
  [[nodiscard]] double timeNow() const; // of the picture on screen, not that of the last event
  void selectTrack(TrackKind kind, std::int64_t id);
  void addSubtitle(const std::string& path);
  void toggleMute();
  void setSpeed(double speed);
  void setRepeat(Repeat repeat);
  // Normal speed and no repeat. Both are set from the video controls: music has no button that shows or ends them.
  void resetModes();
  void setOutput(const std::string& id);
  // The lowest the bottom of a subtitle may sit, in percent of the video area's height from its top.
  void setSubtitleCeiling(int percent = 150);
  // The pixels the video is drawn into: mpv resizes the picture with the cheapest filter that keeps its detail there.
  void setViewSize(int width, int height);
  // How the video is shown: turned by quarters clockwise more than its file asks for, a part of its stored pixels (none:
  // all), and what stays free around it as shares of the view: left, top, right, bottom.
  struct Framing {
    int turns = 0;
    std::optional<video_cut::StoredRect> crop;
    std::array<float, 4> free{};
    bool operator==(const Framing&) const = default;
  };
  void setFraming(const Framing& framing);
  // A paused, local-only software frame on a worker, independent of the playing handle.
  [[nodiscard]] static std::vector<std::uint8_t> preview(const std::string& path, int second, int width, int height);

  [[nodiscard]] const State& state() const noexcept { return m_state; }
  // Of the newest video whose picture is known.
  [[nodiscard]] const VideoShape& shape() const noexcept { return m_shape; }
  // After any property change; `seeked` is true for a seek the user or MPRIS made (MPRIS Seeked).
  void setChangedCallback(std::function<void(bool seeked)> callback) { m_onChanged = std::move(callback); }

  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

protected:
  void doAddPollFds(std::vector<pollfd>& fds) override;

private:
  enum class SeekPhase { Idle, Held, Requested, CacheRequested, CacheAccepted, Restart };
  void seek(double seconds, bool relative);
  void clearSeekState();
  void onProperty(std::uint64_t id, const mpv_event_property& property);
  bool command(std::initializer_list<const char*> args, std::uint64_t request = 0);
  bool loadFile(const std::string& path, const char* mode, double startSeconds, std::uint64_t request = 0);
  void leaveEnd();
  bool startList(const std::vector<std::string>& paths, bool albumGain, std::size_t start);
  bool syncCommand(std::initializer_list<const char*> args);
  bool loadQueue(std::span<const std::string> paths, const char* mode, bool wait = false);
  void askStart(std::function<double(const std::string&)> start);

  const MpvLib* m_lib = nullptr;
  mpv_handle* m_mpv = nullptr;
  sys::WakeFd m_wake;
  Handoff m_handoff = Handoff::None;
  std::int64_t m_handoffEntry = 0; // Tagged first loadfile reply, not a file name or row index.
  bool m_submittedMedia = false; // The playlist snapshot can still look empty after loadfile was accepted.
  bool m_monitoringOutputs = false;
  bool m_videoTrack = false;
  bool m_albumArt = false;
  bool m_hasCaptions = false;
  int m_subtitleCeiling = 150;
  bool m_autoAdvance = true;
  bool m_repeatOne = false;
  bool m_repeatAll = false;
  SubtitleStyle m_style;
  std::string m_defaultFont;
  std::string m_defaultBorder;
  std::string m_defaultBackground;
  const char* m_outlineProperty = "sub-outline-size";
  double m_defaultOutline = 0.0;
  double m_defaultShadow = 0.0;
  static constexpr double kBoxMargin = 6.0;
  double m_defaultSize = 0.0;
  double m_captionBase = -1.0;
  double m_captionMargin = 0.0; // sub-margin-y: mpv's gap under a text subtitle, in 1/720 of the window height
  double m_captionRequested = -1.0;
  void updateScaling();
  bool m_ownScaling = true; // false when ANDROMEDA_PLAYER_MPV_OPTIONS names a filter or places the picture
  VideoShape m_shape;
  Framing m_framing;
  VideoScaling m_scaling = VideoScaling::Standard;
  int m_viewWidth = 0;
  int m_viewHeight = 0;
  std::array<std::string, 6> m_standardScaling; // mpv's own values, in the order of kScalingOptions
  void checkSound();
  bool m_soundRetry = false; // Play waits for the output it asked for
  LatestRequest m_seekRequest;
  SeekPhase m_seekPhase = SeekPhase::Idle;
  bool m_opens = false;    // the file has not played from its start place yet
  // Asked for while the file opens, when mpv refuses it (SeekPhase::Held): it runs once the file plays.
  struct HeldSeek {
    double seconds = 0.0;
    bool relative = false;
  } m_heldSeek;
  State m_state;
  std::function<void(bool)> m_onChanged;
  std::function<double(const std::string&)> m_startOf;
  bool m_startHook = false;
  void startWhereLeft();
  // mpv holds a file with a video until it is known whether Vulkan decodes on a graphics card.
  void chooseDecoders(std::uint64_t hook);
  void useDecoders(bool softwareVulkan);
  [[nodiscard]] bool opensVideo() const;
  std::optional<std::uint64_t> m_heldHook;
  std::thread m_vulkanQuestion;
};
