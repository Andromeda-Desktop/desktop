#pragma once

#include "config/override_value.h"
#include "core/timer_manager.h"
#include "dbus/speech/dbus_speech_client.h"
#include "shell/captions/captions_panel.h"
#include "shell/island/live_activity_island.h"
#include "speech/live_captions.h"
#include "speech/read_aloud.h"
#include "speech/speech_models.h"
#include "speech/voice_typing.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class ClipboardService;
class CompositorPlatform;
class ConfigService;
class IpcService;
class OsdOverlay;
class PipeWireService;
class RenderContext;
class ShellWaylandConnection;

// Read aloud, live captions and voice typing: ties their state to the shell's services, messages, island and settings.
// Nothing is on the bus and no timer runs until one of them is used.
class SpeechFeatures {
public:
  struct Services {
    sdbus::IConnection& bus;
    ShellWaylandConnection& wayland;
    CompositorPlatform& platform;
    ConfigService& config;
    RenderContext& renderContext;
    ClipboardService& clipboard;
    OsdOverlay& osd;
    std::function<PipeWireService*()> pipewire;
    // What activity() returns changed.
    std::function<void()> activityChanged;
    std::function<void(const std::array<float, VoiceTyping::kLevels>&)> levels;
    std::function<bool(wl_output*)> dockReserves;
    std::function<void(const std::string& page)> openSettings;
    // The list of voices and languages changed.
    std::function<void()> modelsChanged;
  };

  explicit SpeechFeatures(Services services);
  ~SpeechFeatures();
  SpeechFeatures(const SpeechFeatures&) = delete;
  SpeechFeatures& operator=(const SpeechFeatures&) = delete;

  void registerIpc(IpcService& ipc);
  // What the island shows for them: voice typing, else read aloud, else an offer to download.
  [[nodiscard]] std::optional<LiveActivity> activity();
  void setLocked(bool locked);
  void onConfigReload();
  // Outputs or the dock changed.
  void onOutputsChanged() { m_panel.sync(); }
  bool pointer(const PointerEvent& event) { return m_panel.pointer(event); }
  [[nodiscard]] SpeechModels& models() noexcept { return m_models; }
  // Read Aloud for text another feature or the Viewer holds, such as text copied from a picture.
  void readAloud(const std::string& text) { m_reader.read(text); }

private:
  [[nodiscard]] std::optional<LiveActivity> typingActivity();
  [[nodiscard]] std::optional<LiveActivity> readingActivity();
  [[nodiscard]] std::optional<LiveActivity> offerActivity(
      const char* glyph, const char* titleKey, const std::string& page, std::function<void()> dismiss
  );
  [[nodiscard]] std::function<void(std::optional<std::chrono::milliseconds>)> waker(Timer& timer, std::function<void()> tick);
  [[nodiscard]] ReadAloud::Hooks readHooks();
  [[nodiscard]] VoiceTyping::Hooks typingHooks();
  [[nodiscard]] LiveCaptions::Hooks captionHooks();
  [[nodiscard]] CaptionsPanel::Hooks panelHooks();
  void notify(const char* glyph, const char* textKey);
  // From the next loop turn: the caller may be a button of the card that shows the activity.
  void later(std::function<void()> call);
  void refresh();
  void set(const char* key, ConfigOverrideValue value);

  Services m_services;
  DbusSpeechClient m_client;
  SpeechModels m_models;
  Timer m_readTimer;
  Timer m_typingTimer;
  Timer m_captionsTimer;
  ReadAloud m_reader;
  VoiceTyping m_typing;
  LiveCaptions m_captions;
  CaptionsPanel m_panel;
  LiveCaptions::State m_captionsState = LiveCaptions::State::Off;
  bool m_locked = false;
  bool m_refreshing = false;
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
