#pragma once

#include "shell/settings/idle_times.h"

#include <memory>
#include <string>

class Flex;

namespace settings {

  // What happens after the last input, as stops on one line; steps within half a minute share a stop.
  [[nodiscard]] std::unique_ptr<Flex> awayLine(const idle_times::Away& away, float scale);

  // When the session locks by itself, in words.
  [[nodiscard]] std::string locksText(const idle_times::Away& away);

} // namespace settings
