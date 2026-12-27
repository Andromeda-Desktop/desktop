#pragma once

#include "design_tokens.h"
#include "motion/desk_motion.h"

namespace Style {

  [[nodiscard]] inline desk::motion::SpringConfig spring(const Tokens::Spring& token) {
    return {.damping = token.damping, .stiffness = token.stiffness};
  }

} // namespace Style
