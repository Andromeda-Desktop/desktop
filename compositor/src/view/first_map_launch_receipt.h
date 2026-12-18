#pragma once

#include "protocols/latest_request.h"
#include "util/tracked.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace andromeda {

  enum class OpeningRestorePhase { Configure, Map };

  // A guarded document is a new root, never a crash/session recovery. Its
  // placement comes from the original Open, not an app-wide restore record.
  // Ordinary roots still inspect without consuming until their first map.
  [[nodiscard]] constexpr std::optional<bool> openingRestoreConsumption(
      bool guardedDocumentRoot, OpeningRestorePhase phase
  ) {
    if (guardedDocumentRoot) {
      return std::nullopt;
    }
    return phase == OpeningRestorePhase::Map;
  }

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
      LatestRequest::Ticket workspaceActivation;
      LatestRequest::Ticket sessionTicket;
      Clock::time_point deadline;
    };
    struct Map {
      bool firstMap = false;
      bool usedOrdinaryLaunchOrigin = false;
      bool visibleAndFocused = false;
      bool sessionUnlocked = false;
      LatestRequest::Ticket sessionTicket;
      const Workspace* workspace = nullptr;
      const Output* output = nullptr;
    };

    explicit FirstMapLaunchReceipt(Origin origin) : m_origin(std::move(origin)) {}
    FirstMapLaunchReceipt(const FirstMapLaunchReceipt&) = delete;
    FirstMapLaunchReceipt& operator=(const FirstMapLaunchReceipt&) = delete;
    FirstMapLaunchReceipt(FirstMapLaunchReceipt&& other) noexcept : m_origin(std::exchange(other.m_origin, std::nullopt)) {}

    [[nodiscard]] bool validOrigin(Clock::time_point now, LatestRequest::Ticket sessionTicket) const {
      return m_origin && originCurrent(*m_origin, now, sessionTicket);
    }

    [[nodiscard]] bool consume(const Map& map, Clock::time_point now) {
      auto origin = std::exchange(m_origin, std::nullopt);
      return origin && originCurrent(*origin, now, map.sessionTicket)
          && map.firstMap && map.usedOrdinaryLaunchOrigin && map.visibleAndFocused && map.sessionUnlocked
          && origin->workspace == map.workspace && origin->output == map.output;
    }

  private:
    static bool originCurrent(const Origin& origin, Clock::time_point now, LatestRequest::Ticket sessionTicket) {
      return sessionTicket == origin.sessionTicket && now < origin.deadline
          && origin.source && origin.source->mapped() && origin.workspace && origin.output
          && origin.workspace->active() && origin.workspace->activationCurrent(origin.workspaceActivation)
          && origin.source->workspace() == origin.workspace.get() && origin.source->currentOutput() == origin.output.get();
    }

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
    void publish(bool accepted, LatestRequest::Ticket sessionTicket, std::function<bool()> stillPlaced = {}) {
      if (m_state == State::Watching) {
        m_state = State::Ready;
        m_result = accepted;
        m_sessionTicket = sessionTicket;
        m_stillPlaced = std::move(stillPlaced);
      }
    }
    // The broker drains this from its own dispatch after View state settles.
    // A lock or other session transition after map invalidates a positive.
    [[nodiscard]] std::optional<bool> take(LatestRequest::Ticket sessionTicket) {
      if (m_state != State::Ready) {
        return std::nullopt;
      }
      m_state = State::Taken;
      auto stillPlaced = std::move(m_stillPlaced);
      return m_result && m_sessionTicket == sessionTicket && (!stillPlaced || stillPlaced());
    }

  private:
    enum class State { Unused, Watching, Ready, Taken };
    State m_state = State::Unused;
    LatestRequest::Ticket m_sessionTicket;
    bool m_result = false;
    std::function<bool()> m_stillPlaced;
  };

} // namespace andromeda
