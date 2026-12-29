#pragma once

#include <string>
#include <string_view>

// The owner of a source file: its folder below src, or the file itself in app/features.
[[nodiscard]] std::string ownerOfSource(std::string_view file);

// One line per owner with what it cost since the start, tab-separated with a header line; the most wake-ups first.
[[nodiscard]] std::string ownerReport();
