#pragma once

#include <cstdint>

namespace term {

// Whether programs in one terminal session may read the clipboard with OSC 52. The first read asks the user once;
// reads are refused until the answer comes. A host that cannot ask denies at once, so a session never waits on a
// question that nobody shows.
enum class Osc52Grant : std::uint8_t { Undecided, Asking, Allowed, Denied };

enum class Osc52GrantEvent : std::uint8_t {
  Read,    // a program asked to read
  Allow,   // the user's answer
  Deny,    // the user's answer, or the question was dismissed
  NoAsker, // the host has no way to ask, or the view is gone
};

[[nodiscard]] constexpr Osc52Grant nextOsc52Grant(Osc52Grant from, Osc52GrantEvent event) {
  switch (event) {
  case Osc52GrantEvent::Read:
    return from == Osc52Grant::Undecided ? Osc52Grant::Asking : from;
  case Osc52GrantEvent::Allow:
    return from == Osc52Grant::Asking ? Osc52Grant::Allowed : from;
  case Osc52GrantEvent::Deny:
  case Osc52GrantEvent::NoAsker:
    return from == Osc52Grant::Asking ? Osc52Grant::Denied : from;
  }
  return from;
}

} // namespace term
