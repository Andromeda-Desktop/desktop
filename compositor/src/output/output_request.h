#pragma once

#include "output/display_store.h"
#include "wlr.h"

#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace andromeda {

  class Output;

  // A panel's turn with the computer; nullopt goes back to the transform its user chose.
  struct OutputTurn {
    Output* output = nullptr;
    std::optional<wl_output_transform> transform;

    bool operator==(const OutputTurn&) const = default;
  };

  // A held panel's enable in a restored layout: the set's choice for when the lid opens, recorded on commit.
  struct HeldOutputEnable {
    std::string name;
    bool enabled = false;
  };

  struct OutputEnableRequest {
    Output* output = nullptr;
    bool enabled = false;
    // The lid hold's own enable: it saves nothing and records no session choice.
    bool lid = false;
  };

  struct OutputLayoutRequest {
    std::vector<std::string> names; // sorted: the set it was found for
    std::vector<SavedOutput> outputs;
    std::vector<HeldOutputEnable> heldEnables;
  };

  // A display change the compositor asks for itself; its heads are built from live state when it starts.
  using OutputRequest = std::variant<OutputEnableRequest, OutputLayoutRequest, OutputTurn>;

} // namespace andromeda
