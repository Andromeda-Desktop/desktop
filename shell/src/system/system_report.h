#pragma once

#include "protocols/toml.h"

// The distro and compositor part of the support report.
[[nodiscard]] toml::table systemReport();
