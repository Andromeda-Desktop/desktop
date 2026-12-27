#pragma once

#include <filesystem>
#include <string>

// The app id to name when minting the token for openTerminalIn, so a frozen running Terminal wakes for the request.
inline constexpr const char* kTerminalAppId = "dev.andromeda.Terminal";

// Opens andromeda-terminal in `dir` (Open Terminal Here). The terminal activates its window with `activationToken`
// (empty: the compositor only marks it urgent). False when it is not on PATH or did not start.
[[nodiscard]] bool openTerminalIn(const std::filesystem::path& dir, const std::string& activationToken);
