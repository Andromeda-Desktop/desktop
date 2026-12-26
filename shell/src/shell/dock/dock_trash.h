#pragma once

#include "wayland/drag_and_drop.h"

#include <filesystem>
#include <functional>
#include <vector>

struct wl_output;

namespace shell::dock {

  // The dock's Trash as the bar's symbol uses it: the dock keeps the state and the file jobs, also while it has no row
  // of its own. Empty functions: no file service, so no Trash.
  struct TrashAccess {
    bool full = false;
    std::function<void(wl_output* output)> open;
    std::function<void(const std::vector<std::filesystem::path>& paths, DropTarget::Done done)> put;
    std::function<void()> changed; // set by the user of the state
  };

} // namespace shell::dock
