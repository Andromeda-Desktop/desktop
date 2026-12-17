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
      uint64_t sessionGeneration = 0;
      Clock::time_point deadline;
    };
    struct Map {
      bool firstMap = false;
      bool usedOrdinaryLaunchOrigin = false;
      bool visibleAndFocused = false;
      bool sessionUnlocked = false;
      uint64_t sessionGeneration = 0;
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
          || map.sessionGeneration != origin->sessionGeneration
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

  // Server-side request owner holds this mailbox; the View only holds a weak
  // reference. Neither map nor teardown invokes application/broker callbacks.
  // Arm once for the exact View; publish a terminal result even on cancellation.
  class FirstMapPlacementReply {
  public:
    FirstMapPlacementReply() = default;
    FirstMapPlacementReply(const FirstMapPlacementReply&) = delete;
    FirstMapPlacementReply& operator=(const FirstMapPlacementReply&) = delete;

    [[nodiscard]] bool arm() {
      if (m_state != State::Unused) {
        return false;
      }
      m_state = State::Watching;
      return true;
    }
    [[nodiscard]] bool awaitingResult() const { return m_state == State::Watching; }
    void publish(bool accepted, uint64_t sessionGeneration) {
      if (m_state == State::Watching) {
        m_state = State::Ready;
        m_result = accepted;
        m_sessionGeneration = sessionGeneration;
      }
    }
    // The broker drains this from its own dispatch after View state settles.
    // A lock or other session transition after map invalidates a positive.
    [[nodiscard]] std::optional<bool> take(uint64_t sessionGeneration) {
      if (m_state != State::Ready) {
        return std::nullopt;
      }
      m_state = State::Taken;
      return m_result && m_sessionGeneration == sessionGeneration;
    }

  private:
    enum class State { Unused, Watching, Ready, Taken };
    State m_state = State::Unused;
    uint64_t m_sessionGeneration = 0;
    bool m_result = false;
  };

} // namespace andromeda
