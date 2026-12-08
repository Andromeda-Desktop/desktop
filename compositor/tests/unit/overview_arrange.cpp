#include "check.h"
#include "overview/arrange.h"
#include "overview/style.h"

#include <cmath>

using namespace andromeda::ov;

namespace {
  constexpr double kW = 1280;
  constexpr double kH = 800;
  const Rect kUsable{8, 44, kW - 16, kH - 44 - 84};

  bool inside(const Rect& r, const Rect& box, double slack = 0.5) {
    return r.x >= box.x - slack
        && r.y >= box.y - slack
        && r.x + r.w <= box.x + box.w + slack
        && r.y + r.h <= box.y + box.h + slack;
  }

  bool overlap(const Rect& a, const Rect& b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
  }

  // The prototype's start state: Main scrolls three columns (the third off screen), Chat and Media hold two each.
  Input sample(Arrangement mainArrangement, size_t workspaces = 3) {
    Input in{kW, kH, kUsable, {}, 0, std::nullopt, 0.5, false};
    Workspace main{mainArrangement, {{1, {8, 44, 628, 672}}, {2, {644, 44, 628, 672}}, {3, {1280, 44, 416, 672}}}};
    in.workspaces.push_back(main);
    uint32_t id = 10;
    for (size_t i = 1; i < workspaces; ++i) {
      in.workspaces.push_back({Arrangement::Scrolling, {{id++, {8, 44, 628, 672}}, {id++, {644, 44, 628, 672}}}});
    }
    return in;
  }
} // namespace

ANDROMEDA_TEST(spacesMatchesThePrototypeAt1280x800) {
  const Placement p = place(Style::Spaces, sample(Arrangement::Scrolling));
  CHECK_EQ(p.cards.size(), size_t{3});
  CHECK_EQ(p.cards[0].rect.y, 52.0);
  CHECK_EQ(p.cards[0].rect.h, 88.0);
  CHECK_EQ(p.cards[0].rect.w, 140.8);
  CHECK(p.filter.has_value() && p.filter->y == 168.0);
  CHECK(p.main.has_value() && p.main->y == 216.0 && p.main->y + p.main->h == 768.0);
  CHECK(p.plus.has_value() && p.plus->x == p.cards[2].rect.x + 140.8 + 16 && p.plus->w == 70.4);
}

// A fullscreen window reaches under the bar and the dock; the screen frame still holds its whole card.
ANDROMEDA_TEST(spacesScrollingFrameHoldsAFullscreenWindow) {
  Input in{kW, kH, kUsable, {}, 0, std::nullopt, 0.5, false};
  in.workspaces.push_back({Arrangement::Scrolling, {{1, {0, 0, kW, kH}}}});
  const Placement p = place(Style::Spaces, in);
  const WindowPlace* w = findWindow(p, 1);
  CHECK(w != nullptr && p.viewport.has_value() && inside(w->rect, *p.viewport));
}

ANDROMEDA_TEST(spacesScrollingShowsTheWholeStripInsideTheMainArea) {
  const Placement p = place(Style::Spaces, sample(Arrangement::Scrolling));
  for (uint32_t id : {1U, 2U, 3U}) {
    const WindowPlace* w = findWindow(p, id);
    CHECK(w != nullptr && inside(w->rect, *p.main));
  }
  CHECK(!findWindow(p, 1)->dimmed);
  CHECK(findWindow(p, 3)->dimmed);
  CHECK(p.viewport.has_value() && inside(*p.viewport, *p.main));
  // The off-screen column sits right of the frame marking the screen.
  CHECK(findWindow(p, 3)->rect.x >= p.viewport->x + p.viewport->w - 4);
}

ANDROMEDA_TEST(otherWorkspacesShrinkIntoTheirThumbCutToTheOutput) {
  for (Style style : {Style::Spaces, Style::TaskView}) {
    const Placement p = place(style, sample(Arrangement::Scrolling));
    for (const WindowPlace& w : p.windows) {
      if (w.workspace == 0) {
        continue;
      }
      CHECK_EQ(w.opacity, 1.0);
      CHECK(inside(w.rect, p.cards[w.workspace].rect));
    }
  }
  Input in = sample(Arrangement::Scrolling);
  in.current = 1;
  const Placement p = place(Style::Spaces, in);
  // Main's off-screen column hangs past the output, so its miniature is cut there.
  CHECK(findWindow(p, 3)->clip.has_value() && findWindow(p, 3)->clip->right == 416.0);
}

ANDROMEDA_TEST(freeWorkspacesSpreadWithoutOverlap) {
  Input in = sample(Arrangement::Free);
  in.workspaces[0].members = {
      {1, {40, 70, 820, 560}}, {2, {380, 140, 780, 520}}, {3, {220, 300, 640, 380}}, {4, {200, 200, 500, 400}, true}
  };
  for (Style style : {Style::Spaces, Style::TaskView}) {
    const Placement p = place(style, in);
    for (uint32_t a = 1; a <= 4; ++a) {
      const WindowPlace* wa = findWindow(p, a);
      CHECK(wa != nullptr && inside(wa->rect, *p.main));
      for (uint32_t b = a + 1; b <= 4; ++b) {
        CHECK(!overlap(wa->rect, findWindow(p, b)->rect));
      }
    }
    CHECK_EQ(findWindow(p, 4)->opacity, 0.55);
  }
}

ANDROMEDA_TEST(exposeNeverUpscalesAndKeepsReadingOrder) {
  const ExposeItem items[] = {{1, {700, 60, 300, 200}}, {2, {60, 60, 300, 200}}};
  const auto out = exposeGrid(items, {0, 0, 1600, 900});
  CHECK(out[0].rect.w <= 300 * 0.7 + 1e-9);
  // Both reach the 0.7 cap in one column, so a second column adds no area and they stack; same 200 px band, so the
  // left window comes first (on top).
  CHECK_EQ(out[0].rect.x, out[1].rect.x);
  CHECK(out[1].rect.y < out[0].rect.y);
}

ANDROMEDA_TEST(taskViewKeepsScrollingWorkspacesSpreadOutToo) {
  const Placement p = place(Style::TaskView, sample(Arrangement::Scrolling));
  CHECK(!p.viewport.has_value());
  CHECK(p.cards[0].rect.y + p.cards[0].rect.h == kUsable.y + kUsable.h - 28);
  CHECK(p.main.has_value() && p.main->y + p.main->h <= p.cards[0].rect.y);
}

ANDROMEDA_TEST(thumbsShrinkToFitManyWorkspaces) {
  const Placement p = place(Style::Spaces, sample(Arrangement::Scrolling, 10));
  CHECK(p.plus.has_value());
  CHECK(p.cards.front().rect.x >= 40 - 0.5);
  CHECK(p.plus->x + p.plus->w <= kW - 40 + 0.5);
}

ANDROMEDA_TEST(stripCentresTheChosenRowAndScrollsFractionally) {
  Input in = sample(Arrangement::Scrolling);
  in.current = 1;
  const Placement p = place(Style::Strip, in);
  const Rect& row = p.cards[1].rect;
  CHECK(std::abs((row.y + row.h / 2) - (kH / 2 + 14)) < 1e-9);
  in.stripRow = 1.5;
  const Placement half = place(Style::Strip, in);
  const double mid = (half.cards[1].rect.y + half.cards[1].rect.h + half.cards[2].rect.y) / 2;
  CHECK(std::abs(mid - (kH / 2 + 14)) < 1e-9);
}

ANDROMEDA_TEST(stripRowsFollowAHorizontalWorkspaceAxis) {
  Input in = sample(Arrangement::Scrolling);
  in.horizontal = true;
  in.stripScale = 0.25;
  const Placement p = place(Style::Strip, in);
  CHECK_EQ(p.cards[0].rect.w, 320.0);
  CHECK_EQ(p.cards[1].rect.y, p.cards[0].rect.y);
  CHECK_EQ(p.cards[1].rect.x - p.cards[0].rect.x, 320.0 + 64.0);
}

ANDROMEDA_TEST(placeAtMorphsSpacesBetweenNeighbouringWorkspaces) {
  const Input in = sample(Arrangement::Scrolling);
  Input at1 = in;
  at1.current = 1;
  const Placement a = place(Style::Spaces, in);
  const Placement b = place(Style::Spaces, at1);
  const Placement mid = placeAt(Style::Spaces, in, 0.5);
  const Rect expected = lerpRect(findWindow(a, 10)->rect, findWindow(b, 10)->rect, 0.5);
  CHECK(findWindow(mid, 10)->rect == expected);
  CHECK(placeAt(Style::Spaces, in, 1.0).windows.size() == b.windows.size());
  CHECK(findWindow(placeAt(Style::Spaces, in, 1.0), 10)->rect == findWindow(b, 10)->rect);
  // Past either end the row clamps.
  CHECK(findWindow(placeAt(Style::Spaces, in, -3), 1)->rect == findWindow(a, 1)->rect);
}

ANDROMEDA_TEST(desktopRectsStepOneOutputPerWorkspace) {
  Input in = sample(Arrangement::Scrolling);
  const Rect desk{8, 44, 628, 672};
  CHECK(deskRect(in, desk, 2, 0.5) == (Rect{8, 44 + 1.5 * kH, 628, 672}));
  in.horizontal = true;
  CHECK(deskRect(in, desk, 0, 1) == (Rect{8 - kW, 44, 628, 672}));
  const Placement spaces = place(Style::Spaces, in);
  CHECK(cardDeskRect(in, spaces.cards[1], 0) == spaces.cards[1].rect);
  const Placement taskView = place(Style::TaskView, in);
  CHECK(cardDeskRect(in, taskView.cards[1], 0) == taskView.cards[1].rect);
}

ANDROMEDA_TEST(windowOpacityFadesHiddenMinimizedAndDimmedWindows) {
  WindowPlace place{};
  place.opacity = 1;
  CHECK_EQ(windowOpacity(place, false, 0.5), 1.0);
  CHECK_EQ(windowOpacity(place, true, 0.5), 0.5);
  place.opacity = 0;
  CHECK_EQ(windowOpacity(place, false, 0.0), 1.0);
  CHECK_EQ(windowOpacity(place, false, 0.25), 0.5);
  CHECK_EQ(windowOpacity(place, false, 0.5), 0.0);
  CHECK_EQ(windowOpacity(place, true, 1.0), 0.0);
  place.opacity = 1;
  place.dimmed = true;
  CHECK_EQ(windowOpacity(place, false, 1.0), 0.5);
  CHECK_EQ(windowOpacity(place, false, 2.0), 0.5);
}

// A jump across rows passes over none of them: Strip never draws a skipped row; Spaces and Task View morph straight
// from the first workspace's placement to the last one's.
ANDROMEDA_TEST(placeAtJumpSkipsTheRowsBetween) {
  Input in = sample(Arrangement::Scrolling, 5);
  in.jump = RowJump{.from = 0, .to = 3};
  Input plain = in;
  plain.jump.reset();
  for (double row = 0.0; row <= 3.0; row += 0.125) {
    // An open or close in flight grows the last workspace's windows from at most one output away.
    CHECK(std::abs(deskRect(in, {0, 0, kW, kH}, 3, row).y) <= kH + 1e-6);
    for (const WindowPlace& w : placeAt(Style::Strip, in, row).windows) {
      if (w.workspace == 1 || w.workspace == 2) {
        CHECK_EQ(w.opacity, 0.0);
      }
    }
    for (const Style style : {Style::Spaces, Style::TaskView}) {
      const Placement a = placeAt(style, plain, 0.0);
      const Placement b = placeAt(style, plain, 3.0);
      for (const WindowPlace& w : placeAt(style, in, row).windows) {
        const WindowPlace* from = findWindow(a, w.id);
        const WindowPlace* to = findWindow(b, w.id);
        if (from != nullptr && to != nullptr) {
          const double t = row / 3.0;
          CHECK(std::abs(w.rect.x - (from->rect.x + (to->rect.x - from->rect.x) * t)) < 1e-6);
          CHECK(std::abs(w.rect.y - (from->rect.y + (to->rect.y - from->rect.y) * t)) < 1e-6);
        }
      }
    }
  }
}

// A fling released between rows (from 0.4) and sent back to the row it left draws the plain rows once the row passes
// `from`, so it lands on row 0 with no jump at the end.
ANDROMEDA_TEST(placeAtBehindAFlingIsPlain) {
  Input in = sample(Arrangement::Scrolling, 5);
  in.jump = RowJump{.from = 0.4, .to = 4};
  Input plain = in;
  plain.jump.reset();
  CHECK_EQ(jumpStart(*in.jump), 0.0);
  for (double row = 0.0; row < 0.4; row += 0.125) {
    CHECK_EQ(shownRow(in.jump, row), row);
    for (const Style style : {Style::Strip, Style::Spaces, Style::TaskView}) {
      const Placement want = placeAt(style, plain, row);
      for (const WindowPlace& w : placeAt(style, in, row).windows) {
        const WindowPlace* p = findWindow(want, w.id);
        CHECK(p != nullptr && std::abs(w.rect.x - p->rect.x) < 1e-6 && std::abs(w.rect.y - p->rect.y) < 1e-6);
      }
    }
  }
}

ANDROMEDA_TEST(spacesThumbsOnlyRevealAfterTheMovingFrameClearsTheirStrip) {
  Input in = sample(Arrangement::Scrolling);
  const auto revealAt = [&](const Placement& placement, double progress) {
    return thumbReveal(Style::Spaces, placement, placement.main->y * progress, in.ui);
  };
  for (const double ui : {0.75, 1.0, 1.5, 2.0}) {
    in.ui = ui;
    const Placement p = place(Style::Spaces, in);
    const double clearAt = p.filter->y / p.main->y;
    CHECK(0.0 < clearAt && clearAt < 1.0);
    CHECK_EQ(revealAt(p, 0.0), 0.0);
    CHECK_EQ(revealAt(p, clearAt - 0.01), 0.0);
    const double first = thumbReveal(Style::Spaces, p, p.filter->y + 6.0 * ui, ui);
    const double later = thumbReveal(Style::Spaces, p, p.filter->y + 18.0 * ui, ui);
    CHECK(0.0 < first && first < later && later < 1.0);
    CHECK(!thumbInteractive(Style::Spaces, first));
    CHECK(thumbInteractive(Style::Spaces, later));
    CHECK_EQ(revealAt(p, 1.0), 1.0);
    // Swiping backward or canceling follows the same curve, with no second trigger.
    CHECK_EQ(thumbReveal(Style::Spaces, p, p.filter->y + 6.0 * ui, ui), first);
    CHECK_EQ(revealAt(p, 0.0), 0.0);
  }
  for (const Style style : {Style::Strip, Style::TaskView}) {
    CHECK_EQ(thumbReveal(style, place(style, in), 0.0, in.ui), 1.0);
    CHECK(thumbInteractive(style, 0.0));
  }
}

ANDROMEDA_TEST(spacesThumbsWaitForAnOverhangingWindowToo) {
  const Placement p = place(Style::Spaces, sample(Arrangement::Free));
  const double mainTop = p.filter->y + 24.0;
  const double x = p.cards[0].rect.x;
  const Rect movingWindow{x, p.filter->y - 10, 250.0, 160.0};
  CHECK_EQ(thumbReveal(Style::Spaces, p, thumbClearanceTop(p, mainTop, movingWindow), 1.0), 0.0);
  CHECK_EQ(thumbClearanceTop(p, mainTop, {x - 250.0, movingWindow.y, 250.0, 160.0}), mainTop);
  CHECK_EQ(thumbClearanceTop(p, mainTop, {x, -160.0, 250.0, 160.0}), mainTop);
}

ANDROMEDA_TEST(spacesThumbsReachFullOpacityOnAConstrainedPlacement) {
  Placement p = place(Style::Spaces, sample(Arrangement::Free));
  p.main->y = p.filter->y + 8.0; // less than the normal reveal distance
  CHECK_EQ(thumbReveal(Style::Spaces, p, p.filter->y, 1.0), 0.0);
  CHECK_EQ(thumbReveal(Style::Spaces, p, p.filter->y + 4.0, 1.0), 0.5);
  CHECK_EQ(thumbReveal(Style::Spaces, p, p.main->y, 1.0), 1.0);
}

int main() { return RUN_TESTS(); }
