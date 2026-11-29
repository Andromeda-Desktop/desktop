#pragma once

#include <filesystem>

// Opens andromeda-terminal in `dir` (Open Terminal Here). False when it is not on PATH or did not start.
[[nodiscard]] bool openTerminalIn(const std::filesystem::path& dir);
