#pragma once

#include "config/enum_option.h"
#include "design_tokens.h"

#include <cstdint>
#include <string>

struct Config;

enum class CaptionsSource : std::uint8_t { Computer, Microphone };
enum class CaptionsSize : std::uint8_t { Small, Medium, Large };

constexpr EnumOption<CaptionsSource> kCaptionsSources[] = {
    {CaptionsSource::Computer, "computer", "captions.source.computer"},
    {CaptionsSource::Microphone, "microphone", "captions.source.microphone"},
};

constexpr EnumOption<CaptionsSize> kCaptionsSizes[] = {
    {CaptionsSize::Small, "small", "captions.size.small"},
    {CaptionsSize::Medium, "medium", "captions.size.medium"},
    {CaptionsSize::Large, "large", "captions.size.large"},
};

// [accessibility]: the interface and text scale that every surface draws with, and the speech settings.
struct AccessibilityConfig {
  float uiScale = Tokens::interfaceDefaultScale;
  float textScale = 1.05F; // text only; ui_scale scales the whole interface
  bool highContrast = false;
  bool flashScreenOnAlerts = false;
  bool liveCaptions = false;
  CaptionsSource captionsSource = CaptionsSource::Computer;
  CaptionsSize captionsSize = CaptionsSize::Medium;
  // Off keeps the captions panel out of screenshots and shared screens.
  bool captionsInScreenshots = false;
  // Empty languages and voice: the user's language.
  std::string captionsLanguage;
  std::string dictationLanguage;
  std::string readVoice;
  float readRate = 1.0F;
  bool operator==(const AccessibilityConfig&) const = default;
};

// The accessibility settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const AccessibilityConfig& accessibilitySettings(const Config& config);
