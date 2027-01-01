#include "mpv_player.h"

#include "core/log.h"
#include "mpv_lib.h"
#include "software_vulkan.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <optional>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>
#if !defined(__APPLE__)
#include "protocols/ipc_channel.h"
#endif

namespace {
  constexpr Logger kLog("mpv");
  constexpr std::uint64_t kPrepareLoad = UINT64_MAX;
  constexpr std::uint64_t kDecoderHook = 1;
  constexpr const char* kPlaylistStart = "playlist-start";

  // `paths` as one playlist for loadlist.
  std::string playlistText(std::span<const std::string> paths) {
    std::string text = "#EXTM3U\n";
    for (const std::string& path : paths) {
      const std::string entry =
          path.starts_with('/') || path.contains("://") ? path : std::filesystem::absolute(path).string();
      // A line break ends an entry, and mpv drops the spaces at its end.
      if (entry.find_first_of("\r\n") == std::string::npos && !entry.ends_with(' ') && !entry.ends_with('\t')) {
        text += entry;
      } else {
        text += "file://";
        for (const char c : entry) {
          if (std::string_view("%\r\n\t ").contains(c)) {
            text += std::format("%{:02X}", static_cast<unsigned char>(c));
          } else {
            text += c;
          }
        }
      }
      text += '\n';
    }
    return text;
  }

  std::int64_t submittedEntry(const mpv_event_command* reply) {
    if (reply && reply->result.format == MPV_FORMAT_NODE_MAP && reply->result.u.list) {
      const auto& fields = *reply->result.u.list;
      for (int i = 0; i < fields.num; ++i) {
        if (std::string_view(fields.keys[i]) == "playlist_entry_id" && fields.values[i].format == MPV_FORMAT_INT64) {
          return fields.values[i].u.int64;
        }
      }
    }
    return 0;
  }

  enum Observed : std::uint64_t { kPath = 1, kTitle, kDuration, kPosition, kPause, kIdle, kVideoTrack, kAlbumArt, kTracks, kQueuePos, kQueueCount, kWidth, kHeight, kVolume, kMute, kEof,
                                  kChapters, kOutputs, kOutput, kSpeed, kRepeat, kRepeatAll, kQueue, kSeekable, kPartial, kCache, kSound,
                                  kVideoParams };

  // Whether mpv may start its PipeWire driver. Without a server the driver stops PipeWire's thread while that thread
  // starts, and once in some hundred times the stop never returns (seen in PipeWire 1.6.2): the player freezes. The
  // places are those of PipeWire's own client.
  bool pipewireAnswers() {
#if defined(__APPLE__)
    return true; // mpv has no such driver here
#else
    const auto text = [](const char* name) {
      const char* value = std::getenv(name);
      return std::string(value != nullptr ? value : "");
    };
    const std::string remote = text("PIPEWIRE_REMOTE");
    const std::string name = remote.empty() ? "pipewire-0" : remote;
    const std::string own = text("PIPEWIRE_RUNTIME_DIR");
    if (name.starts_with('/')) {
      return ipc::unixPathListens(name);
    }
    const std::string dir = own.empty() ? text("XDG_RUNTIME_DIR") : own;
    return (!dir.empty() && ipc::unixPathListens(dir + "/" + name)) || ipc::unixPathListens("/run/pipewire/" + name);
#endif
  }

  constexpr std::array<const char*, 6> kScalingOptions = {
      "scale", "dscale", "cscale", "correct-downscaling", "linear-downscaling", "sigmoid-upscaling",
  };

  // They change the size the picture is shown at, which VideoShape does not know.
  constexpr std::array<std::string_view, 12> kPlacingOptions = {
      "video-zoom",
      "panscan",
      "video-crop",
      "video-aspect-override",
      "video-scale-x",
      "video-scale-y",
      "video-unscaled",
      "keepaspect",
      "video-margin-ratio-left",
      "video-margin-ratio-right",
      "video-margin-ratio-top",
      "video-margin-ratio-bottom",
  };

  // mpv draws in one pass, straight from the decoded planes, only when every filter is bilinear and these three are off.
  std::array<const char*, 6> scalingValues(VideoScaling scaling) {
    switch (scaling) {
    case VideoScaling::Shrink:
      return {"bilinear", "hermite", "bilinear", "yes", "no", "no"};
    case VideoScaling::Enlarge:
      return {"lanczos", "bilinear", "bilinear", "no", "no", "no"};
    case VideoScaling::Direct:
    case VideoScaling::Standard:
      break;
    }
    return {"bilinear", "bilinear", "bilinear", "no", "no", "no"};
  }

  VideoShape readShape(const mpv_node* node) {
    VideoShape shape;
    if (node == nullptr || node->format != MPV_FORMAT_NODE_MAP) {
      return shape;
    }
    const auto& map = *node->u.list;
    for (int i = 0; i < map.num; ++i) {
      const std::string_view key = map.keys[i];
      const auto& value = map.values[i];
      if (value.format == MPV_FORMAT_INT64) {
        if (key == "w") {
          shape.width = value.u.int64;
        } else if (key == "h") {
          shape.height = value.u.int64;
        } else if (key == "dw") {
          shape.shownWidth = value.u.int64;
        } else if (key == "dh") {
          shape.shownHeight = value.u.int64;
        } else if (key == "rotate") {
          shape.rotation = value.u.int64;
        }
      } else if (key == "gamma" && value.format == MPV_FORMAT_STRING) {
        const std::string_view gamma = value.u.string;
        shape.hdr = gamma == "pq" || gamma == "hlg";
      }
    }
    return shape;
  }

  template <typename T, typename Read>
  std::vector<T> readList(const mpv_node* node, Read read) {
    std::vector<T> items;
    if (node == nullptr || node->format != MPV_FORMAT_NODE_ARRAY) {
      return items;
    }
    const auto& list = *node->u.list;
    for (int i = 0; i < list.num; ++i) {
      if (list.values[i].format != MPV_FORMAT_NODE_MAP) {
        continue;
      }
      const auto& fields = *list.values[i].u.list;
      const auto field = [&](std::string_view name, mpv_format format) -> const mpv_node* {
        for (int j = 0; j < fields.num; ++j) {
          if (fields.values[j].format == format && fields.keys[j] == name) {
            return &fields.values[j];
          }
        }
        return nullptr;
      };
      const auto text = [&](std::string_view name) -> std::string {
        const auto* value = field(name, MPV_FORMAT_STRING);
        return value != nullptr ? value->u.string : "";
      };
      read(items, field, text);
    }
    return items;
  }

  void readCache(MpvPlayer::State& state, const mpv_node* node) {
    state.cachedUntil = 0.0;
    state.seekRanges.clear();
    if (!node || node->format != MPV_FORMAT_NODE_MAP) {
      return;
    }
    const auto& map = *node->u.list;
    for (int i = 0; i < map.num; ++i) {
      const std::string_view key = map.keys[i];
      const auto& value = map.values[i];
      if (key == "cache-end" && value.format == MPV_FORMAT_DOUBLE && std::isfinite(value.u.double_)) {
        state.cachedUntil = value.u.double_;
      } else if (key == "seekable-ranges") {
        state.seekRanges = readList<MpvPlayer::SeekRange>(&value, [](auto& ranges, const auto& field, const auto&) {
          const auto* start = field("start", MPV_FORMAT_DOUBLE);
          const auto* end = field("end", MPV_FORMAT_DOUBLE);
          if (start && end && std::isfinite(start->u.double_) && std::isfinite(end->u.double_)
              && end->u.double_ > start->u.double_ && end->u.double_ > 0.0) {
            ranges.push_back({start->u.double_, end->u.double_});
          }
        });
      }
    }
  }

  std::vector<MpvPlayer::Track> readTracks(const mpv_node* node) {
    return readList<MpvPlayer::Track>(node, [](auto& tracks, const auto& field, const auto& text) {
      const auto* id = field("id", MPV_FORMAT_INT64);
      const std::string type = text("type");
      if (id == nullptr || id->u.int64 <= 0 || (type != "sub" && type != "audio")) {
        return;
      }
      const auto flag = [&](std::string_view name) {
        const auto* value = field(name, MPV_FORMAT_FLAG);
        return value != nullptr && value->u.flag != 0;
      };
      const auto* channels = field("demux-channel-count", MPV_FORMAT_INT64);
      const bool external = flag("external");
      const std::string filename = text("external-filename");
      tracks.push_back({.kind = type == "sub" ? MpvPlayer::TrackKind::Subtitle : MpvPlayer::TrackKind::Audio,
                        .id = id->u.int64, .language = text("lang"), .title = text("title"),
                        .selected = flag("selected"), .external = external,
                        .file = external && !filename.empty() ? std::filesystem::path(filename).filename().string() : "",
                        .forced = flag("forced"), .hearingImpaired = flag("hearing-impaired"),
                        .channels = channels != nullptr && channels->u.int64 > 0 && channels->u.int64 <= 64
                            ? static_cast<int>(channels->u.int64) : 0});
    });
  }
} // namespace

bool MpvPlayer::State::canSeekTo(double time) const {
  if (idle || !std::isfinite(time)) {
    return false;
  }
  return fullSeek() || (time >= 0.0 && std::ranges::any_of(seekRanges, [time](const auto& r) { return r.contains(time); }));
}

double MpvPlayer::State::bufferedUntil() const {
  if (fullSeek()) {
    return cachedUntil;
  }
  double end = 0.0;
  for (const auto& range : seekRanges) {
    if (range.contains(position)) {
      end = std::max(end, range.end);
    }
  }
  return end;
}

MpvPlayer::MpvPlayer() = default;

MpvPlayer::~MpvPlayer() {
  if (m_vulkanQuestion.joinable()) {
    m_vulkanQuestion.join();
  }
  if (m_mpv != nullptr) {
    m_lib->setWakeupCallback(m_mpv, nullptr, nullptr);
    m_lib->terminateDestroy(m_mpv);
  }
}

bool MpvPlayer::initialize() {
  if (m_mpv != nullptr) {
    return true;
  }
  m_lib = MpvLib::get();
  if (m_lib == nullptr) {
    return false;
  }
  m_mpv = m_lib->create();
  if (m_mpv == nullptr) {
    return false;
  }
  const std::pair<const char*, const char*> options[] = {
      {"vo", "libmpv"},
      {"hwdec", "auto-safe"},
      {"video-timing-offset", "0"}, // frames arrive at their display time: rendering never waits on the UI loop
      {"keep-open", "yes"}, // the last frame stays at the end; eof-reached reports it
      {"sub-auto", "fuzzy"}, // external subtitles next to the file whose name starts like it
      // mpv's own list without lrc: those are the words of a song, and the Player shows them itself.
      {"sub-auto-exts", "ass,idx,mks,pgs,rt,sbv,scc,smi,srt,ssa,sub,sup,utf,utf-8,utf8,vtt"},
      {"gapless-audio", "yes"},
      {"audio-display", "no"}, // the Now Playing panel draws the cover; mpv would show it as video over the panel
      {"prefetch-playlist", "yes"}, // opens the next file before the current one ends: gapless albums
      {"replaygain", "album"},
      {"input-default-bindings", "no"},
      {"input-vo-keyboard", "no"},
      {"osc", "no"},
      {"terminal", "no"},
      {"audio-client-name", "andromeda-player"},
      {"audio-fallback-to-null", "yes"}, // else each file ends at once and the whole queue rushes by; see checkSound()
      {"msg-level", "all=warn"},
  };
  for (const auto& [name, value] : options) {
    if (const int err = m_lib->setOptionString(m_mpv, name, value); err < 0) {
      kLog.warn("mpv option {}={}: {}", name, value, m_lib->errorString(err));
    }
  }
  if (!pipewireAnswers()) {
    kLog.info("no PipeWire server: sound goes to PulseAudio or ALSA");
    m_lib->setOptionString(m_mpv, "ao", "pulse,alsa");
  }
  // Extra mpv options for power users and tests, "name=value,name=value" (e.g. ao=pcm,ao-pcm-file=/tmp/out.wav).
  if (const char* extra = std::getenv("ANDROMEDA_PLAYER_MPV_OPTIONS"); extra != nullptr) {
    // A comma starts a new option only before "name="; otherwise it belongs to the value (ao=pipewire,alsa).
    std::vector<std::string> items;
    std::string_view rest = extra;
    while (!rest.empty()) {
      const auto comma = rest.find(',');
      std::string_view item = rest.substr(0, comma);
      rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
      while (!item.empty() && item.front() == ' ') {
        item.remove_prefix(1);
      }
      const auto eq = item.find('=');
      const bool startsOption = eq != std::string_view::npos && eq > 0
          && item.substr(0, eq).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
      if (startsOption || items.empty()) {
        items.emplace_back(item);
      } else {
        items.back() += ',';
        items.back() += item;
      }
    }
    for (const std::string& item : items) {
      const auto eq = item.find('=');
      if (eq == std::string::npos) {
        kLog.warn("ANDROMEDA_PLAYER_MPV_OPTIONS: {} has no value", item);
        continue;
      }
      const std::string name = item.substr(0, eq);
      const std::string value = item.substr(eq + 1);
      m_ownScaling = m_ownScaling
          && !std::ranges::contains(kScalingOptions, std::string_view(name))
          && !std::ranges::contains(kPlacingOptions, std::string_view(name));
      if (const int err = m_lib->setOptionString(m_mpv, name.c_str(), value.c_str()); err < 0) {
        kLog.warn("mpv option {}={}: {}", name, value, m_lib->errorString(err));
      }
    }
  }
  if (const int err = m_lib->initialize(m_mpv); err < 0) {
    kLog.warn("mpv_initialize: {}", m_lib->errorString(err));
    m_lib->terminateDestroy(m_mpv);
    m_mpv = nullptr;
    return false;
  }
  if (m_lib->getProperty(m_mpv, "sub-pos", MPV_FORMAT_DOUBLE, &m_captionBase) >= 0) {
    m_captionRequested = m_captionBase;
  }
  m_lib->getProperty(m_mpv, "sub-margin-y", MPV_FORMAT_DOUBLE, &m_captionMargin);
  const auto readString = [this](const char* name) {
    char* raw = nullptr;
    if (m_lib->getProperty(m_mpv, name, MPV_FORMAT_STRING, &raw) < 0 || raw == nullptr) {
      return std::string{};
    }
    std::string value(raw);
    m_lib->free(raw);
    return value;
  };
  std::ranges::transform(kScalingOptions, m_standardScaling.begin(), readString);
  m_defaultFont = readString("sub-font");
  m_defaultBorder = readString("sub-border-style");
  m_defaultBackground = readString("sub-back-color");
  m_lib->getProperty(m_mpv, "sub-font-size", MPV_FORMAT_DOUBLE, &m_defaultSize);
  m_lib->getProperty(m_mpv, "sub-shadow-offset", MPV_FORMAT_DOUBLE, &m_defaultShadow);
  if (m_lib->getProperty(m_mpv, m_outlineProperty, MPV_FORMAT_DOUBLE, &m_defaultOutline) < 0) {
    m_outlineProperty = "sub-border-size";
    m_lib->getProperty(m_mpv, m_outlineProperty, MPV_FORMAT_DOUBLE, &m_defaultOutline);
  }
  const std::pair<std::uint64_t, std::pair<const char*, mpv_format>> props[] = {
      {kPath, {"path", MPV_FORMAT_STRING}},          {kTitle, {"media-title", MPV_FORMAT_STRING}},
      {kDuration, {"duration", MPV_FORMAT_DOUBLE}},  {kPosition, {"time-pos", MPV_FORMAT_DOUBLE}},
      {kSeekable, {"seekable", MPV_FORMAT_FLAG}},   {kPartial, {"partially-seekable", MPV_FORMAT_FLAG}},
      {kCache, {"demuxer-cache-state", MPV_FORMAT_NODE}},
      {kPause, {"pause", MPV_FORMAT_FLAG}},          {kIdle, {"idle-active", MPV_FORMAT_FLAG}},
      {kWidth, {"width", MPV_FORMAT_INT64}},           {kVideoTrack, {"current-tracks/video/id", MPV_FORMAT_INT64}},
      {kAlbumArt, {"current-tracks/video/albumart", MPV_FORMAT_FLAG}},
      {kTracks, {"track-list", MPV_FORMAT_NODE}}, {kChapters, {"chapter-list", MPV_FORMAT_NODE}},
      {kOutput, {"audio-device", MPV_FORMAT_STRING}},
      {kSpeed, {"speed", MPV_FORMAT_DOUBLE}}, {kRepeat, {"loop-file", MPV_FORMAT_STRING}},
      {kRepeatAll, {"loop-playlist", MPV_FORMAT_STRING}}, {kQueue, {"playlist", MPV_FORMAT_NODE}},
      {kQueuePos, {"playlist-pos", MPV_FORMAT_INT64}},  {kQueueCount, {"playlist-count", MPV_FORMAT_INT64}},
      {kHeight, {"height", MPV_FORMAT_INT64}},       {kVolume, {"volume", MPV_FORMAT_DOUBLE}},
      {kMute, {"mute", MPV_FORMAT_FLAG}},            {kEof, {"eof-reached", MPV_FORMAT_FLAG}},
      {kSound, {"current-ao", MPV_FORMAT_STRING}},     {kVideoParams, {"video-out-params", MPV_FORMAT_NODE}},
  };
  for (const auto& [id, prop] : props) {
    m_lib->observeProperty(m_mpv, id, prop.first, prop.second);
  }
  if (readString("hwdec") == "auto-safe") {
    if (const auto software = software_vulkan::known()) {
      useDecoders(*software);
    } else if (const int err = m_lib->hookAdd(m_mpv, kDecoderHook, "on_preloaded", 0); err < 0) {
      kLog.warn("mpv_hook_add: {}", m_lib->errorString(err));
    }
  }
  // Runs on mpv threads: only the wake signal is safe here.
  m_lib->setWakeupCallback(
      m_mpv, [](void* data) { static_cast<const sys::WakeFd*>(data)->signal(); }, &m_wake
  );
  return true;
}

void MpvPlayer::doAddPollFds(std::vector<pollfd>& fds) {
  if (m_wake.valid()) {
    fds.push_back({.fd = m_wake.pollFd(), .events = POLLIN, .revents = 0});
  }
}

void MpvPlayer::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  if (m_mpv == nullptr) {
    return;
  }
  m_wake.drain();
  bool changed = false;
  bool seeked = false;
  for (;;) {
    const mpv_event* event = m_lib->waitEvent(m_mpv, 0);
    if (event->event_id == MPV_EVENT_NONE) {
      break;
    }
    switch (event->event_id) {
    case MPV_EVENT_PROPERTY_CHANGE:
      onProperty(event->reply_userdata, *static_cast<const mpv_event_property*>(event->data));
      changed = true;
      break;
    case MPV_EVENT_COMMAND_REPLY:
      if (event->reply_userdata == kPrepareLoad) {
        if (m_handoff != Handoff::None) {
          m_handoffEntry = event->error < 0 ? 0 : submittedEntry(static_cast<const mpv_event_command*>(event->data));
          if (m_handoffEntry <= 0) {
            m_handoff = Handoff::Failed;
          }
          changed = true;
        }
      } else if (m_seekRequest.current({event->reply_userdata})) {
        if (event->error < 0) {
          m_seekPhase = SeekPhase::Idle;
          changed = true;
        } else if (m_seekPhase == SeekPhase::Requested) {
          m_seekPhase = SeekPhase::Restart;
        } else if (m_seekPhase == SeekPhase::CacheRequested) {
          m_seekPhase = SeekPhase::CacheAccepted;
          changed = true;
        }
      }
      break;
    case MPV_EVENT_SEEK:
      // A cache miss can reply success without a seek or a restart. Only the seek event may hold the clock.
      if (m_seekPhase == SeekPhase::CacheAccepted) {
        m_seekPhase = SeekPhase::Restart;
      }
      break;
    case MPV_EVENT_PLAYBACK_RESTART:
      checkSound(); // the outputs are open by now
      if (m_handoff == Handoff::Loaded) {
        m_handoff = Handoff::Ready;
      }
      m_opens = false;
      if (m_seekPhase == SeekPhase::Held) {
        m_seekPhase = SeekPhase::Idle;
        // The property changes of the opening can trail this event.
        const auto flag = [this](const char* name) {
          int value = 0;
          return m_lib->getProperty(m_mpv, name, MPV_FORMAT_FLAG, &value) >= 0 && value != 0;
        };
        m_state.seekable = flag("seekable");
        m_state.partiallySeekable = flag("partially-seekable");
        seek(m_heldSeek.seconds, m_heldSeek.relative);
      } else if (m_seekPhase == SeekPhase::Restart) {
        m_seekPhase = SeekPhase::Idle;
        seeked = true;
        double pos = 0.0;
        if (m_lib->getProperty(m_mpv, "time-pos", MPV_FORMAT_DOUBLE, &pos) >= 0) {
          m_state.position = pos;
        }
      }
      changed = true;
      break;
    case MPV_EVENT_QUEUE_OVERFLOW:
      if (m_handoff != Handoff::None) {
        m_handoff = Handoff::Failed;
      }
      clearSeekState();
      changed = true;
      break;
    case MPV_EVENT_HOOK: {
      const std::uint64_t hook = static_cast<const mpv_event_hook*>(event->data)->id; // mpv waits for its end
      if (event->reply_userdata == kDecoderHook) {
        chooseDecoders(hook);
        break;
      }
      startWhereLeft();
      m_lib->hookContinue(m_mpv, hook);
      break;
    }
    case MPV_EVENT_START_FILE:
      clearSeekState();
      m_opens = true;
      m_state.media.advance();
      changed = true;
      break;
    case MPV_EVENT_FILE_LOADED: {
      if (m_handoff == Handoff::Loading) {
        m_handoff = Handoff::Loaded;
      }
      // The tracks are selected by now, while their property changes still trail this event.
      std::int64_t id = 0;
      int albumArt = 0;
      m_videoTrack = m_lib->getProperty(m_mpv, "current-tracks/video/id", MPV_FORMAT_INT64, &id) >= 0;
      m_albumArt = m_lib->getProperty(m_mpv, "current-tracks/video/albumart", MPV_FORMAT_FLAG, &albumArt) >= 0
          && albumArt != 0;
      m_state.hasVideo = m_videoTrack && !m_albumArt;
      changed = true;
      break;
    }
    case MPV_EVENT_END_FILE:
      if (m_handoff != Handoff::None) {
        m_handoff = Handoff::Failed;
      }
      clearSeekState();
      m_opens = false;
      if (const auto* end = static_cast<const mpv_event_end_file*>(event->data); end->reason == MPV_END_FILE_REASON_ERROR) {
        kLog.warn("playback failed: {}", m_lib->errorString(end->error));
      }
      changed = true;
      break;
    default:
      break;
    }
  }
  if (const auto software = software_vulkan::known(); software && m_heldHook) {
    useDecoders(*software);
    m_lib->hookContinue(m_mpv, *std::exchange(m_heldHook, std::nullopt));
  }
  if (changed && m_onChanged) {
    m_onChanged(seeked);
  }
}

void MpvPlayer::chooseDecoders(std::uint64_t hook) {
  if (const auto software = software_vulkan::known()) {
    useDecoders(*software);
  } else if (opensVideo()) {
    m_heldHook = hook;
    if (!m_vulkanQuestion.joinable()) {
      m_vulkanQuestion = std::thread([this] {
        software_vulkan::ask();
        m_wake.signal();
      });
    }
    return;
  }
  m_lib->hookContinue(m_mpv, hook);
}

void MpvPlayer::useDecoders(bool softwareVulkan) {
  if (!softwareVulkan) {
    return;
  }
  // Those of auto-safe on Linux without Vulkan.
  if (const int err = m_lib->setPropertyString(m_mpv, "hwdec", "nvdec,vaapi,drm,nvdec-copy,vaapi-copy,drm-copy");
      err < 0) {
    kLog.warn("mpv hwdec: {}", m_lib->errorString(err));
  }
}

bool MpvPlayer::opensVideo() const {
  std::int64_t count = 0;
  m_lib->getProperty(m_mpv, "track-list/count", MPV_FORMAT_INT64, &count);
  for (std::int64_t i = 0; i < count; ++i) {
    int cover = 0;
    char* type = nullptr;
    m_lib->getProperty(m_mpv, std::format("track-list/{}/albumart", i).c_str(), MPV_FORMAT_FLAG, &cover);
    if (m_lib->getProperty(m_mpv, std::format("track-list/{}/type", i).c_str(), MPV_FORMAT_STRING, &type) < 0) {
      continue;
    }
    const bool video = std::string_view(type) == "video";
    m_lib->free(type);
    if (video && cover == 0) {
      return true;
    }
  }
  return false;
}

void MpvPlayer::onProperty(std::uint64_t id, const mpv_event_property& p) {
  const bool has = p.format != MPV_FORMAT_NONE && p.data != nullptr;
  const auto str = [&] { return has ? std::string(*static_cast<char**>(p.data)) : std::string(); };
  const auto dbl = [&] { return has ? *static_cast<double*>(p.data) : 0.0; };
  const auto flag = [&] { return has && *static_cast<int*>(p.data) != 0; };
  const auto i64 = [&] { return has ? *static_cast<std::int64_t*>(p.data) : std::int64_t{0}; };
  switch (id) {
  case kPath: m_state.path = str(); break;
  case kTitle: m_state.title = str(); break;
  case kDuration: m_state.duration = std::isfinite(dbl()) ? dbl() : 0.0; break;
  case kPosition:
    m_state.position = dbl();
    m_state.positionKnown = has;
    break;
  case kCache:
    readCache(m_state, has && p.format == MPV_FORMAT_NODE ? static_cast<mpv_node*>(p.data) : nullptr);
    break;
  case kPause: m_state.paused = flag(); break;
  case kIdle:
    m_state.idle = flag();
    if (m_state.idle) {
      clearSeekState();
      m_videoTrack = false;
      m_albumArt = false;
    }
    break;
  case kWidth:
    m_state.width = i64();
    break;
  // Between files both read as unset, before or after end-file; each file's values are read at its file-loaded.
  case kVideoTrack:
    if (has) {
      m_videoTrack = true;
    }
    break;
  case kAlbumArt:
    if (has) {
      m_albumArt = flag();
    }
    break;
  case kTracks: {
    m_state.tracks = readTracks(has ? static_cast<mpv_node*>(p.data) : nullptr);
    const auto selected = std::ranges::find_if(m_state.tracks, [](const Track& t) {
      return t.kind == TrackKind::Subtitle && t.selected;
    });
    m_hasCaptions = selected != m_state.tracks.end();
    setSubtitleCeiling(m_subtitleCeiling);
    if (!m_hasCaptions) {
      kLog.debug("subtitles off");
    } else {
      kLog.debug("subtitles {}", selected->id);
    }
    break;
  }
  case kChapters:
    ++m_state.chapterRevision;
    m_state.chapters = readList<Chapter>(has ? static_cast<mpv_node*>(p.data) : nullptr,
        [](auto& chapters, const auto& field, const auto& text) {
          if (const auto* start = field("time", MPV_FORMAT_DOUBLE); start && std::isfinite(start->u.double_)) {
            chapters.push_back({.start = start->u.double_, .title = text("title")});
          }
        });
    std::ranges::stable_sort(m_state.chapters, {}, &Chapter::start);
    break;
  case kOutputs: {
    const bool hadOutput = m_state.output != "auto" && std::ranges::contains(m_state.outputs, m_state.output, &Output::id);
    m_state.outputs = readList<Output>(has ? static_cast<mpv_node*>(p.data) : nullptr,
        [](auto& outputs, const auto&, const auto& text) {
          if (std::string name = text("name"); !name.empty()) {
            outputs.push_back({.id = std::move(name), .description = text("description")});
          }
        });
    // mpv lists the devices of every audio driver, highest priority first: the first driver that names a device is
    // the sound server, and its sinks are the choices. Its bare default and the other drivers repeat a sink or bypass
    // the server. Without a server ALSA comes first: its sound cards' outputs are the choices, not its software
    // plugins, the card default that repeats the system one, or the USB stream pseudo-device.
    const auto device = std::ranges::find_if(m_state.outputs, [](const Output& o) { return o.id.contains('/'); });
    const std::string driver = device != m_state.outputs.end() ? device->id.substr(0, device->id.find('/') + 1) : "";
    const auto alsaExtra = [](std::string_view id) {
      return !id.contains("CARD=") || id.starts_with("alsa/sysdefault:") || id.starts_with("alsa/usbstream:");
    };
    std::erase_if(m_state.outputs, [&driver, &alsaExtra](const Output& o) {
      return o.id != "auto" && (driver.empty() || !o.id.starts_with(driver) || (driver == "alsa/" && alsaExtra(o.id)));
    });
    // Fall back only when a previously listed device disappears, not for a custom output from the environment.
    if (hadOutput && !std::ranges::contains(m_state.outputs, m_state.output, &Output::id)) {
      setOutput("auto");
    }
    break;
  }
  case kOutput: m_state.output = str(); break;
  case kSpeed: m_state.speed = has ? dbl() : 1.0; break;
  case kRepeat:
  case kRepeatAll:
    (id == kRepeat ? m_repeatOne : m_repeatAll) = str() == "inf";
    m_state.repeat = m_repeatOne ? Repeat::One : m_repeatAll ? Repeat::All : Repeat::Off;
    break;
  case kQueue:
    m_state.queue = readList<std::string>(has && p.format == MPV_FORMAT_NODE ? static_cast<mpv_node*>(p.data) : nullptr,
        [](auto& queue, const auto& /*field*/, const auto& text) { queue.push_back(text("filename")); });
    break;
  case kQueuePos: m_state.queuePos = has ? i64() : -1; break;
  case kSound: checkSound(); break;
  case kQueueCount: m_state.queueCount = i64(); break;
  case kHeight: m_state.height = i64(); break;
  case kVideoParams:
    // Unset between two files: the filters stay until the next picture's shape is known.
    if (const VideoShape shape = readShape(has ? static_cast<mpv_node*>(p.data) : nullptr); shape != VideoShape{}) {
      m_shape = shape;
      updateScaling();
    }
    break;
  case kVolume: m_state.volume = dbl(); break;
  case kMute: m_state.muted = flag(); break;
  case kEof: m_state.eof = flag(); break;
  case kSeekable:
    if (m_state.seekable && !flag() && m_seekPhase != SeekPhase::Held) {
      m_seekPhase = SeekPhase::Idle;
    }
    m_state.seekable = flag();
    break;
  case kPartial: m_state.partiallySeekable = flag(); break;
  default: break;
  }
  // The selected video track is known when the file opens, before the first frame; a cover picture is not video.
  m_state.hasVideo = m_videoTrack && !m_albumArt;
}

void MpvPlayer::cycleSubtitles() {
  if (m_mpv != nullptr && std::ranges::contains(m_state.tracks, TrackKind::Subtitle, &Track::kind)) {
    command({"cycle", "sid"});
  }
}

void MpvPlayer::setSubtitleDelay(double seconds) {
  if (m_mpv != nullptr && std::exchange(m_state.subtitleDelay, seconds) != seconds) {
    command({"set", "sub-delay", std::format("{:.3f}", seconds).c_str()});
  }
}

double MpvPlayer::timeNow() const {
  double at = m_state.position;
  if (m_mpv != nullptr) {
    (void)m_lib->getProperty(m_mpv, "time-pos", MPV_FORMAT_DOUBLE, &at);
  }
  return at;
}

void MpvPlayer::selectTrack(TrackKind kind, std::int64_t id) {
  if (m_mpv == nullptr || m_state.idle) {
    return;
  }
  if (kind == TrackKind::Subtitle && id == 0) {
    command({"set", "sid", "no"});
  } else if (std::ranges::any_of(m_state.tracks, [=](const Track& t) { return t.kind == kind && t.id == id; })) {
    const std::string value = std::to_string(id);
    command({"set", kind == TrackKind::Audio ? "aid" : "sid", value.c_str()});
  }
}

void MpvPlayer::addSubtitle(const std::string& path) {
  if (m_mpv != nullptr && !m_state.idle && !path.empty()) {
    command({"sub-add", path.c_str(), "select"});
  }
}

std::vector<std::uint8_t> MpvPlayer::preview(const std::string& path, int second, int width, int height) {
  std::error_code ec;
  if (width <= 0 || height <= 0 || width > 320 || height > 180
      || path.empty() || path.front() != '/' || second < 0 || !std::filesystem::is_regular_file(path, ec)) {
    return {};
  }
  const MpvLib* lib = MpvLib::get();
  if (lib == nullptr) {
    return {};
  }
  std::unique_ptr<mpv_handle, decltype(lib->terminateDestroy)> handle(lib->create(), lib->terminateDestroy);
  if (!handle) {
    return {};
  }
  // The catalog thumbnail is a fixed cover, not a frame at the requested time.
  const std::pair<const char*, const char*> options[] = {
      {"config", "no"}, {"load-scripts", "no"}, {"ytdl", "no"}, {"access-references", "no"},
      {"demuxer-lavf-o", "protocol_whitelist=file"}, {"audio", "no"}, {"sub", "no"}, {"sub-auto", "no"},
      {"audio-file-auto", "no"}, {"osc", "no"}, {"pause", "yes"}, {"vo", "libmpv"},
      {"vd-lavc-threads", "1"}, {"demuxer-readahead-secs", "0"}, {"cache", "no"},
  };
  // These options exist only in builds with scripting; without scripting there is nothing to turn off.
  constexpr std::string_view scriptingOptions[] = {"load-scripts", "ytdl", "osc"};
  for (const auto& [name, value] : options) {
    const int err = lib->setOptionString(handle.get(), name, value);
    if (err < 0 && !(err == MPV_ERROR_OPTION_NOT_FOUND && std::ranges::contains(scriptingOptions, std::string_view(name)))) {
      return {};
    }
  }
  if (lib->setOptionString(handle.get(), "start", std::to_string(second).c_str()) < 0 || lib->initialize(handle.get()) < 0) {
    return {};
  }
  mpv_render_param init[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_SW)}, {MPV_RENDER_PARAM_INVALID}};
  mpv_render_context* raw = nullptr;
  if (lib->renderCreate(&raw, handle.get(), init) < 0) {
    return {};
  }
  std::unique_ptr<mpv_render_context, decltype(lib->renderFree)> context(raw, lib->renderFree);
  const char* load[] = {"loadfile", path.c_str(), "replace", nullptr};
  if (lib->commandAsync(handle.get(), 0, load) < 0) {
    return {};
  }
  int size[] = {width, height};
  std::size_t stride = static_cast<std::size_t>(width) * 4;
  std::vector<std::uint8_t> pixels(stride * static_cast<std::size_t>(height));
  mpv_render_param params[] = {
      {MPV_RENDER_PARAM_SW_SIZE, size}, {MPV_RENDER_PARAM_SW_FORMAT, const_cast<char*>("rgb0")},
      {MPV_RENDER_PARAM_SW_STRIDE, &stride}, {MPV_RENDER_PARAM_SW_POINTER, pixels.data()}, {MPV_RENDER_PARAM_INVALID}};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto* event = lib->waitEvent(handle.get(), 0.02);
    if (event->event_id == MPV_EVENT_END_FILE || event->event_id == MPV_EVENT_SHUTDOWN || event->error < 0) {
      return {};
    }
    if ((lib->renderUpdate(context.get()) & MPV_RENDER_UPDATE_FRAME) && lib->render(context.get(), params) < 0) {
      return {};
    }
    if (event->event_id == MPV_EVENT_PLAYBACK_RESTART) {
      double position = 0.0;
      if (lib->getProperty(handle.get(), "time-pos", MPV_FORMAT_DOUBLE, &position) < 0
          || !std::isfinite(position) || std::abs(position - static_cast<double>(second)) > 0.75) {
        return {};
      }
      if (lib->render(context.get(), params) < 0) {
        return {};
      }
      for (std::size_t i = 3; i < pixels.size(); i += 4) {
        pixels[i] = 255;
      }
      return pixels;
    }
  }
  return {};
}

const char* MpvPlayer::SubtitleStyle::family() const {
  switch (font) {
  case Font::Sans: return "sans-serif";
  case Font::Serif: return "serif";
  case Font::Mono: return "monospace";
  default: return "";
  }
}

bool MpvPlayer::setSubtitleStyle(SubtitleStyle style) {
  using Font = SubtitleStyle::Font;
  using Edge = SubtitleStyle::Edge;
  if (m_mpv == nullptr || style.font < Font::Default || style.font > Font::Mono
      || style.edge < Edge::Default || style.edge > Edge::Background
      || (style.edge == Edge::Background && !subtitleBoxSupported())) {
    return false;
  }
  style.size = std::clamp(style.size, SubtitleStyle::kSmallest, SubtitleStyle::kLargest);
  style.lift = std::clamp(style.lift, SubtitleStyle::kLowest, SubtitleStyle::kHighest);
  const auto set = [this](const char* name, const std::string& value) {
    if (const int err = m_lib->setPropertyString(m_mpv, name, value.c_str()); err < 0) {
      kLog.warn("subtitle option {}: {}", name, m_lib->errorString(err));
      return false;
    }
    return true;
  };
  const auto apply = [&](const SubtitleStyle& next, const SubtitleStyle& last) {
    if (next.font != last.font && !set("sub-font", next.font == Font::Default ? m_defaultFont : next.family())) {
      return false;
    }
    if (next.size != last.size && (m_defaultSize <= 0.0 || !set("sub-font-size", std::format("{}", m_defaultSize * next.size / 100.0)))) {
      return false;
    }
    if (next.edge != last.edge) {
      const bool reset = next.edge == Edge::Default;
      const bool box = next.edge == Edge::Background;
      const double outline = reset ? m_defaultOutline : next.edge == Edge::Outline ? 2.5 : 0.0;
      if (!m_defaultBorder.empty() && !set("sub-border-style", reset ? m_defaultBorder : box ? "background-box" : "outline-and-shadow")) {
        return false;
      }
      // background-box takes its margin from the shadow offset.
      if (!set(m_outlineProperty, std::format("{}", outline))
          || !set("sub-shadow-offset", std::format("{}", box ? kBoxMargin : m_defaultShadow))
          || !set("sub-back-color", reset ? m_defaultBackground : box ? "#B0000000" : "#00000000")) {
        return false;
      }
    }
    return true;
  };
  if (!apply(style, m_style)) {
    apply(m_style, style);
    return false;
  }
  m_style = style;
  setSubtitleCeiling(m_subtitleCeiling);
  return true;
}

void MpvPlayer::setSubtitleCeiling(int percent) {
  m_subtitleCeiling = std::clamp(percent, 0, 150);
  if (m_mpv == nullptr || m_captionBase < 0.0) {
    return;
  }
  // mpv places subtitles from 0 (top) to 150 (below the track's own bottom position of 100).
  const double preferred = std::clamp(m_captionBase - m_style.lift, 0.0, 150.0);
  // The text's bottom sits sub-margin-y above the sub-pos line.
  const double ceiling = m_subtitleCeiling + m_captionMargin * 100.0 / 720.0;
  const double target = m_hasCaptions ? std::min(preferred, ceiling) : m_captionBase;
  if (target != m_captionRequested) {
    const std::string value = std::format("{}", target);
    if (command({"set", "sub-pos", value.c_str()})) {
      m_captionRequested = target;
    }
  }
}

void MpvPlayer::setSpeed(double speed) {
  if (m_mpv != nullptr && std::isfinite(speed) && speed >= kMinRate && speed <= kMaxRate) {
    const std::string value = std::format("{}", speed);
    command({"set", "speed", value.c_str()});
  }
}

void MpvPlayer::setRepeat(Repeat repeat) {
  if (m_mpv != nullptr) {
    command({"set", "loop-file", repeat == Repeat::One ? "inf" : "no"});
    command({"set", "loop-playlist", repeat == Repeat::All ? "inf" : "no"});
  }
}

void MpvPlayer::resetModes() {
  setSpeed(1.0);
  setRepeat(Repeat::Off);
}

void MpvPlayer::setAutoAdvance(bool advance) {
  if (m_mpv != nullptr && advance != m_autoAdvance
      && command({"set", "keep-open", advance ? "yes" : "always"})) {
    m_autoAdvance = advance;
  }
}

void MpvPlayer::setShuffled(bool shuffled) {
  if (m_mpv == nullptr || shuffled == m_state.shuffled) {
    return;
  }
  const char* order[] = {shuffled ? "playlist-shuffle" : "playlist-unshuffle", nullptr};
  if (const int err = m_lib->command(m_mpv, order); err < 0) {
    kLog.warn("{}: {}", order[0], m_lib->errorString(err));
    return;
  }
  m_state.shuffled = shuffled;
  // mpv shuffles the playing file along with the rest: what landed before it would never play.
  std::int64_t here = 0;
  if (shuffled && m_lib->getProperty(m_mpv, "playlist-pos", MPV_FORMAT_INT64, &here) >= 0 && here > 0) {
    const std::string index = std::to_string(here);
    command({"playlist-move", index.c_str(), "0"});
  }
}

void MpvPlayer::setOutput(const std::string& id) {
  if (m_mpv != nullptr && std::ranges::contains(m_state.outputs, id, &Output::id)) {
    command({"set", "audio-device", id.c_str()});
  }
}

void MpvPlayer::toggleMute() {
  if (m_mpv != nullptr) {
    command({"cycle", "mute"});
  }
}

void MpvPlayer::setViewSize(int width, int height) {
  m_viewWidth = width;
  m_viewHeight = height;
  updateScaling();
}

void MpvPlayer::setFraming(const Framing& framing) {
  if (m_mpv == nullptr || framing == m_framing) {
    return;
  }
  const Framing before = std::exchange(m_framing, framing);
  if (framing.turns != before.turns) {
    command({"set", "video-rotate", std::to_string(framing.turns * 90).c_str()});
  }
  if (framing.crop != before.crop) {
    const auto& crop = framing.crop;
    command({"set", "video-crop", crop ? std::format("{}x{}+{}+{}", crop->width, crop->height, crop->x, crop->y).c_str() : ""});
  }
  constexpr std::array kSides{"video-margin-ratio-left", "video-margin-ratio-top", "video-margin-ratio-right", "video-margin-ratio-bottom"};
  for (std::size_t i = 0; i < kSides.size(); ++i) {
    if (framing.free[i] != before.free[i]) {
      command({"set", kSides[i], std::format("{:.5f}", framing.free[i]).c_str()});
    }
  }
  updateScaling();
}

void MpvPlayer::updateScaling() {
  VideoShape shape = m_shape;
  shape.rotation += m_framing.turns * 90;
  if (const auto& crop = m_framing.crop; crop && shape.width > 0 && shape.height > 0) {
    shape.shownWidth = shape.shownWidth * crop->width / shape.width;
    shape.shownHeight = shape.shownHeight * crop->height / shape.height;
    shape.width = crop->width;
    shape.height = crop->height;
  }
  const auto& [left, top, right, bottom] = m_framing.free;
  const VideoScaling scaling = shape.scalingFor(static_cast<int>(static_cast<float>(m_viewWidth) * (1.0F - left - right)),
                                                static_cast<int>(static_cast<float>(m_viewHeight) * (1.0F - top - bottom)));
  if (m_mpv == nullptr || !m_ownScaling || scaling == m_scaling) {
    return;
  }
  m_scaling = scaling;
  const auto values = scalingValues(scaling);
  for (std::size_t i = 0; i < kScalingOptions.size(); ++i) {
    command({"set", kScalingOptions[i], scaling == VideoScaling::Standard ? m_standardScaling[i].c_str() : values[i]});
  }
  kLog.debug("video {}x{} in {}x{}: scaling {}", m_shape.width, m_shape.height, m_viewWidth, m_viewHeight,
             static_cast<int>(scaling));
}

bool MpvPlayer::command(std::initializer_list<const char*> args, std::uint64_t request) {
  std::vector<const char*> argv(args);
  argv.push_back(nullptr);
  if (const int err = m_lib->commandAsync(m_mpv, request, argv.data()); err < 0) {
    kLog.warn("mpv {}: {}", argv.front(), m_lib->errorString(err));
    return false;
  }
  return true;
}

bool MpvPlayer::load(const std::string& path, double startSeconds, LoadMode mode) {
  if (path.empty() || (mode == LoadMode::PrepareHandoff && m_submittedMedia) || !initialize()) {
    return false;
  }
  if (mode != LoadMode::ReplaceAndPlay && !setPaused(true)) {
    return false;
  }
  clearSeekState();
  m_startOf = nullptr;
  m_state.eof = false;
  m_lib->setPropertyString(m_mpv, kPlaylistStart, "auto"); // the file may be a playlist
  m_state.shuffled = false;
  const bool accepted = loadFile(path, "replace", startSeconds, mode == LoadMode::PrepareHandoff ? kPrepareLoad : 0);
  if (accepted) {
    m_submittedMedia = true;
    m_handoff = mode == LoadMode::PrepareHandoff ? Handoff::Loading : Handoff::None;
    if (mode == LoadMode::ReplaceAndPlay) {
      setPaused(false);
    }
  }
  return accepted;
}

bool MpvPlayer::loadFile(const std::string& path, const char* mode, double startSeconds, std::uint64_t request) {
  const std::string options = startSeconds > 0.0 ? std::format("start={:.3f}", startSeconds) : std::string();
  // mpv 0.38 (client API 2.3) added <index> before <options>; older cores read "-1" as the options.
  return m_lib->clientApiVersion() >= MPV_MAKE_VERSION(2, 3)
      ? command({"loadfile", path.c_str(), mode, "-1", options.c_str()}, request)
      : command({"loadfile", path.c_str(), mode, options.c_str()}, request);
}

bool MpvPlayer::append(std::span<const std::string> paths) {
  if (paths.empty()) {
    return true;
  }
  if (m_mpv == nullptr || !loadQueue(paths, "append")) {
    return false;
  }
  m_submittedMedia = true;
  return true;
}

bool MpvPlayer::append(const std::string& path, double startSeconds) {
  if (m_mpv == nullptr || !loadFile(path, "append", startSeconds)) {
    return false;
  }
  m_submittedMedia = true;
  return true;
}

void MpvPlayer::askStart(std::function<double(const std::string&)> start) {
  m_startOf = std::move(start);
  if (!m_startHook) {
    const int err = m_lib->hookAdd(m_mpv, 0, "on_load", 0);
    m_startHook = err >= 0;
    if (!m_startHook) {
      kLog.warn("mpv_hook_add: {}", m_lib->errorString(err));
    }
  }
}

void MpvPlayer::surround(const std::vector<std::string>& before, const std::vector<std::string>& after,
                         std::function<double(const std::string&)> start) {
  if (m_mpv == nullptr) {
    return;
  }
  askStart(std::move(start));
  std::size_t count = 1; // the one playing
  for (const std::string& path : after) {
    count += append(path) ? 1 : 0;
  }
  std::size_t place = 0;
  for (const std::string& path : before) {
    if (append(path)) {
      const std::string from = std::to_string(count++);
      const std::string to = std::to_string(place++);
      command({"playlist-move", from.c_str(), to.c_str()});
    }
  }
}

void MpvPlayer::startWhereLeft() {
  char* path = nullptr;
  if (!m_startOf || m_lib->getProperty(m_mpv, "path", MPV_FORMAT_STRING, &path) < 0 || path == nullptr) {
    return;
  }
  const double start = m_startOf(path);
  m_lib->free(path);
  const std::string value = start > 0.0 ? std::format("{:.3f}", start) : "none";
  if (const int err = m_lib->setPropertyString(m_mpv, "file-local-options/start", value.c_str()); err < 0) {
    kLog.warn("mpv start: {}", m_lib->errorString(err));
  }
}

void MpvPlayer::playNext(const std::vector<std::string>& paths) {
  std::int64_t count = 0;
  std::int64_t here = 0;
  if (m_mpv == nullptr || m_lib->getProperty(m_mpv, "playlist-count", MPV_FORMAT_INT64, &count) < 0
      || m_lib->getProperty(m_mpv, "playlist-pos", MPV_FORMAT_INT64, &here) < 0 || here < 0) {
    return;
  }
  setAutoAdvance(true);
  for (const std::string& path : paths) {
    if (append(path)) {
      const std::string from = std::to_string(count++);
      const std::string to = std::to_string(++here);
      command({"playlist-move", from.c_str(), to.c_str()});
    }
  }
}

// A file that stopped on its last frame left the player paused: the next one still plays.
void MpvPlayer::leaveEnd() {
  if (m_state.eof) {
    setPaused(false);
  }
}

void MpvPlayer::playAt(std::size_t index) {
  if (m_mpv != nullptr && index < m_state.queue.size()) {
    const std::string at = std::to_string(index);
    command({"playlist-play-index", at.c_str()});
    setPaused(false);
  }
}

void MpvPlayer::loadList(const std::vector<std::string>& paths, bool albumGain, std::size_t start, bool shuffled) {
  if (!paths.empty() && initialize()) {
    m_startOf = nullptr;
    if (startList(paths, albumGain, start)) {
      m_state.shuffled = shuffled;
      setPaused(false);
    }
  }
}

void MpvPlayer::loadListPaused(const std::vector<std::string>& paths, bool albumGain, std::size_t start, double seconds, bool shuffled) {
  if (start >= paths.size() || !initialize()) {
    return;
  }
  askStart([first = paths[start], seconds, asked = false](const std::string& path) mutable {
    return !std::exchange(asked, true) && path == first ? seconds : 0.0;
  });
  setPaused(true);
  if (startList(paths, albumGain, start)) {
    m_state.shuffled = shuffled;
  }
}

bool MpvPlayer::startList(const std::vector<std::string>& paths, bool albumGain, std::size_t start) {
  clearSeekState();
  m_state.eof = false;
  m_state.shuffled = false;
  setAutoAdvance(true);
  resetModes();
  m_lib->setPropertyString(m_mpv, "replaygain", albumGain ? "album" : "track");
  // The whole list goes in, so Previous reaches the tracks before `start`.
  m_lib->setPropertyString(m_mpv, kPlaylistStart, start < paths.size() ? std::to_string(start).c_str() : "auto");
  if (!loadQueue(paths, "replace")) {
    return false;
  }
  m_handoff = Handoff::None;
  m_submittedMedia = true;
  return true;
}

// mpv holds 1000 commands without a reply, so a long queue goes in as a single one. Each entry carries the playlist's
// address, and every read of the queue copies it per entry: the address is a descriptor, never the text (memory://).
bool MpvPlayer::loadQueue(std::span<const std::string> paths, const char* mode, bool wait) {
  const std::string text = playlistText(paths);
  std::FILE* file = std::tmpfile();
  const int fd = file != nullptr && std::fwrite(text.data(), 1, text.size(), file) == text.size() && std::fflush(file) == 0
      ? ::fcntl(::fileno(file), F_DUPFD_CLOEXEC, 0)
      : -1;
  if (file != nullptr) {
    std::fclose(file);
  }
  if (fd < 0 || ::lseek(fd, 0, SEEK_SET) != 0) {
    kLog.warn("no file for a queue of {}: {}", paths.size(), std::strerror(errno));
    if (fd >= 0) {
      ::close(fd);
    }
    return false;
  }
  const std::string address = std::format("fdclose://{}", fd); // mpv closes it
  if (wait) {
    return syncCommand({"loadlist", address.c_str(), mode});
  }
  if (!command({"loadlist", address.c_str(), mode})) {
    ::close(fd); // never reached mpv
    return false;
  }
  return true;
}

bool MpvPlayer::syncCommand(std::initializer_list<const char*> args) {
  std::vector<const char*> argv(args);
  argv.push_back(nullptr);
  const int err = m_lib->command(m_mpv, argv.data());
  if (err < 0) {
    kLog.warn("mpv {}: {}", argv.front(), m_lib->errorString(err));
  }
  return err >= 0;
}

// Three commands whatever the length: mpv holds at most 1000 without a reply. Each waits for the one before it, since
// loadlist runs on a thread of its own.
void MpvPlayer::reorder(const std::vector<std::string>& paths, std::size_t current, bool shuffled) {
  if (m_mpv == nullptr || current >= paths.size()) {
    return;
  }
  m_state.shuffled = shuffled;
  std::vector<std::string> others(paths);
  others.erase(others.begin() + static_cast<std::ptrdiff_t>(current));
  if (!syncCommand({"playlist-clear"}) || others.empty() || !loadQueue(others, "append", true)) {
    return;
  }
  if (current > 0) {
    syncCommand({"playlist-move", "0", std::to_string(current + 1).c_str()});
  }
}

void MpvPlayer::insert(const std::vector<std::string>& paths, std::size_t at) {
  if (m_mpv == nullptr || paths.empty()) {
    return;
  }
  std::int64_t count = 0;
  m_lib->getProperty(m_mpv, "playlist-count", MPV_FORMAT_INT64, &count);
  setAutoAdvance(true);
  if (!loadQueue(paths, "append", true)) {
    return;
  }
  for (std::size_t i = 0; i < paths.size() && std::cmp_less(at, count); ++i) {
    syncCommand({"playlist-move", std::to_string(static_cast<std::size_t>(count) + i).c_str(), std::to_string(at + i).c_str()});
  }
}

void MpvPlayer::moveEntry(std::size_t from, std::size_t to) {
  if (m_mpv != nullptr) {
    command({"playlist-move", std::to_string(from).c_str(), std::to_string(to).c_str()});
  }
}

std::int64_t MpvPlayer::queuePosition() const {
  std::int64_t at = -1;
  return m_mpv != nullptr && m_lib->getProperty(m_mpv, "playlist-pos", MPV_FORMAT_INT64, &at) >= 0 ? at : -1;
}

void MpvPlayer::removeEntry(std::size_t index) {
  if (m_mpv != nullptr) {
    command({"playlist-remove", std::to_string(index).c_str()});
  }
}

void MpvPlayer::next() {
  if (m_mpv != nullptr) {
    command({"playlist-next"});
    leaveEnd();
  }
}

void MpvPlayer::previous() {
  if (m_mpv != nullptr) {
    // Like every player: past the first seconds, Previous restarts the track.
    if (m_state.canSeekTo(0.0) && (m_state.position > 3.0 || m_state.queuePos <= 0)) {
      seekTo(0.0);
    } else if (m_state.queuePos > 0) {
      command({"playlist-prev"});
      leaveEnd();
    }
  }
}

bool MpvPlayer::finishHandoffFrom(MpvPlayer& previous) {
  if (&previous == this || m_handoff != Handoff::Ready) {
    return false;
  }
  // Approval may arrive after the engine changed but before event dispatch.
  // Sample the live entry, not its path: the queue can repeat the same file.
  int idle = 0, eof = 0, prepared = 0, playing = 0, current = 0;
  std::int64_t entry = 0;
  if (m_handoffEntry <= 0
      || m_lib->getProperty(m_mpv, "playlist/0/playing", MPV_FORMAT_FLAG, &playing) < 0 || !playing
      || m_lib->getProperty(m_mpv, "playlist/0/current", MPV_FORMAT_FLAG, &current) < 0 || !current
      || m_lib->getProperty(m_mpv, "playlist/0/id", MPV_FORMAT_INT64, &entry) < 0 || entry != m_handoffEntry
      || m_lib->getProperty(m_mpv, "idle-active", MPV_FORMAT_FLAG, &idle) < 0 || idle
      || m_lib->getProperty(m_mpv, "eof-reached", MPV_FORMAT_FLAG, &eof) < 0 || eof
      || m_lib->getProperty(m_mpv, "pause", MPV_FORMAT_FLAG, &prepared) < 0 || !prepared) {
    m_handoff = Handoff::Failed;
    return false;
  }
  // A pristine predecessor has no mpv handle. It still requires the same gate.
  int paused = 1;
  if (previous.ready() && (previous.m_lib->getProperty(previous.m_mpv, "pause", MPV_FORMAT_FLAG, &paused) < 0
                           || (!paused && !previous.setPaused(true)))) {
    return false;
  }
  if (!setPaused(false)) {
    if (!paused) {
      previous.setPaused(false);
    }
    return false;
  }
  return true;
}

bool MpvPlayer::parkedForHandoff() const {
  if (m_mpv == nullptr) return true;
  int paused = 0;
  return m_lib->getProperty(m_mpv, "pause", MPV_FORMAT_FLAG, &paused) >= 0 && paused != 0;
}

void MpvPlayer::checkSound() {
  const auto starts = [this](const char* property, std::string_view with) -> std::optional<bool> {
    char* raw = nullptr;
    if (m_lib->getProperty(m_mpv, property, MPV_FORMAT_STRING, &raw) < 0 || raw == nullptr) {
      return std::nullopt;
    }
    const bool match = std::string_view(raw).starts_with(with);
    m_lib->free(raw);
    return match;
  };
  const auto silent = starts("current-ao", "null");
  if (!silent.has_value()) {
    return; // between two outputs
  }
  const bool was = m_state.soundless;
  m_state.soundless = *silent && !starts("ao", "null").value_or(false);
  const bool retry = std::exchange(m_soundRetry, false);
  if (m_state.soundless && (retry || !was)) {
    ++m_state.soundFails;
    kLog.warn("no sound output");
  }
  const bool waits = m_state.soundless && !m_state.hasVideo;
  if (waits || retry) {
    int flag = waits ? 1 : 0;
    m_lib->setProperty(m_mpv, "pause", MPV_FORMAT_FLAG, &flag);
  }
}

bool MpvPlayer::setPaused(bool paused) {
  if (m_mpv != nullptr && m_state.soundless && !paused && !m_soundRetry) {
    // The seek ends in a playback restart, which tells whether an output opened.
    m_soundRetry = command({"ao-reload"}) && command({"seek", "0", "relative+exact"});
    return m_soundRetry;
  }
  m_soundRetry = false;
  int flag = paused ? 1 : 0;
  if (m_mpv == nullptr || m_lib->setProperty(m_mpv, "pause", MPV_FORMAT_FLAG, &flag) < 0) {
    return false;
  }
  if (!paused) {
    m_handoff = Handoff::None;
    // Observing the device list starts backend hotplug probes, even with no
    // media playing. A pending handoff cannot offer an output picker. Start
    // monitoring once playback commits and keep it through subsequent loads.
    if (m_submittedMedia && !m_monitoringOutputs) {
      // The probes try PipeWire whatever "ao" says.
      if (pipewireAnswers()) {
        m_monitoringOutputs = m_lib->observeProperty(m_mpv, kOutputs, "audio-device-list", MPV_FORMAT_NODE) >= 0;
      } else {
        m_state.outputs = {{.id = "auto", .description = "Autoselect device"}};
      }
    }
  }
  return true;
}

void MpvPlayer::clearSeekState() {
  m_seekRequest.cancel();
  m_seekPhase = SeekPhase::Idle;
  m_state.seekRanges.clear();
  m_state.cachedUntil = 0.0;
}

void MpvPlayer::seek(double seconds, bool relative) {
  if (m_opens && std::isfinite(seconds)) {
    const bool further = relative && m_seekPhase == SeekPhase::Held;
    m_heldSeek = {.seconds = further ? m_heldSeek.seconds + seconds : seconds,
                  .relative = further ? m_heldSeek.relative : relative};
    m_seekPhase = SeekPhase::Held;
    return;
  }
  const double target = relative ? m_state.position + seconds : seconds;
  if (!m_mpv || !m_state.canSeekTo(target)) {
    return;
  }
  const bool unrestricted = m_state.fullSeek();
  const bool byOffset = unrestricted && relative;
  const auto value = unrestricted ? std::format("{:.3f}", seconds) : std::format("{}", target);
  if (command({"seek", value.c_str(), byOffset ? "relative" : "absolute+exact"}, m_seekRequest.begin().id)) {
    m_seekPhase = unrestricted ? SeekPhase::Requested : SeekPhase::CacheRequested;
  } else {
    m_seekPhase = SeekPhase::Idle;
  }
}

void MpvPlayer::seekTo(double seconds) { seek(seconds, false); }

void MpvPlayer::seekBy(double seconds) { seek(seconds, true); }

void MpvPlayer::setVolume(double volume) {
  if (m_mpv != nullptr) {
    m_lib->setProperty(m_mpv, "volume", MPV_FORMAT_DOUBLE, &volume);
  }
}

void MpvPlayer::stop() {
  if (m_mpv != nullptr) {
    m_handoff = Handoff::None;
    command({"stop"});
  }
}
