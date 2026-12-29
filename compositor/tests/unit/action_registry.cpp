#include "check.h"
#include "server/actions.h"
#include "settings/keybind_parse.h"

#include <cstddef>

using andromeda::actionHandlerFor;
using andromeda::actionRegistryComplete;
using andromeda::KeybindAction;

ANDROMEDA_TEST(everyAdvertisedActionHasExactlyOneHandler) { CHECK(actionRegistryComplete()); }

ANDROMEDA_TEST(everyActionEnumValueHasAHandler) {
  CHECK(actionHandlerFor(KeybindAction::None) == nullptr);
  for (size_t index = 1; index < static_cast<size_t>(KeybindAction::Count); ++index) {
    CHECK(actionHandlerFor(static_cast<KeybindAction>(index)) != nullptr);
  }
  CHECK(actionHandlerFor(KeybindAction::Count) == nullptr);
}

int main() { return RUN_TESTS(); }
