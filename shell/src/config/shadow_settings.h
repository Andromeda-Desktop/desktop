#pragma once

#include "ui/shadow_style.h"

struct Config;

// The [shell.shadow] settings in a loaded config. A reload or a write of any setting ends the reference: do not store
// it.
[[nodiscard]] const ShadowStyle& shadowSettings(const Config& config);
