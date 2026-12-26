#include "capture/page_scroller.h"

#include <algorithm>
#include <utility>

namespace page_scroller {

  namespace {

    template <class... F> struct Overload : F... {
      using F::operator()...;
    };

    bool covers(const LogicalRect& rect, int x, int y) {
      return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
    }

  } // namespace

  Point scrollPoint(const LogicalRect& area, const LogicalRect& panel, const LogicalRect& button) {
    const Point middle{area.x + area.width / 2, area.y + area.height / 2};
    std::vector<int> columns{middle.x};
    std::vector<int> rows{middle.y};
    // The middles of what a rectangle leaves of the area on each of its sides.
    for (const LogicalRect& rect : {panel, button}) {
      columns.push_back((area.x + rect.x) / 2);
      columns.push_back((rect.x + rect.width + area.x + area.width) / 2);
      rows.push_back((area.y + rect.y) / 2);
      rows.push_back((rect.y + rect.height + area.y + area.height) / 2);
    }
    std::optional<Point> best;
    const auto distance = [&](const Point& point) {
      const auto dx = static_cast<std::int64_t>(point.x - middle.x);
      const auto dy = static_cast<std::int64_t>(point.y - middle.y);
      return dx * dx + dy * dy;
    };
    for (const int x : columns) {
      for (const int y : rows) {
        const Point point{x, y};
        if (covers(area, x, y)
            && !covers(panel, x, y)
            && !covers(button, x, y)
            && (!best || distance(point) < distance(*best))) {
          best = point;
        }
      }
    }
    return best.value_or(middle);
  }

  std::vector<Action> PageScroller::handle(const Event& event) {
    return std::visit(
        Overload{
            [this](Started) -> std::vector<Action> {
              if (m_run) {
                return {};
              }
              m_run = Run{.flight = {.notches = 1, .startTop = m_top}, .farthest = m_top};
              return {Step{1}, WaitQuiet{kSettle}};
            },
            [this](const Picture& picture) { return track(picture); },
            [this](Quiet) { return m_run ? settle() : std::vector<Action>{}; },
            [this](Gone) { return m_run ? end(Reason::Gone) : std::vector<Action>{}; },
            [this](Stop) { return m_run ? end(Reason::Stopped) : std::vector<Action>{}; },
        },
        event
    );
  }

  std::vector<Action> PageScroller::track(const Picture& picture) {
    if (std::holds_alternative<page_stitcher::Full>(picture.outcome)) {
      return m_run ? end(Reason::Full) : std::vector<Action>{};
    }
    // Whether the picture shows something else than the one before: only then the page may still be moving.
    bool moved = false;
    if (const auto* same = std::get_if<page_stitcher::Same>(&picture.outcome)) {
      // The view is where the last placed picture was: a lost page is found again.
      moved = std::exchange(m_lost, false);
      if (m_run && same->changed) {
        m_run->flight.unplaced = true;
      }
    } else if (std::holds_alternative<page_stitcher::Started>(picture.outcome)) {
      m_areaRows = picture.pageRows;
      m_top = 0;
      m_lost = false;
    } else if (const auto* grew = std::get_if<page_stitcher::Grew>(&picture.outcome)) {
      if (grew->at == page_stitcher::Edge::End) {
        m_top = std::max(0, picture.pageRows - m_areaRows);
      } else {
        // The page's rows are counted from its new start.
        if (m_run) {
          m_run->flight.startTop += grew->rows;
          m_run->farthest += grew->rows;
        }
        m_top = 0;
      }
      m_lost = false;
      moved = true;
    } else if (const auto* seen = std::get_if<page_stitcher::Seen>(&picture.outcome)) {
      moved = m_lost || seen->offset != m_top;
      m_top = seen->offset;
      m_lost = false;
    } else if (std::holds_alternative<page_stitcher::Lost>(picture.outcome)) {
      m_lost = true;
      moved = true;
    }
    if (!m_run || !moved || ++m_run->flight.pictures > kMaxPictures) {
      return {};
    }
    return {WaitQuiet{kSettle}};
  }

  std::vector<Action> PageScroller::settle() {
    Run& run = *m_run;
    Flight& flight = run.flight;
    if (flight.notches < 0) {
      if (m_lost) {
        return back();
      }
      return run.lostAtOne >= 3 ? end(Reason::Lost) : forward();
    }
    if (m_lost) {
      run.cap = std::max(1, flight.notches / 2);
      if (flight.notches == 1 || run.lostAtOne > 0) {
        ++run.lostAtOne;
      }
      run.owed = flight.again ? 2 * flight.notches : flight.notches;
      return back();
    }
    if (const int rows = m_top - flight.startTop; rows > 0) {
      run.notchRows = std::max(run.notchRows, (rows + flight.notches - 1) / flight.notches);
      if (m_top > run.farthest) {
        run.farthest = m_top;
        run.lostAtOne = 0;
      }
      return forward();
    }
    if (flight.again) {
      // The page must never be short without a word: pictures that changed and joined nothing may hold more of it.
      return end(flight.unplaced ? Reason::Lost : Reason::PageEnd);
    }
    flight.again = true;
    flight.pictures = 0;
    return {Step{flight.notches}, WaitQuiet{kSlowSettle}};
  }

  std::vector<Action> PageScroller::forward() {
    Run& run = *m_run;
    int notches = run.notchRows > 0 ? std::clamp(m_areaRows * kMaxStepPercent / 100 / run.notchRows, 1, run.cap) : 1;
    // The same notch would show the same picture, so a loss at one notch is followed by a step of two.
    if (run.lostAtOne == 1) {
      notches = 2;
    }
    run.flight = {.notches = notches, .startTop = m_top};
    return {Step{notches}, WaitQuiet{kSettle}};
  }

  std::vector<Action> PageScroller::back() {
    Run& run = *m_run;
    if (run.owed == 0) {
      return end(Reason::Lost);
    }
    --run.owed;
    run.flight = {.notches = -1, .startTop = m_top};
    return {Step{-1}, WaitQuiet{kSlowSettle}};
  }

  std::vector<Action> PageScroller::end(Reason reason) {
    m_run.reset();
    return {End{reason}};
  }

} // namespace page_scroller
