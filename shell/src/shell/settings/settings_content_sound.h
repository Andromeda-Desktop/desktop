#pragma once

#include "shell/settings/settings_registry.h"
#include "shell/settings/speaker_sound.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class AnimationManager;
class EasyEffectsService;
class Flex;
class Node;
class PipeWireService;
class PipeWireSpectrum;
class Slider;
struct DesktopEntry;

namespace settings {

  class SettingsControlFactory;

  // What the page holds open; the window clears it on leaving.
  struct SoundPageState {
    bool moreOutput = false;
    bool moreInput = false;
    bool speakers = false;
    bool desktop = false;
    std::uint32_t routing = 0; // the app whose output list is open
    // "Speak to check": the microphone is captured only while this is set. Nothing is recorded.
    std::unique_ptr<PipeWireSpectrum> microphone;
    std::chrono::steady_clock::time_point micUntil; // the check ends by itself
    int meterLit = 0;
    std::uint64_t meterRow = 0; // the newest row of level bars; an older one that goes changes nothing
    std::shared_ptr<const void> alive = std::make_shared<char>();

    SoundPageState();
    ~SoundPageState();
    void stopMicrophone();
    void reset();
  };

  struct SettingsSoundContext {
    float scale = 1.0F;
    PipeWireService* audio = nullptr;
    // Set to the volume sliders, so an outside volume change moves them without a rebuild.
    Slider** outputSlider = nullptr;
    Slider** inputSlider = nullptr;
    // Filled with each program stream's slider, for the same reason.
    std::vector<std::pair<std::uint32_t, Slider*>>* programSliders = nullptr;
    // Speaker Sound card; hidden while status is null or the laptop has no internal speakers.
    SpeakerPhase speakerPhase = SpeakerPhase::Unloaded;
    const SpeakerStatus* speakerStatus = nullptr;
    std::string speakerError;
    // Applies `edit` to the sound shown now.
    std::function<void(const std::function<void(SpeakerStatus&)>& edit)> changeSpeakers;
    std::function<void()> importSpeakers;
    // The page's own rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    std::function<std::unique_ptr<Node>(const DesktopEntry& entry, float size)> appIcon;
    EasyEffectsService* effects = nullptr;
    SoundPageState* page = nullptr;
    // The window's, which steps only while it is drawn.
    AnimationManager* animations = nullptr;
    // A search result's row, which may stand in a closed part.
    std::string highlight;
    std::function<void()> rebuild;
    std::function<void()> testSound;
  };

  // The Sound page: what plays, what listens, the apps playing now, then the laptop's speakers and the desktop's sounds.
  void addSettingsSound(Flex& content, const SettingsSoundContext& ctx);

  // Device ids and the defaults; the page rebuilds only when this changes, not on each volume step.
  [[nodiscard]] std::string soundDeviceSignature(const PipeWireService* audio);

} // namespace settings
