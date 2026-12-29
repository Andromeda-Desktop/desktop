#pragma once

#include "util/bounded_cache.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <pipewire/pipewire.h>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct pw_stream;
struct spa_source;

class SoundPlayer {
public:
  static constexpr const char* kStreamName = "andromeda-sound";
  static constexpr std::string_view kEventVolumeChange = "audio-volume-change";
  static constexpr std::string_view kEventNotification = "message-new-instant";
  static constexpr std::string_view kEventPowerPlug = "power-plug";
  static constexpr std::string_view kEventPowerUnplug = "power-unplug";
  static constexpr std::string_view kEventScreenCapture = "screen-capture";
  static constexpr std::string_view kEventAlarm = "alarm-clock-elapsed";
  static constexpr std::string_view kEventBell = "bell";

  SoundPlayer();
  ~SoundPlayer();

  [[nodiscard]] static std::vector<std::pair<std::string, std::string>> availableThemes();

  SoundPlayer(const SoundPlayer&) = delete;
  SoundPlayer& operator=(const SoundPlayer&) = delete;

  // Decodes the event's sound on a worker each time (a few ms) and drops it after it played.
  void play(std::string_view name);
  // Plays at full volume whatever the UI-sound setting, for alerts that must be heard (a timer that ended, a phone
  // looking for this desktop), or at `gain` of it (an alarm that gets louder). False when no theme has the sound.
  bool playAlert(const std::string& name, float gain = 1.0F);
  // Runs for every bell or alert that is asked for, also one the sound settings keep silent: what shows it
  // on screen does not depend on hearing it.
  void setAlertCallback(std::function<void()> callback) { m_alert = std::move(callback); }
  void setTheme(std::string theme);
  void setShellSoundsEnabled(bool enabled);
  void setEventEnabled(std::string_view event, bool enabled);
  void setVolume(float volume);

  [[nodiscard]] std::optional<std::string>
  loadPluginSound(std::uint64_t ownerId, const std::string& name, const std::filesystem::path& path);
  void playPluginSound(std::uint64_t ownerId, const std::string& name);
  void unloadPluginSounds(std::uint64_t ownerId);

  static void onProcess(void* userdata);
  static void onStreamStateChanged(void* userdata, pw_stream_state oldState, pw_stream_state state, const char* error);
  static void onDrained(void* userdata);
  static void onStreamCloseTimer(void* userdata, std::uint64_t expirations);
  static void onStartTimeoutTimer(void* userdata, std::uint64_t expirations);

private:
  struct SoundBuffer {
    std::vector<float> samples;
    std::uint32_t sampleRate = 48000;
    std::uint32_t channels = 2;
  };

  struct ActiveStream {
    SoundPlayer* owner = nullptr;
    pw_stream* stream = nullptr;
    std::string name;
    std::shared_ptr<const SoundBuffer> buffer;
    std::chrono::steady_clock::time_point createdAt;
    std::size_t cursor = 0;
    bool started = false;
    bool draining = false;
    bool finished = false;
    float gain = 1.0F;
  };

  [[nodiscard]] static std::optional<std::string> decode(const std::filesystem::path& path, SoundBuffer& out);
  [[nodiscard]] static std::shared_ptr<const SoundBuffer>
  loadThemeSound(const std::string& event, const std::string& theme);
  // Decodes on first use and keeps it, for an alert that rings again and again.
  [[nodiscard]] std::shared_ptr<const SoundBuffer> themeSound(std::string_view event);
  void playOnceLoaded(const std::string& name);
  void playBuffer(const std::string& name, const std::shared_ptr<const SoundBuffer>& buffer, float gain);
  [[nodiscard]] float uiGain() const;
  // With the first sound: at the shell's start this opens libraries, which waits for the graphics driver to load.
  [[nodiscard]] bool startLoop();

  void processStream(ActiveStream& streamState);
  void markFinished(ActiveStream& streamState);
  void removeFinished();
  void expireUnstarted();
  void armStartTimeout();

  pw_thread_loop* m_threadLoop = nullptr;
  pw_loop* m_loop = nullptr;
  spa_source* m_streamCloseTimer = nullptr;
  spa_source* m_startTimeoutTimer = nullptr;
  std::function<void()> m_alert;
  float m_volume = 1.0F;
  std::string m_theme;
  bool m_shellSoundsEnabled = true;
  std::set<std::string, std::less<>> m_disabledEvents;
  // The alerts' sounds; nullptr caches a missing, disabled or undecodable sound of any event. 8 MiB is 21 s of
  // 48 kHz stereo, far more than a theme's alerts; kept, so an alert plays at once.
  BoundedCache<std::string, std::shared_ptr<const SoundBuffer>> m_buffers{
      "sounds.alerts", {.entries = 64, .bytes = 8 * 1024 * 1024},
      [](const std::shared_ptr<const SoundBuffer>& buffer) {
        return buffer != nullptr ? buffer->samples.size() * sizeof(float) : 0;
      }
  };
  // The event sounds that still play, held by their stream.
  std::unordered_map<std::string, std::weak_ptr<const SoundBuffer>> m_playing;
  std::set<std::string> m_loading;
  std::unordered_map<std::uint64_t, std::unordered_map<std::string, std::shared_ptr<const SoundBuffer>>>
      m_pluginBuffers;
  std::vector<std::unique_ptr<ActiveStream>> m_active;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
