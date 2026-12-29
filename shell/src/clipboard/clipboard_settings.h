#pragma once

#include "config/config_limits.h"

#include <cstdint>
#include <string>

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

enum class ClipboardAutoPasteMode : std::uint8_t {
  Off = 0,
  Auto = 1,
  CtrlV = 2,
  CtrlShiftV = 3,
  ShiftInsert = 4,
};

// The `clipboard_*` keys of [shell].
struct ClipboardSettings {
  // When false, disables Wayland clipboard integration (history panel, data-control binding, Input paste/copy hooks).
  bool enabled = true;
  // Maximum unpinned clipboard history entries retained (pinned entries are exempt).
  int historyMaxEntries = static_cast<int>(andromeda::config::kClipboardHistoryDefaultEntries);
  ClipboardAutoPasteMode autoPaste = ClipboardAutoPasteMode::Auto;
  std::string imageActionCommand;

  bool operator==(const ClipboardSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const ClipboardSettings& clipboardSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& clipboardFeatureSettings();
