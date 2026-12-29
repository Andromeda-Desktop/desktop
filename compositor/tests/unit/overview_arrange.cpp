#include "check.h"
#include "overview/arrange.h"
#include "overview/style.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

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

namespace {
  Input deckInput(double w, double h, size_t workspaces, double ui = 1.0, size_t current = 0) {
    Input in;
    in.width = w;
    in.height = h;
    in.usable = {0.0, 44.0 * ui, w, h - 44.0 * ui};
    in.workspaces.resize(workspaces);
    in.current = current;
    in.ui = ui;
    return in;
  }
} // namespace

ANDROMEDA_TEST(deckStyleRegistersNameAndPlaceDeck) {
  CHECK_EQ(styleName(Style::Deck), std::string_view{"deck"});
  CHECK(styleNamed("deck") == Style::Deck);
  const Placement p = place(Style::Deck, sample(Arrangement::Scrolling));
  CHECK_EQ(p.cards.size(), size_t{3});
  CHECK(p.plus.has_value());
  CHECK(p.filter.has_value());
}

ANDROMEDA_TEST(deckRestingSizeAndNeighborsFitAt16By9) {
  struct Mode {
    double w;
    double h;
    double ui;
    bool expectFullRest;
  };
  for (const Mode& mode : std::array<Mode, 5>{{
           {1280.0, 720.0, 1.0, true},
           {1280.0, 720.0, 1.5, false},
           {1920.0, 1080.0, 1.0, true},
           {2560.0, 1440.0, 1.0, true},
           {3840.0, 2160.0, 1.0, true},
       }}) {
    const Input in = deckInput(mode.w, mode.h, 5, mode.ui, 2);
    const DeckPlacement deck = placeDeck(in, 2.0, 1.0);
    CHECK_EQ(deck.cards.size(), size_t{5});
    if (mode.expectFullRest) {
      CHECK(std::abs(deck.restScale - 0.38) < 1e-9);
    } else {
      CHECK(deck.restScale > 0.30 && deck.restScale < 0.38);
    }
    const DeckCard& center = deck.cards[2];
    CHECK(std::abs(center.angle) < 1e-12);
    CHECK(std::abs(center.centerX - 0.5 * mode.w) < 1e-9);
    CHECK(std::abs(center.width - mode.w * deck.restScale) < 1e-6);
    CHECK(std::abs(center.height - mode.h * deck.restScale) < 1e-6);
    CHECK(center.visible);

    const DeckCard& left1 = deck.cards[1];
    const DeckCard& right1 = deck.cards[3];
    CHECK(left1.visible && right1.visible);
    CHECK(left1.angle > 0.5 && right1.angle < -0.5);
    CHECK(left1.bounds.x >= 0.0 && left1.bounds.x + left1.bounds.w < center.bounds.x);
    CHECK(right1.bounds.x > center.bounds.x + center.bounds.w && right1.bounds.x + right1.bounds.w <= mode.w);
    CHECK(std::abs((mode.w - right1.centerX) - left1.centerX) < 1e-6);
    // Outer vertical edge projects taller than the inner edge converging toward screen center.
    const double leftOuterH = left1.corners[3].y - left1.corners[0].y;
    const double leftInnerH = left1.corners[2].y - left1.corners[1].y;
    CHECK(leftOuterH > leftInnerH);

    // Adjacent visual edge gap along the horizontal center matches Tokens::spaceP32 * ui_scale.
    const double expectedGap = 32.0 * mode.ui;
    CHECK(std::abs((center.corners[0].x - left1.corners[1].x) - expectedGap) < 1e-6);
    CHECK(std::abs((right1.corners[0].x - center.corners[1].x) - expectedGap) < 1e-6);
    CHECK(left1.bounds.y >= in.usable.y && center.bounds.y >= in.usable.y);
  }
}

ANDROMEDA_TEST(deckVisibleWindowUnfoldZeroAndPlusSlot) {
  const Input in = deckInput(1920.0, 1080.0, 10);

  const DeckPlacement flat = placeDeck(in, 0.0, 0.0);
  CHECK(flat.cards[0].visible);
  CHECK(std::abs(flat.cards[0].bounds.x) < 1e-9 && std::abs(flat.cards[0].bounds.y) < 1e-9);
  CHECK(std::abs(flat.cards[0].bounds.w - 1920.0) < 1e-6 && std::abs(flat.cards[0].bounds.h - 1080.0) < 1e-6);
  for (size_t i = 1; i < flat.cards.size(); ++i) {
    CHECK(!flat.cards[i].visible);
  }
  CHECK(flat.plus.has_value() && !flat.plus->visible);

  const DeckPlacement mid = placeDeck(in, 4.0, 1.0);
  for (size_t i = 0; i < mid.cards.size(); ++i) {
    CHECK_EQ(mid.cards[i].visible, i >= 2 && i <= 6);
  }
  CHECK(mid.plus.has_value() && !mid.plus->visible);

  const DeckPlacement end = placeDeck(in, 8.0, 1.0);
  CHECK(end.plus.has_value() && end.plus->visible);
  CHECK(end.plus->bounds.x >= end.cards[9].bounds.x + end.cards[9].bounds.w);
  CHECK(std::abs((end.plus->corners[0].x - end.cards[9].corners[1].x) - 32.0) < 1e-6);
}

ANDROMEDA_TEST(deckContinuousAcrossFractionalGlideAndRowJump) {
  Input in = deckInput(1920.0, 1080.0, 5);

  const DeckPlacement before = placeDeck(in, 0.9999, 1.0);
  const DeckPlacement exact = placeDeck(in, 1.0, 1.0);
  const DeckPlacement after = placeDeck(in, 1.0001, 1.0);
  for (size_t i = 0; i < 5; ++i) {
    CHECK(std::abs(before.cards[i].centerX - exact.cards[i].centerX) < 1.0);
    CHECK(std::abs(after.cards[i].centerX - exact.cards[i].centerX) < 1.0);
  }
  for (double row = 0.0; row <= 4.0; row += 0.125) {
    const DeckPlacement d = placeDeck(in, row, 1.0);
    for (size_t i = 0; i + 1 < d.cards.size(); ++i) {
      CHECK(std::abs((d.cards[i + 1].corners[0].x - d.cards[i].corners[1].x) - 32.0) < 1e-6);
    }
    CHECK(d.plus.has_value() && std::abs((d.plus->corners[0].x - d.cards.back().corners[1].x) - 32.0) < 1e-6);
  }

  // A move that passes no row outside the cards in view at either end is the plain glide.
  in.jump = RowJump{.from = 0.0, .to = 4.0};
  for (double row = 0.0; row <= 4.0; row += 0.25) {
    Input plain = in;
    plain.jump.reset();
    const DeckPlacement jumping = placeDeck(in, row, 1.0);
    const DeckPlacement gliding = placeDeck(plain, row, 1.0);
    for (size_t i = 0; i < 5; ++i) {
      CHECK(std::abs(jumping.cards[i].centerX - gliding.cards[i].centerX) < 1e-9);
      CHECK_EQ(jumping.cards[i].visible, gliding.cards[i].visible);
    }
  }
  CHECK_EQ(shownRow(in.jump, 1.0, Style::Deck), 1.0);
  CHECK_EQ(shownRow(in.jump, 1.0, Style::Spaces), 0.0);
}

// A multi-row move keeps every card in view where it is and slides it off with the glide; the cards in view at the end
// slide in from beyond the far edge; only the rows outside both bands collapse. Nothing pops: a card appears or
// disappears only where its distance fades it, and no two cards share a pose.
ANDROMEDA_TEST(deckRowJumpSlidesCardsOffAndInFromBeyondTheEdge) {
  for (const double width : {1280.0, 1920.0}) {
    for (const auto& [from, to] :
         {std::pair{0.0, 10.0}, std::pair{11.0, 1.0}, std::pair{2.4, 9.0}, std::pair{0.0, 6.0}}) {
      Input in = deckInput(width, width * 9.0 / 16.0, 12);
      in.jump = RowJump{.from = from, .to = to};
      Input plain = in;
      plain.jump.reset();

      const auto sameAsPlain = [&](double row, const DeckPlacement& jumping, const DeckPlacement& gliding) {
        for (size_t i = 0; i < jumping.cards.size(); ++i) {
          CHECK_EQ(jumping.cards[i].visible, gliding.cards[i].visible);
          if (gliding.cards[i].visible) {
            CHECK(std::abs(jumping.cards[i].centerX - gliding.cards[i].centerX) < 1e-6);
            CHECK(std::abs(jumping.cards[i].opacity - gliding.cards[i].opacity) < 1e-9);
          }
        }
        (void)row;
      };
      sameAsPlain(from, placeDeck(in, from, 1.0), placeDeck(plain, from, 1.0));
      sameAsPlain(to, placeDeck(in, to, 1.0), placeDeck(plain, to, 1.0));

      constexpr int kSteps = 400;
      DeckPlacement prev = placeDeck(in, from, 1.0);
      for (int step = 1; step <= kSteps; ++step) {
        const double row = from + (to - from) * step / kSteps;
        const DeckPlacement cur = placeDeck(in, row, 1.0);
        std::vector<double> poses;
        for (size_t i = 0; i < cur.cards.size(); ++i) {
          const DeckCard& a = prev.cards[i];
          const DeckCard& b = cur.cards[i];
          if (a.visible && b.visible) {
            CHECK(std::abs(a.centerX - b.centerX) < 0.03 * width);
            CHECK(std::abs(a.opacity - b.opacity) < 0.1);
          } else if (a.visible != b.visible) {
            const DeckCard& edge = a.visible ? a : b;
            const bool atScreenEdge = edge.bounds.x + edge.bounds.w < 0.03 * width || edge.bounds.x > 0.97 * width;
            CHECK(atScreenEdge || (std::abs(edge.distance) >= 2.0 && edge.opacity < 0.5));
          }
          if (b.visible) {
            poses.push_back(b.centerX);
          }
        }
        std::ranges::sort(poses);
        for (size_t i = 1; i < poses.size(); ++i) {
          CHECK(poses[i] - poses[i - 1] > 1.0);
        }
        prev = cur;
      }
    }
  }
}

ANDROMEDA_TEST(deckHomographyAndInverseRoundTrip) {
  const Input in = deckInput(1920.0, 1080.0, 5, 1.0, 2);
  const DeckPlacement deck = placeDeck(in, 2.0, 1.0);
  for (const DeckCard& card : deck.cards) {
    for (const double u : {0.0, 0.25, 0.5, 0.75, 1.0, -0.1, 1.1}) {
      for (const double v : {0.0, 0.3, 0.5, 0.8, 1.0}) {
        const auto pt = projectDeckPoint(card, u, v);
        CHECK(pt.has_value());
        const auto back = unprojectDeckPoint(card, pt->x, pt->y);
        CHECK(back.has_value());
        CHECK(std::abs(back->x - u) < 1e-9);
        CHECK(std::abs(back->y - v) < 1e-9);
      }
    }
  }
  // Behind the vanishing horizon of the left card (H[6]*u + H[8] = 0 -> x to the far right).
  const DeckCard& tiltedLeft = deck.cards[0];
  CHECK(!unprojectDeckPoint(tiltedLeft, tiltedLeft.centerX + 50000.0, tiltedLeft.centerY).has_value());
}

ANDROMEDA_TEST(deckPickHitsTheQuadAndNothingBesideIt) {
  const double w = 1920.0;
  const double h = 1080.0;
  const Input in = deckInput(w, h, 5, 1.0, 2);
  const DeckPlacement deck = placeDeck(in, 2.0, 1.0);
  for (const DeckCard& card : deck.cards) {
    const auto centre = projectDeckPoint(card, 0.5, 0.5);
    CHECK(centre.has_value());
    const auto hit = pickDeckCard(card, w, h, 0.0, centre->x, centre->y);
    CHECK(hit.has_value());
    CHECK(std::abs(hit->x - 0.5 * w) < 1e-6 && std::abs(hit->y - 0.5 * h) < 1e-6);
    const auto inner = projectDeckPoint(card, 0.02, 0.02);
    CHECK(inner.has_value());
    CHECK(pickDeckCard(card, w, h, 0.0, inner->x, inner->y).has_value());
    CHECK(!pickDeckCard(card, w, h, 0.0, card.bounds.x - 5.0, card.bounds.y - 5.0).has_value());
  }
  // A tilted card's bounding box has two corners that no part of the card reaches.
  for (const DeckCard* tilted : {&deck.cards[1], &deck.cards[3]}) {
    int missed = 0;
    for (const double x : {tilted->bounds.x + 1.0, tilted->bounds.x + tilted->bounds.w - 1.0}) {
      for (const double y : {tilted->bounds.y + 1.0, tilted->bounds.y + tilted->bounds.h - 1.0}) {
        missed += pickDeckCard(*tilted, w, h, 0.0, x, y).has_value() ? 0 : 1;
      }
    }
    CHECK_EQ(missed, 2);
  }
  // A corner point inside the quad but outside the rounded corner hits nothing.
  const DeckCard& centre = deck.cards[2];
  const auto corner = projectDeckPoint(centre, 0.001, 0.001);
  CHECK(corner.has_value());
  CHECK(pickDeckCard(centre, w, h, 0.0, corner->x, corner->y).has_value());
  CHECK(!pickDeckCard(centre, w, h, 40.0, corner->x, corner->y).has_value());
  // Behind the horizon of a tilted card.
  const DeckCard& left = deck.cards[0];
  CHECK(!pickDeckCard(left, w, h, 0.0, left.centerX + 50000.0, left.centerY).has_value());
}

ANDROMEDA_TEST(deckCardsOutsideTheBandAreNotInIt) {
  const Input in = deckInput(1920.0, 1080.0, 12, 1.0, 0);
  for (const double row : {0.0, 0.4, 3.0, 5.5, 11.0}) {
    const DeckPlacement deck = placeDeck(in, row, 1.0);
    for (const DeckCard& card : deck.cards) {
      CHECK_EQ(card.inBand, std::abs(card.distance) <= kDeckVisibleCutoff);
      CHECK(!card.visible || card.inBand);
    }
  }
  const DeckPlacement rest = placeDeck(in, 0.0, 1.0);
  CHECK(rest.cards[2].inBand);
  CHECK(!rest.cards[3].inBand);
}

int main() { return RUN_TESTS(); }

ANDROMEDA_TEST(gridShowsEveryDesktopWithoutOverlap) {
  CHECK(styleNamed("grid") == Style::Grid);
  for (const auto& [w, h] : {std::pair{1920.0, 1080.0}, {1920.0, 1200.0}, {1080.0, 1920.0}}) {
    for (const size_t count : {1, 2, 8, 10, 12, 20}) {
      // A bar on top and a dock at the left and the bottom.
      Input in{w, h, {90, 40, w - 90, h - 40 - 80}, {}, 0, std::nullopt, 0.5, false};
      in.workspaces.resize(count);
      const Placement p = place(Style::Grid, in);
      CHECK_EQ(p.cards.size(), count);
      CHECK(p.plus.has_value() && p.filter.has_value());
      std::vector<Rect> tiles;
      for (const Card& card : p.cards) {
        tiles.push_back(card.rect);
      }
      tiles.push_back(*p.plus);
      for (size_t a = 0; a < tiles.size(); ++a) {
        CHECK(tiles[a].w > 1 && std::abs(tiles[a].w / tiles[a].h - in.usable.w / in.usable.h) < 1e-6);
        CHECK(inside(tiles[a], in.usable));
        for (size_t b = a + 1; b < tiles.size(); ++b) {
          CHECK(!overlap(tiles[a], tiles[b]));
        }
        const Rect big = gridEnlarged(in, tiles[a]);
        CHECK(big.w > tiles[a].w && inside(big, in.usable));
        CHECK(std::abs(big.w / big.h - in.usable.w / in.usable.h) < 1e-6);
      }
    }
  }
}

ANDROMEDA_TEST(gridPutsOneDesktopBesideThePlus) {
  Input in{2560, 1440, {0, 40, 2560, 1400}, {}, 0, std::nullopt, 0.5, false};
  in.workspaces.resize(1);
  const Placement p = place(Style::Grid, in);
  CHECK(p.plus->y == p.cards[0].rect.y && p.plus->x > p.cards[0].rect.x);
}

// A window as large as the work area covers its whole tile: no wallpaper shows where the bar is.
ANDROMEDA_TEST(gridTileIsFilledByAWorkAreaWindow) {
  Input in = sample(Arrangement::Tiled, 2);
  in.workspaces[0].members.resize(1);
  in.workspaces[0].members[0].desk = in.usable;
  const Placement p = place(Style::Grid, in);
  const WindowPlace* w = findWindow(p, in.workspaces[0].members[0].id);
  CHECK(w != nullptr && !w->clip.has_value());
  const Rect& tile = p.cards[0].rect;
  CHECK(std::abs(w->rect.x - tile.x) < 1e-6 && std::abs(w->rect.y - tile.y) < 1e-6);
  CHECK(std::abs(w->rect.w - tile.w) < 1e-6 && std::abs(w->rect.h - tile.h) < 1e-6);
}

// The chosen desktop moves only its ring: no tile and no window follows the row.
ANDROMEDA_TEST(gridStaysPutWhileTheRowMoves) {
  const Input in = sample(Arrangement::Scrolling, 5);
  const Placement at0 = placeAt(Style::Grid, in, 0.0);
  const Placement mid = placeAt(Style::Grid, in, 2.5);
  for (size_t i = 0; i < at0.cards.size(); ++i) {
    CHECK(at0.cards[i].rect == mid.cards[i].rect);
  }
  CHECK_EQ(at0.windows.size(), mid.windows.size());
  for (const WindowPlace& w : at0.windows) {
    CHECK(findWindow(mid, w.id) != nullptr && findWindow(mid, w.id)->rect == w.rect);
    CHECK(w.opacity == 0.0 || overlap(w.rect, at0.cards[w.workspace].rect));
  }
}

ANDROMEDA_TEST(gridArrowsWalkTheRowsAndStopAtTheEnds) {
  // Five desktops and the + make two rows of three.
  const Placement p = place(Style::Grid, sample(Arrangement::Scrolling, 5));
  CHECK(p.cards[0].rect.y == p.cards[2].rect.y && p.cards[3].rect.y > p.cards[2].rect.y);
  CHECK(gridStep(p, 2, 1, 0) == size_t{3});
  CHECK(gridStep(p, 3, -1, 0) == size_t{2});
  CHECK(gridStep(p, 1, 0, 1) == size_t{4});
  CHECK(gridStep(p, 4, 0, -1) == size_t{1});
  // Under the third desktop sits the +, so Down goes to the nearest desktop of that row.
  CHECK(gridStep(p, 2, 0, 1) == size_t{4});
  CHECK(!gridStep(p, 0, -1, 0) && !gridStep(p, 4, 1, 0) && !gridStep(p, 0, 0, -1) && !gridStep(p, 4, 0, 1));
}
