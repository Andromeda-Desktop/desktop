#pragma once

#include "capture/page_stitcher.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

// Decides the wheel steps of a page that scrolls by itself. It has no clock and no connection: the caller sends the
// steps, runs the one timer and tells what each picture showed.
namespace page_scroller {

  inline constexpr int kMaxNotches = 8;
  // A step moves at most this share of the area's height.
  inline constexpr int kMaxStepPercent = 40;
  inline constexpr std::chrono::milliseconds kSettle{80};
  // For a step that has not moved anything yet: an app that loads or starts late.
  inline constexpr std::chrono::milliseconds kSlowSettle{600};
  // Pictures of one step that restart its timer: an area that never rests cannot hold the step open.
  inline constexpr int kMaxPictures = 120;

  struct Started {};
  // Every picture of the page, also while nothing scrolls, and the page's height in rows after it.
  struct Picture {
    page_stitcher::Outcome outcome;
    int pageRows = 0;
  };
  // The timer of the last WaitQuiet ran out.
  struct Quiet {};
  struct Gone {};
  struct Stop {};
  using Event = std::variant<Started, Picture, Quiet, Gone, Stop>;

  enum class Reason : std::uint8_t { PageEnd, Lost, Full, Gone, Stopped };
  // Down when positive.
  struct Step {
    int notches = 0;
    bool operator==(const Step&) const = default;
  };
  // Starts the timer anew.
  struct WaitQuiet {
    std::chrono::milliseconds time{};
    bool operator==(const WaitQuiet&) const = default;
  };
  struct End {
    Reason reason = Reason::PageEnd;
    bool operator==(const End&) const = default;
  };
  using Action = std::variant<Step, WaitQuiet, End>;

  struct Point {
    int x = 0;
    int y = 0;
    bool operator==(const Point&) const = default;
  };
  // Where the wheel steps go: the middle of the area, else the nearest place in it that neither rectangle covers. The
  // middle again when they cover all of it.
  [[nodiscard]] Point scrollPoint(const LogicalRect& area, const LogicalRect& panel, const LogicalRect& button);

  class PageScroller {
  public:
    [[nodiscard]] std::vector<Action> handle(const Event& event);
    [[nodiscard]] bool running() const noexcept { return m_run.has_value(); }

  private:
    // The step in flight.
    struct Flight {
      int notches = 0;
      int startTop = 0;
      int pictures = 0;
      // Sent once more because it moved nothing.
      bool again = false;
      // A picture showed something new where the view was, and joined nothing.
      bool unplaced = false;
    };
    struct Run {
      Flight flight;
      // The most a step may take: a lost picture lowers it for good.
      int cap = kMaxNotches;
      // The most rows one notch has been seen to move; zero until one has.
      int notchRows = 0;
      // Notches of a lost step that can still be taken back.
      int owed = 0;
      // Lost steps since the view last reached new ground, counted from the first of a single notch.
      int lostAtOne = 0;
      int farthest = 0;
    };

    [[nodiscard]] std::vector<Action> track(const Picture& picture);
    [[nodiscard]] std::vector<Action> settle();
    [[nodiscard]] std::vector<Action> forward();
    [[nodiscard]] std::vector<Action> back();
    [[nodiscard]] std::vector<Action> end(Reason reason);

    // The row of the page at the top of the view, by the last picture that was placed.
    int m_top = 0;
    int m_areaRows = 0;
    bool m_lost = false;
    std::optional<Run> m_run;
  };

} // namespace page_scroller
