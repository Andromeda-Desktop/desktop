#pragma once

#include <string>

// Whether a TryExec value names a program that is installed: a path, or a name looked up in $PATH.
[[nodiscard]] bool executableExists(const std::string& program);
