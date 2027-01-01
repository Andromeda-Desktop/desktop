#pragma once

#include "input/text_typing.h"

#include <cstdint>
#include <functional>

struct wlr_keyboard;
struct wlr_keyboard_modifiers;
struct wlr_seat_client;

namespace andromeda {

  // How typed keys reach a client: through the seat, or beside it.
  struct TypingRoute {
    std::function<void(const wlr_keyboard_modifiers&)> modifiers;
    std::function<void(uint32_t keycode, uint32_t state)> key;
  };

  // Types `run` into `client`, under its temporary keymap when it has one and else in `layout` of `own`, the keymap the
  // client holds before and after. False when it typed nothing.
  bool sendTypedRun(
      const TypedRun& run, wlr_seat_client* client, const wlr_keyboard& own, xkb_layout_index_t layout,
      const TypingRoute& route
  );

} // namespace andromeda
