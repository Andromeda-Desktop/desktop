#pragma once

#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"

#include <vector>

[[nodiscard]] std::vector<KeyChord> defaultKeybindSet(KeybindAction action);
