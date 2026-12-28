#pragma once

struct Config;

// Text copied from pictures (docs/copy-text.md); the apps read both through the Settings portal.
struct PictureTextConfig {
  bool keepLineBreaks = true;
  bool selectInViewer = true;

  bool operator==(const PictureTextConfig&) const = default;
};

// The [shell.picture_text] settings in a loaded config. A reload or a write of any setting ends the reference: do not
// store it.
[[nodiscard]] const PictureTextConfig& pictureTextSettings(const Config& config);
