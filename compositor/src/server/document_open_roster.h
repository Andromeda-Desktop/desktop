#pragma once

#include "protocols/latest_request.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace andromeda::document_open {

  // These facts are assembled by the compositor from its own resources. In a
  // future transport, a client's Open message or app id must not supply them.
  enum class Grant { Ordinary, Verified, Rejected };

  struct Host {
    uint64_t rootGeneration = 0; // exact live root in the requesting Wayland connection
    uint64_t placementGeneration = 0; // changes even if a toplevel later returns to the same location
    uint64_t workspaceGeneration = 0;
    uint64_t outputGeneration = 0;
    bool eligible = false; // ordinary mapped toplevel with known placement
    bool operator==(const Host&) const = default;
  };

  struct Origin {
    uint64_t workspaceGeneration = 0;
    uint64_t outputGeneration = 0;
    LatestRequest::Ticket activation;
    bool operator==(const Origin&) const = default;
  };

  enum class Choice { Ordinary, Cancel, FreshHere, LocalSlot };
  struct Decision {
    Choice choice = Choice::Cancel;
    std::optional<std::size_t> slot;
    bool operator==(const Decision&) const = default;
  };

  // One pass maps the client ordering to compositor-owned root incarnations.
  // observed contains ALL existing committed hosts for this connection and
  // policy scope, not the result of resolving only the roots the client listed.
  [[nodiscard]] inline Decision resolve(
      Grant grant, const Origin& issued, const Origin& current, std::span<const uint64_t> requested,
      std::span<const Host> observed
  ) {
    if (grant == Grant::Ordinary) {
      return {.choice = Choice::Ordinary, .slot = std::nullopt};
    }
    if (grant != Grant::Verified
        || issued != current
        || issued.workspaceGeneration == 0
        || issued.outputGeneration == 0
        || requested.empty()
        || requested.size() != observed.size()) {
      return {};
    }
    std::optional<std::size_t> local;
    for (std::size_t i = 0; i != requested.size(); ++i) {
      const auto root = requested[i];
      const auto previous = requested.first(i);
      if (!root || std::ranges::find(previous, root) != previous.end()) {
        return {};
      }
      const auto host = std::ranges::find(observed, root, &Host::rootGeneration);
      if (host == observed.end()
          || !host->eligible
          || !host->workspaceGeneration
          || !host->outputGeneration
          || std::ranges::count(observed, root, &Host::rootGeneration) != 1) {
        return {};
      }
      if (host->workspaceGeneration == issued.workspaceGeneration) {
        if (host->outputGeneration != issued.outputGeneration || local) {
          return {}; // No unambiguous local host; a broker must not choose a global representative.
        }
        local = i;
      }
    }
    return local ? Decision{.choice = Choice::LocalSlot, .slot = local}
                 : Decision{.choice = Choice::FreshHere, .slot = std::nullopt};
  }

  // The result may outlive a readiness/preflight step. Do not validate just
  // the returned slot or compare the final workspace without its generation.
  [[nodiscard]] inline bool unchanged(std::span<const Host> before, std::span<const Host> now) {
    return !before.empty() && before.size() == now.size()
        && std::ranges::all_of(before, [&](const Host& old) {
             return old.rootGeneration != 0
                 && std::ranges::count(before, old.rootGeneration, &Host::rootGeneration) == 1
                 && std::ranges::count(now, old) == 1;
           });
  }

} // namespace andromeda::document_open
