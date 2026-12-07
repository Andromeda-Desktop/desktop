#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace andromeda {

  // A laptop's own panel, by connector name.
  [[nodiscard]] constexpr bool builtInPanelName(std::string_view connector) {
    return connector.starts_with("eDP-") || connector.starts_with("LVDS-") || connector.starts_with("DSI-");
  }

  // One output as the lid hold sees it.
  struct LidHoldOutput {
    bool builtIn = false;
    // On the desktop now (a mirror is not).
    bool desktopEnabled = false;
    // Shows another display's frame: it is not on the desktop, so the lid never holds it.
    bool mirroring = false;
    // On the desktop by config and session choices, ignoring the lid.
    bool policyEnabled = false;
    // lid_close = "disable".
    bool disableOnLid = false;
  };

  enum class LidHoldAction : uint8_t { None, Disable, Enable };

  // A closed lid holds a built-in panel with lid_close = "disable" off while a display that is not built in is on the
  // desktop. A mirroring panel is never held.
  [[nodiscard]] bool lidHolds(std::span<const LidHoldOutput> outputs, size_t index, bool lidClosed);

  // What brings `outputs[index]` to its wanted state: a built-in panel is on exactly when its policy says so and
  // the lid does not hold it. Outputs that are not built in are never changed.
  [[nodiscard]] LidHoldAction lidHoldAction(std::span<const LidHoldOutput> outputs, size_t index, bool lidClosed);

} // namespace andromeda
