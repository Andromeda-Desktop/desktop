#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace clock_text {

  [[nodiscard]] std::optional<std::string> normalizedClock(std::string_view value);

} // namespace clock_text
