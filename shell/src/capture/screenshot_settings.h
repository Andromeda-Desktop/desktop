#pragma once

#include "config/enum_option.h"

#include <cstdint>
#include <string>

struct Config;

// How long the capture bar waits, with the screens moving, before it takes the picture. The values are seconds.
enum class ScreenshotTimer : std::uint8_t {
  Off = 0,
  Seconds3 = 3,
  Seconds5 = 5,
  Seconds10 = 10,
};

constexpr EnumOption<ScreenshotTimer> kScreenshotTimers[] = {
    {ScreenshotTimer::Off, "off", "settings.options.screenshot.timer.off"},
    {ScreenshotTimer::Seconds3, "3", "settings.options.screenshot.timer.3"},
    {ScreenshotTimer::Seconds5, "5", "settings.options.screenshot.timer.5"},
    {ScreenshotTimer::Seconds10, "10", "settings.options.screenshot.timer.10"},
};

// File format for saved screenshots; clipboard copies and pipe commands always receive PNG.
enum class ScreenshotFormat : std::uint8_t {
  Png = 0,
  Jpeg = 1,
  Webp = 2,
  Jxl = 3,
};

constexpr EnumOption<ScreenshotFormat> kScreenshotFormats[] = {
    {ScreenshotFormat::Png, "png", "settings.options.screenshot.format.png"},
    {ScreenshotFormat::Jpeg, "jpeg", "settings.options.screenshot.format.jpeg"},
    {ScreenshotFormat::Webp, "webp", "settings.options.screenshot.format.webp"},
    {ScreenshotFormat::Jxl, "jxl", "settings.options.screenshot.format.jxl"},
};

// [shell.screenshot]
struct ScreenshotSettings {
  bool saveToFile = true;
  bool copyToClipboard = true;
  bool rememberLastRegion = false;
  bool showCursor = false;
  ScreenshotTimer timer = ScreenshotTimer::Off;
  bool annotate = false;
  bool showPreview = true;
  bool pipeToCommand = false;
  // Adds the capture mode (region, window, ...) to saved filenames.
  bool appendModeSuffix = true;
  std::string pipeCommand;
  std::string directory;       // empty = XDG Pictures directory
  std::string filenamePattern; // empty = screenshot_%Y%m%d_%H%M%S
  ScreenshotFormat format = ScreenshotFormat::Png;

  bool operator==(const ScreenshotSettings&) const = default;
};

// The screenshot settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const ScreenshotSettings& screenshotSettings(const Config& config);
