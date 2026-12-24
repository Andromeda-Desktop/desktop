#pragma once

#include <functional>
#include <string>
#include <string_view>

// Why the lock asks for the password (rulebook 9.15 reason card) when something else has the card's place: the line under
// the password field says it instead. An error keeps that line, as it answers what was just typed.
namespace lock_prompt {

  // Joins two sentences, in the user's language.
  using Join = std::function<std::string(std::string_view first, std::string_view second)>;

  // `hint` is what the line says without the reason.
  inline std::string hintWithReason(
      std::string_view hint, bool error, bool typing, std::string_view title, std::string_view body, const Join& join
  ) {
    if (title.empty() || error || (typing && !hint.empty())) {
      return std::string(hint);
    }
    // Another way in still listens (a finger): both matter, and the line has no room for the details.
    return join(title, hint.empty() ? body : hint);
  }

  // Something else takes the reason card's place in `state` (an AuthColumn::State): the card goes, its reason stays.
  template <typename State> void moveReasonToHint(State& state, bool typing, const Join& join) {
    state.hint = hintWithReason(state.hint, state.hintError, typing, state.reasonTitle, state.reasonBody, join);
    state.reasonTitle.clear();
    state.reasonBody.clear();
  }

} // namespace lock_prompt
