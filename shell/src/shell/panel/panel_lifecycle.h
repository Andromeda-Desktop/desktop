#pragma once

#include <cstdint>
#include <utility>
#include <variant>

namespace panel_lifecycle {

  // The panel in hand, and beside it at most one retiring panel: one that finishes its Return on its own surface while
  // another panel opens.
  //   Closed       --BeginInit-->  Initializing
  //   Initializing --InitEnded-->  Open, or Closed when it failed; the last Requested replays
  //   Open         --BeginClose--> Closing
  //   Closing      --Reopen-->     Open: the same panel, pressed during its close
  //   Closing      --Retire-->     Closed, and the panel in hand becomes the retiring one (refused while one retires)
  //   Closing      --Recall-->     Open: the retiring panel comes back, and the one in hand retires in its place
  //   Closed       --Recall-->     Open: the retiring panel comes back
  //   not Initializing --Destroyed--> Closed
  //   retiring     --RetiredGone--> none, in any phase
  enum class Phase : std::uint8_t { Closed, Initializing, Open, Closing };

  struct CloseRequest {
    bool animate = true;
  };

  struct BeginInit {};
  struct InitEnded {
    bool ok = false;
  };
  struct BeginClose {};
  struct Destroyed {};
  struct Reopen {};
  struct Retire {};
  struct Recall {};
  struct RetiredGone {};

  // An open or close asked for while the surface initializes; the latest one replays when Initializing ends.
  template <typename OpenRequest> struct Requested {
    std::variant<OpenRequest, CloseRequest> request;
  };

  template <typename OpenRequest> class Lifecycle {
  public:
    using Replay = std::variant<std::monostate, OpenRequest, CloseRequest>;
    using Event = std::variant<
        BeginInit, InitEnded, BeginClose, Destroyed, Reopen, Retire, Recall, RetiredGone, Requested<OpenRequest>>;

    struct Result {
      bool accepted = false;
      Replay replay;
    };

    [[nodiscard]] Phase phase() const noexcept { return m_phase; }
    [[nodiscard]] bool initializing() const noexcept { return m_phase == Phase::Initializing; }
    [[nodiscard]] bool closing() const noexcept { return m_phase == Phase::Closing; }
    [[nodiscard]] bool retiring() const noexcept { return m_retiring; }

    Result apply(Event event) {
      return std::visit([this](auto&& e) { return on(std::forward<decltype(e)>(e)); }, std::move(event));
    }

  private:
    Result on(BeginInit /*event*/) { return advance(Phase::Closed, Phase::Initializing); }

    Result on(InitEnded event) {
      Result result = advance(Phase::Initializing, event.ok ? Phase::Open : Phase::Closed);
      if (result.accepted) {
        result.replay = std::exchange(m_pending, {});
      }
      return result;
    }

    Result on(BeginClose /*event*/) { return advance(Phase::Open, Phase::Closing); }

    Result on(Destroyed /*event*/) {
      // initialize() owns the surface on the stack: refuse the destroy and replay it as a close.
      if (m_phase == Phase::Initializing) {
        m_pending = CloseRequest{.animate = false};
        return {};
      }
      m_phase = Phase::Closed;
      return {.accepted = true, .replay = {}};
    }

    Result on(Reopen /*event*/) { return advance(Phase::Closing, Phase::Open); }

    Result on(Retire /*event*/) {
      if (m_retiring) {
        return {};
      }
      Result result = advance(Phase::Closing, Phase::Closed);
      m_retiring = result.accepted;
      return result;
    }

    Result on(Recall /*event*/) {
      if (!m_retiring || (m_phase != Phase::Closing && m_phase != Phase::Closed)) {
        return {};
      }
      m_retiring = m_phase == Phase::Closing;
      m_phase = Phase::Open;
      return {.accepted = true, .replay = {}};
    }

    Result on(RetiredGone /*event*/) { return {.accepted = std::exchange(m_retiring, false), .replay = {}}; }

    Result on(Requested<OpenRequest> event) {
      if (m_phase != Phase::Initializing) {
        return {};
      }
      std::visit([this](auto&& request) { m_pending = std::forward<decltype(request)>(request); }, std::move(event.request));
      return {.accepted = true, .replay = {}};
    }

    Result advance(Phase from, Phase to) {
      if (m_phase != from) {
        return {};
      }
      m_phase = to;
      return {.accepted = true, .replay = {}};
    }

    Phase m_phase = Phase::Closed;
    bool m_retiring = false;
    Replay m_pending;
  };

} // namespace panel_lifecycle
