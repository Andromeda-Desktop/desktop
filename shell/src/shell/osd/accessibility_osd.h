#pragma once

#include <cstdint>
#include <functional>
#include <string>

class OsdOverlay;

// The OSD of a key gesture (dsk_shell_v1.accessibility_toggled): what went on or off, with Undo. Undo writes the old
// value through `write` and says the state it brought back.
void showAccessibilityOsd(
    OsdOverlay& overlay, std::uint32_t feature, bool enabled,
    std::function<void(const std::string& key, const std::string& value)> write
);
