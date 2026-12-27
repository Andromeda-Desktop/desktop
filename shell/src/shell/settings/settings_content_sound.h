#pragma once

#include "shell/settings/settings_registry.h"
#include "shell/settings/speaker_sound.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class Flex;
class Node;
class PipeWireService;
class Slider;
struct DesktopEntry;

namespace settings {

  class SettingsControlFactory;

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
  };

  // The Sound page: what plays and what listens side by side, the apps playing now, the desktop's own sounds, the
  // laptop's speakers, then the rare ones.
  void addSettingsSound(Flex& content, const SettingsSoundContext& ctx);

  // Device ids and the defaults; the page rebuilds only when this changes, not on each volume step.
  [[nodiscard]] std::string soundDeviceSignature(const PipeWireService* audio);

} // namespace settings
