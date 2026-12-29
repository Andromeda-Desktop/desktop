#pragma once

#include <string_view>
#include <vector>

namespace andromeda {

  struct EffectSlot;

  struct WindowEffectSlots {
    std::string_view id; // empty while the window has no foreign identifier
    EffectSlot& border;
    EffectSlot& window;
  };

  // What the effects ask of the windows. Windows implements it.
  class WindowEffectsPort {
  public:
    WindowEffectsPort(const WindowEffectsPort&) = delete;
    WindowEffectsPort& operator=(const WindowEffectsPort&) = delete;

    // The slots of the mapped windows, in the order of Windows::sorted.
    [[nodiscard]] virtual std::vector<WindowEffectSlots> effectSlots() const = 0;

  protected:
    WindowEffectsPort() = default;
    ~WindowEffectsPort() = default;
  };

} // namespace andromeda
