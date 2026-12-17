#pragma once

#include "util/tracked.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>

namespace andromeda {

  // A one-shot observation of the result of policy that the compositor has
  // ALREADY authorized. This is not an activation grant or a placement rule.
  // The caller binds this to the exact destination root's first map and
  // supplies the origin captured from the verified input at issuance.
  template <class Source, class Workspace, class Output> class FirstMapLaunchReceipt {
  public:
    using Clock = std::chrono::steady_clock;
    struct Origin {
      Ref<Source> source;
      Ref<Workspace> workspace;
      Ref<Output> output;
      uint64_t workspaceActivation = 0;
      Clock::time_point deadline;
    };
    struct Map {
      bool firstMap = false;
      bool usedOrdinaryLaunchOrigin = false;
      bool visibleAndFocused = false;
      bool sessionUnlocked = false;
      const Workspace* workspace = nullptr;
      const Output* output = nullptr;
    };

    explicit FirstMapLaunchReceipt(Origin origin) : m_origin(std::move(origin)) {}
    FirstMapLaunchReceipt(const FirstMapLaunchReceipt&) = delete;
    FirstMapLaunchReceipt& operator=(const FirstMapLaunchReceipt&) = delete;
    FirstMapLaunchReceipt(FirstMapLaunchReceipt&& other) noexcept : m_origin(std::exchange(other.m_origin, std::nullopt)) {}

    [[nodiscard]] bool consume(const Map& map, Clock::time_point now) {
      auto origin = std::exchange(m_origin, std::nullopt);
      if (!origin
          || !map.firstMap
          || !map.usedOrdinaryLaunchOrigin
          || !map.visibleAndFocused
          || !map.sessionUnlocked
          || now >= origin->deadline
          || !origin->source
          || !origin->source->mapped()
          || !origin->workspace
          || !origin->output) {
        return false;
      }
      return origin->workspace == map.workspace
          && origin->output == map.output
          && origin->workspace->active()
          && origin->workspace->activationGeneration() == origin->workspaceActivation
          && origin->source->workspace() == map.workspace
          && origin->source->currentOutput() == map.output;
    }

  private:
    std::optional<Origin> m_origin;
  };

} // namespace andromeda
