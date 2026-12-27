#pragma once

#include "compositors/output_management.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace settings {

  // One display as it was before a change that was never kept. The list of them is in the shell's state file from
  // before the change until Keep, or until each display is back: the compositor saves what is applied at once, so
  // without the list a crash, a logout or a held power button during the countdown would make a bad mode the one for
  // good.
  struct DisplayBefore {
    // Make, model and serial number: another monitor on the same connector is left alone.
    std::string monitor;
    OutputHeadConfig config; // OutputManagement::savedConfig
    // Set when changed too: the screen it showed ("" for its own picture) and its HDR mode.
    std::optional<std::string> mirrorOf;
    std::optional<std::string> hdr;

    bool operator==(const DisplayBefore&) const = default;
  };

  [[nodiscard]] DisplayBefore displayBefore(const OutputHead& head);

  // Adds the displays of `list` that are not in `newer`, and what `newer` does not say about those it has.
  [[nodiscard]] std::vector<DisplayBefore>
  joinedDisplays(std::vector<DisplayBefore> newer, const std::vector<DisplayBefore>& list);

  // What can be put back now: the displays of `list` that are connected. Nothing when that would leave every connected
  // display off, as after the only lit monitor was unplugged.
  [[nodiscard]] std::vector<OutputHeadConfig>
  connectedDisplays(const std::vector<DisplayBefore>& list, std::span<const OutputHead> heads);

  // The entries of `list` whose display is connected.
  [[nodiscard]] std::vector<DisplayBefore>
  connectedEntries(const std::vector<DisplayBefore>& list, std::span<const OutputHead> heads);

  [[nodiscard]] std::string displayUndoText(const std::vector<DisplayBefore>& list);
  // Empty for text that is not a list; a display that does not read is left out.
  [[nodiscard]] std::vector<DisplayBefore> readDisplayUndo(std::string_view text);

} // namespace settings
