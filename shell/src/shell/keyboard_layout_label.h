#pragma once

#include <cstdint>
#include <string>
#include <string_view>

enum class KeyboardLayoutDisplayMode : std::uint8_t { Short = 0, Full = 1 };

[[nodiscard]] KeyboardLayoutDisplayMode parseKeyboardLayoutDisplayMode(std::string_view value);
[[nodiscard]] std::string
formatKeyboardLayoutLabel(const std::string& layoutName, KeyboardLayoutDisplayMode displayMode);
// Like formatKeyboardLayoutLabel, but keeps an unrecognized name (e.g. "Mozc") instead of returning "--".
[[nodiscard]] std::string
resolveInputMethodLabel(const std::string& inputMethodName, KeyboardLayoutDisplayMode displayMode);
