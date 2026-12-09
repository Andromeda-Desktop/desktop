#pragma once

#include <filesystem>
#include <string>

// Opens andromeda-terminal in `dir` (Open Terminal Here). The terminal activates its window with `activationToken`
// (empty: the compositor only marks it urgent). False when it is not on PATH or did not start.
[[nodiscard]] bool openTerminalIn(const std::filesystem::path& dir, const std::string& activationToken);
