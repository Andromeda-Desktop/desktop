#include "overview/style.h"
#include "design_tokens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace andromeda::ov {

  namespace {

    constexpr std::array<std::string_view, 5> kStyleNames = {"spaces", "taskview", "strip", "deck", "grid"};

    // Spaces + Task View (overview handoff): one row of workspace pieces, their height a share of the output's,
    // sized down when they would not fit between the frame margins.
    constexpr double kThumbGap = 16;
    constexpr double kSpacesThumbShare = 0.11;
    constexpr double kTaskViewThumbShare = 0.12;
    constexpr double kThumbMinHeight = 56;
    constexpr double kThumbMaxHeight = 128;
    constexpr double kPlusShare = 0.5;   // the + piece is half a piece wide
    constexpr double kFrameMargin = 40;  // the current workspace's frame to the output's side edges
    constexpr double kThumbTop = 52;     // Spaces: piece row from the top edge, below the center island
    constexpr double kSpacesFrameGap = 76; // Spaces: piece row to the frame (names, then the filter field)
    constexpr double kSpacesFilterGap = 28; // Spaces: piece row to the filter field (the names sit between)
    constexpr double kSpacesBottom = 32; // Spaces: frame to the bottom edge
    constexpr double kThumbBottom = 28;  // Task View: piece row above the bottom edge
    constexpr double kTaskViewTop = 104; // Task View: frame top when the filter field sits at kTopFilterY
    constexpr double kMainBottom = 48;   // Task View: frame to the piece row (names sit above the pieces)
    constexpr double kTopFilterY = 52;   // Task View and Strip: filter field top, at least
    constexpr double kBarFilterGap = 20; // Task View and Strip: work-area top (the bar) to the filter field
    constexpr double kBarThumbGap = 8;   // Spaces: work-area top (the bar) to the piece row (prototype: 44 -> 52)

    // Task View and Strip: the field sits under the bar however tall ui_scale makes it.
    double topFilterY(const Input& in) { return std::max(kTopFilterY * in.ui, in.usable.y + kBarFilterGap * in.ui); }
    constexpr double kExposeInsetX = 24; // Spaces: exposé inside the frame
    constexpr double kExposeInsetTop = 20;
    constexpr double kExposeInsetBottom = 12;
    constexpr double kMinimizedOpacity = 0.55;

    constexpr double kStripGap = 64;      // between Strip rows: room for the next row's name above it
    constexpr double kStripShift = 14;    // Strip: the current row sits this far below the centre, under the filter
    constexpr double kStripInset = 8;     // Strip: a window keeps this far inside its row's right and bottom edges
    constexpr double kPeekOpacity = 0.6;     // Strip: a neighbouring workspace row one step away (mockup B)
    constexpr double kStripPlusShare = 0.45; // the Strip's New row is this share of a row's extent along the axis
    constexpr double kDimmed = 0.5;
    constexpr double kHiddenFade = 2; // a window the placement hides is gone halfway into the open

    constexpr double kGridMargin = 36;      // Grid: tiles to the work area's side edges
    constexpr double kGridGap = 18;         // Grid: between tiles, and between a row's names and the next row
    constexpr double kGridName = 36;        // Grid: room under each tile for its name
    constexpr double kGridBottom = 48;      // Grid: last row to the work area's bottom
    constexpr double kGridMaxShare = 0.36;  // Grid: a tile is at most this share of the output's width
    constexpr double kGridBigShare = 0.56;  // Grid: the enlarged tile's share of the output's width
    constexpr double kGridBigMargin = 24;   // Grid: the enlarged tile to the work area's edges
    constexpr double kGridBigBottom = 52;   // Grid: the same at the bottom, where its name sits

    constexpr double kDeckRestScale = 0.38;
    constexpr double kDeckMinScale = 0.05;
    constexpr double kDeckMaxYaw = 0.72;
    constexpr double kDeckYawSteepness = 1.8;
    constexpr double kDeckShrinkFactor = 0.13;
    constexpr double kDeckDepthFactor = 0.29;
    constexpr double kDeckFadeStart = 2.0;
    constexpr double kDeckHorizonEps = 1e-6;

    double deckTheta(double d, double unfoldClamped) {
      return -kDeckMaxYaw * std::tanh(d * kDeckYawSteepness) * unfoldClamped;
    }

    double deckCardScale(double d, double currentScale, double unfoldClamped) {
      return currentScale / (1.0 + kDeckShrinkFactor * std::abs(d) * unfoldClamped);
    }

    double deckEdgeExtentX(double d, double nx, double outputWidth, double currentScale, double widthMult,
                           double unfoldClamped) {
      const double theta = deckTheta(d, unfoldClamped);
      const double sc = deckCardScale(d, currentScale, unfoldClamped);
      const double half = 0.5 * outputWidth * sc * widthMult;
      const double z = 1.0 + kDeckDepthFactor * nx * std::sin(theta);
      return half * std::cos(theta) / z;
    }

    std::optional<std::array<double, 9>> invert3x3(const std::array<double, 9>& m) {
      const double c00 = m[4] * m[8] - m[5] * m[7];
      const double c01 = m[5] * m[6] - m[3] * m[8];
      const double c02 = m[3] * m[7] - m[4] * m[6];
      const double det = m[0] * c00 + m[1] * c01 + m[2] * c02;
      if (std::abs(det) <= 1e-12) {
        return std::nullopt;
      }
      const double invDet = 1.0 / det;
      return std::array<double, 9>{
          c00 * invDet,
          (m[2] * m[7] - m[1] * m[8]) * invDet,
          (m[1] * m[5] - m[2] * m[4]) * invDet,
          c01 * invDet,
          (m[0] * m[8] - m[2] * m[6]) * invDet,
          (m[2] * m[3] - m[0] * m[5]) * invDet,
          c02 * invDet,
          (m[1] * m[6] - m[0] * m[7]) * invDet,
          (m[0] * m[4] - m[1] * m[3]) * invDet,
      };
    }

    std::optional<Point> applyHomography(const std::array<double, 9>& m, double a, double b) {
      const double w = m[6] * a + m[7] * b + m[8];
      if (!(w > kDeckHorizonEps)) {
        return std::nullopt;
      }
      return Point{(m[0] * a + m[1] * b + m[2]) / w, (m[3] * a + m[4] * b + m[5]) / w};
    }


    WindowPlace win(uint32_t id, size_t workspace, const Rect& rect, double opacity, bool dimmed = false) {
      WindowPlace w;
      w.id = id;
      w.workspace = workspace;
      w.rect = rect;
      w.opacity = opacity;
      w.dimmed = dimmed;
      return w;
    }

    Fit thumbFit(const Rect& card, double outputWidth) { return {card.w / outputWidth, card.x, card.y}; }

    // The part of `desk` outside the output, so a window shrunk into a workspace miniature stays inside it.
    std::optional<Insets> outputClip(const Rect& r, const Input& in) {
      const Insets cut{
          std::max(0.0, -r.y), std::max(0.0, r.x + r.w - in.width), std::max(0.0, r.y + r.h - in.height),
          std::max(0.0, -r.x)
      };
      return cut == Insets{} ? std::nullopt : std::optional<Insets>{cut};
    }

    // What of a window at `r` lies outside `area`.
    std::optional<Insets> areaClip(const Rect& r, const Rect& area) {
      const Insets cut{
          std::max(0.0, area.y - r.y), std::max(0.0, r.x + r.w - area.x - area.w),
          std::max(0.0, r.y + r.h - area.y - area.h), std::max(0.0, area.x - r.x)
      };
      return cut == Insets{} ? std::nullopt : std::optional<Insets>{cut};
    }

    // A member wholly off the output has nothing left after outputClip, so it is not drawn.
    double memberOpacity(const Member& m, const Input& in) {
      const bool onOutput =
          m.desk.x < in.width && m.desk.x + m.desk.w > 0 && m.desk.y < in.height && m.desk.y + m.desk.h > 0;
      return m.minimized || !onOutput ? 0.0 : 1.0;
    }

    // Members of each workspace shrink into its thumb, cut to the output, so the thumb is a live miniature.
    void placeIntoCards(Placement& out, const Input& in) {
      for (const Card& card : out.cards) {
        const bool copy = card.workspace == in.current && card.kind == CardKind::Thumb;
        const Fit fit = thumbFit(card.rect, in.width);
        for (const Member& m : in.workspaces[card.workspace].members) {
          WindowPlace w = win(m.id, card.workspace, mapRect(m.desk, fit), memberOpacity(m, in));
          w.clip = outputClip(m.desk, in);
          (copy ? out.currentThumb : out.windows).push_back(w);
        }
      }
    }

    Placement placeBar(const Input& in, bool top) {
      Placement out;
      const size_t n = in.workspaces.size();
      const double ar = in.width / std::max(in.height, 1.0);
      double th = std::clamp(in.height * (top ? kSpacesThumbShare : kTaskViewThumbShare), kThumbMinHeight, kThumbMaxHeight);
      double tw = th * ar;
      const double avail = in.width - 2 * kFrameMargin;
      const auto need = [&] { return static_cast<double>(n) * tw + tw * kPlusShare + static_cast<double>(n) * kThumbGap; };
      if (need() > avail) {
        tw = std::max(1.0, (avail - static_cast<double>(n) * kThumbGap) / (static_cast<double>(n) + kPlusShare));
        th = tw / ar;
      }
      const double y = top ? std::max(kThumbTop * in.ui, in.usable.y + kBarThumbGap * in.ui) : in.usable.y + in.usable.h - kThumbBottom * in.ui - th;
      double x = (in.width - need()) / 2;
      for (size_t i = 0; i < n; ++i) {
        out.cards.push_back({i, {x, y, tw, th}, CardKind::Thumb});
        x += tw + kThumbGap;
      }
      out.plus = Rect{x, y, tw * kPlusShare, th};

      const double frameTop = top ? y + th + kSpacesFrameGap * in.ui : topFilterY(in) + (kTaskViewTop - kTopFilterY) * in.ui;
      const double frameBottom = top ? in.height - kSpacesBottom : y - kMainBottom * in.ui;
      const Fit frameFit = fitIn(
          {0, 0, in.width, in.height},
          {kFrameMargin, frameTop, in.width - 2 * kFrameMargin, std::max(1.0, frameBottom - frameTop)}
      );
      const Rect main = mapRect({0, 0, in.width, in.height}, frameFit);
      out.main = main;
      out.mainFit = frameFit;
      const double filterY = top ? y + th + kSpacesFilterGap * in.ui : topFilterY(in);
      out.filter = Point{(in.width - kFilterWidth * in.ui) / 2, filterY};

      if (in.current < n) {
        const Workspace& ws = in.workspaces[in.current];
        if (!top || ws.arrangement == Arrangement::Free) {
          std::vector<ExposeItem> items;
          items.reserve(ws.members.size());
          for (const Member& m : ws.members) {
            items.push_back({m.id, m.desk});
          }
          const Rect area = top ? Rect{
              main.x + kExposeInsetX, main.y + kExposeInsetTop, main.w - 2 * kExposeInsetX,
              main.h - kExposeInsetTop - kExposeInsetBottom
          } : main;
          const std::vector<ExposeItem> spread = exposeGrid(items, area);
          for (size_t i = 0; i < spread.size(); ++i) {
            out.windows.push_back(
                win(spread[i].id, in.current, spread[i].rect, ws.members[i].minimized ? kMinimizedOpacity : 1.0)
            );
          }
        } else {
          const Rect& u = in.usable;
          Rect content = u;
          // Scrolling frames the whole screen, not the usable area: a fullscreen or edge-maximized window reaches under
          // the bar and the dock.
          if (ws.arrangement == Arrangement::Scrolling) {
            double x0 = 0;
            double x1 = in.width;
            for (const Member& m : ws.members) {
              if (!m.minimized) {
                x0 = std::min(x0, m.desk.x);
                x1 = std::max(x1, m.desk.x + m.desk.w);
              }
            }
            content = {x0 - 8, -8, x1 - x0 + 16, in.height + 16};
          }
          const Fit fit = fitIn(content, main);
          out.mainFit = fit;
          if (ws.arrangement == Arrangement::Scrolling) {
            out.viewport = mapRect({-4, -4, in.width + 8, in.height + 8}, fit);
          }
          const Fit thumb = thumbFit(out.cards[in.current].rect, in.width);
          for (const Member& m : ws.members) {
            if (m.minimized) {
              out.windows.push_back(win(m.id, in.current, mapRect(m.desk, thumb), 0.0));
              continue;
            }
            const bool away = ws.arrangement == Arrangement::Scrolling && offscreen(m.desk, in.width);
            out.windows.push_back(win(m.id, in.current, mapRect(m.desk, fit), 1.0, away));
          }
        }
      }
      placeIntoCards(out, in);
      return out;
    }

    // The last row on the `from` side of a jump; the rows strictly between it and `to` are skipped.
    double jumpNear(const RowJump& jump) {
      return jump.to > jump.from ? std::ceil(jump.from - 1e-6) : std::floor(jump.from + 1e-6);
    }

    bool skipsRows(const std::optional<RowJump>& jump) {
      return jump.has_value() && std::abs(jump->to - jumpNear(*jump)) > 1.0 + 1e-6;
    }

    // `row` is past `from`, away from `to`: a jump retargeted back to its start row draws the plain rows there.
    bool behindJump(const RowJump& jump, double row) { return (jump.to - jump.from) * (row - jump.from) < 0.0; }

    double jumpProgress(const RowJump& jump, double row) {
      return std::clamp((row - jump.from) / (jump.to - jump.from), 0.0, 1.0);
    }

    // The Deck's view of a jump: every card in view at its start keeps its place and slides off with the glide,
    // every card in view at its end slides in from beyond the far edge, and only the rows between those two bands
    // collapse. `near` and `far` are the last row of the first band and the first row of the second.
    struct DeckJump {
      bool collapses = false;
      double dir = 1.0;
      double near = 0.0;
      double far = 0.0;
      double skipped = 0.0;
    };

    DeckJump deckJump(const std::optional<RowJump>& jump) {
      DeckJump out;
      if (!jump.has_value()) {
        return out;
      }
      out.dir = jump->to > jump->from ? 1.0 : -1.0;
      constexpr double kEps = 1e-6;
      out.near = out.dir > 0.0 ? std::floor(jump->from + kDeckVisibleCutoff + kEps)
                               : std::ceil(jump->from - kDeckVisibleCutoff - kEps);
      out.far = out.dir > 0.0 ? std::ceil(jump->to - kDeckVisibleCutoff - kEps)
                              : std::floor(jump->to + kDeckVisibleCutoff + kEps);
      const double rows = out.dir * (out.far - out.near);
      out.collapses = rows > 1.0 + kEps;
      out.skipped = out.collapses ? rows - 1.0 : 0.0;
      return out;
    }

    bool collapsesRows(Style style, const std::optional<RowJump>& jump) {
      return style == Style::Deck ? deckJump(jump).collapses : skipsRows(jump);
    }

    // Row i's distance from the shown row, in rows. A jump closes the gap of the rows it skips, so they never cross
    // the screen: they wait three rows out, where nothing is drawn.
    double rowOffset(const Input& in, double row, double i) {
      if (!skipsRows(in.jump) || behindJump(*in.jump, row)) {
        return i - row;
      }
      const RowJump& jump = *in.jump;
      const double dir = jump.to > jump.from ? 1.0 : -1.0;
      const double near = jumpNear(jump);
      const double gap = std::abs(jump.to - near) - 1.0;
      const double view = jump.from + jumpProgress(jump, row) * (jump.to - dir * gap - jump.from);
      if (dir * (i - near) <= 0.0) {
        return i - view;
      }
      if (dir * (i - jump.to) >= 0.0) {
        return i - dir * gap - view;
      }
      return dir * 3.0;
    }

    // Rows are whole pixels, so a column scrolled by whole rows puts every row on the pixel grid.
    Placement placeStrip(const Input& in) {
      Placement out;
      const size_t n = in.workspaces.size();
      const double s = std::clamp(in.stripScale, 0.05, 1.0);
      const double fw = std::max(1.0, std::round(in.width * s));
      const double fh = std::max(1.0, std::round(in.height * s));
      const double fx = std::round((in.width - fw) / 2);
      const double fy = std::round((in.height - fh) / 2 + kStripShift);
      const double step = (in.horizontal ? fw : fh) + kStripGap;
      const double row = in.stripRow.value_or(static_cast<double>(in.current));
      const auto frameAt = [&](double i) {
        const double offset = rowOffset(in, row, i) * step;
        return in.horizontal ? Rect{fx + offset, fy, fw, fh} : Rect{fx, fy + offset, fw, fh};
      };
      for (size_t i = 0; i < n; ++i) {
        const Rect frame = frameAt(static_cast<double>(i));
        out.cards.push_back({i, frame, CardKind::Frame});
        const Fit fit{s, frame.x, frame.y};
        // Full on the chosen row, kPeekOpacity one row away, 0 two rows away: a row fades in and out as it scrolls.
        const double away = std::abs(rowOffset(in, row, static_cast<double>(i)));
        const double peek = away <= 1.0 ? 1.0 - (1.0 - kPeekOpacity) * away : kPeekOpacity * std::max(0.0, 2.0 - away);
        for (const Member& m : in.workspaces[i].members) {
          const bool away = in.workspaces[i].arrangement == Arrangement::Scrolling && offscreen(m.desk, in.width);
          const Rect r = mapRect(m.desk, fit);
          // A window past the output edge is cut at full size where the frame ends, as the screen edge cuts it; it is
          // never shrunk. Only those sides are cut, so a window on screen keeps its rounded corners.
          const Insets cut{
              m.desk.y < 0 ? std::max(0.0, frame.y - r.y) / s : 0.0,
              m.desk.x + m.desk.w > in.width ? std::max(0.0, r.x + r.w - (frame.x + frame.w - kStripInset)) / s : 0.0,
              m.desk.y + m.desk.h > in.height ? std::max(0.0, r.y + r.h - (frame.y + frame.h - kStripInset)) / s : 0.0,
              m.desk.x < 0 ? std::max(0.0, frame.x - r.x) / s : 0.0
          };
          const bool inside = cut.left + cut.right < m.desk.w && cut.top + cut.bottom < m.desk.h;
          const bool drawn = inside && away < 2.0; // ±1 rows at rest (FRAME.md cost)
          WindowPlace w = win(m.id, i, r, m.minimized || !drawn ? 0.0 : peek, away);
          if (cut != Insets{}) {
            w.clip = cut;
          }
          out.windows.push_back(w);
        }
      }
      Rect plus = frameAt(static_cast<double>(n));
      (in.horizontal ? plus.w : plus.h) *= kStripPlusShare;
      out.plus = plus;
      out.filter = Point{(in.width - kFilterWidth * in.ui) / 2, topFilterY(in)};
      return out;
    }

    double lerp(double a, double b, double t) { return a + (b - a) * t; }

    Placement placeDeckAsPlacement(const Input& in) {
      const double row = in.stripRow.value_or(static_cast<double>(in.current));
      const DeckPlacement deck = placeDeck(in, row, 1.0);
      Placement out;
      out.filter = deck.filter;
      for (const DeckCard& card : deck.cards) {
        out.cards.push_back({card.workspace, card.bounds, CardKind::Frame});
        const double x0 = card.centerX - 0.5 * card.width;
        const double y0 = card.centerY - 0.5 * card.height;
        const Fit fit{card.scale, x0, y0};
        for (const Member& m : in.workspaces[card.workspace].members) {
          WindowPlace w = win(m.id, card.workspace, mapRect(m.desk, fit),
                              card.visible ? memberOpacity(m, in) * card.opacity : 0.0);
          w.clip = outputClip(m.desk, in);
          out.windows.push_back(w);
        }
      }
      if (deck.plus) {
        out.plus = deck.plus->bounds;
      }
      return out;
    }

    // Every workspace and the + in equal tiles, in the column count that makes them widest; a short last row is centred.
    // A tile shows the work area, not the output, so a tiled window fills it.
    Placement placeGrid(const Input& in) {
      Placement out;
      const size_t n = in.workspaces.size();
      const size_t count = n + 1;
      const double gap = kGridGap * in.ui;
      const double name = kGridName * in.ui;
      const double ratio = in.usable.h / in.usable.w;
      const double availW = std::max(1.0, in.usable.w - 2 * kGridMargin * in.ui);
      const double top = topFilterY(in) + (kTaskViewTop - kTopFilterY) * in.ui;
      const double availH = std::max(1.0, in.usable.y + in.usable.h - kGridBottom * in.ui - top);
      size_t columns = 1;
      double w = 0;
      for (size_t c = 1; c <= count; ++c) {
        const auto rows = static_cast<double>((count + c - 1) / c);
        const auto cols = static_cast<double>(c);
        const double fit = std::min({
            (availW - (cols - 1) * gap) / cols, ((availH - (rows - 1) * gap) / rows - name) / ratio,
            in.width * kGridMaxShare
        });
        // Of equal widths the most columns win: tiles at the size limit stand side by side.
        if (fit > 0 && fit >= w - 0.5) {
          w = fit;
          columns = c;
        }
      }
      w = std::max(1.0, w);
      const double h = w * ratio;
      const size_t rows = (count + columns - 1) / columns;
      const double used = static_cast<double>(rows) * (h + name) + static_cast<double>(rows - 1) * gap;
      const double y0 = top + (availH - used) / 2;
      for (size_t i = 0; i < count; ++i) {
        const size_t row = i / columns;
        const auto inRow = static_cast<double>(row + 1 == rows ? count - columns * row : columns);
        const double x0 = in.usable.x + (in.usable.w - inRow * w - (inRow - 1) * gap) / 2;
        const Rect tile{
            x0 + static_cast<double>(i % columns) * (w + gap), y0 + static_cast<double>(row) * (h + name + gap), w, h
        };
        if (i == n) {
          out.plus = tile;
        } else {
          out.cards.push_back({i, tile, CardKind::Frame});
        }
      }
      for (const Card& card : out.cards) {
        const Fit fit = gridFit(in, card.rect);
        for (const Member& m : in.workspaces[card.workspace].members) {
          WindowPlace w = win(m.id, card.workspace, mapRect(m.desk, fit), memberOpacity(m, in));
          w.clip = areaClip(m.desk, in.usable);
          out.windows.push_back(w);
        }
      }
      out.filter = Point{(in.width - kFilterWidth * in.ui) / 2, topFilterY(in)};
      return out;
    }

    Insets lerpInsets(const Insets& a, const Insets& b, double t) {
      return {lerp(a.top, b.top, t), lerp(a.right, b.right, t), lerp(a.bottom, b.bottom, t), lerp(a.left, b.left, t)};
    }

    // Spaces and Task View between two chosen workspaces: every window, card, area and chrome anchor moves from its
    // place in `a` to its place in `b`.
    Placement blend(const Placement& a, const Placement& b, double t) {
      Placement out = t < 0.5 ? a : b;
      out.windows.clear();
      for (const WindowPlace& from : a.windows) {
        const WindowPlace* to = findWindow(b, from.id);
        if (to == nullptr) {
          out.windows.push_back(from);
          continue;
        }
        WindowPlace w = t < 0.5 ? from : *to;
        w.rect = lerpRect(from.rect, to->rect, t);
        w.opacity = lerp(from.opacity, to->opacity, t);
        if (from.clip || to->clip) {
          w.clip = lerpInsets(from.clip.value_or(Insets{}), to->clip.value_or(Insets{}), t);
        }
        out.windows.push_back(w);
      }
      for (size_t i = 0; i < out.cards.size() && i < a.cards.size() && i < b.cards.size(); ++i) {
        out.cards[i].rect = lerpRect(a.cards[i].rect, b.cards[i].rect, t);
      }
      if (a.viewport && b.viewport) {
        out.viewport = lerpRect(*a.viewport, *b.viewport, t);
      }
      if (a.main && b.main) {
        out.main = lerpRect(*a.main, *b.main, t);
      }
      if (a.mainFit && b.mainFit) {
        out.mainFit = Fit{lerp(a.mainFit->s, b.mainFit->s, t), lerp(a.mainFit->ox, b.mainFit->ox, t),
                          lerp(a.mainFit->oy, b.mainFit->oy, t)};
      }
      if (a.plus && b.plus) {
        out.plus = lerpRect(*a.plus, *b.plus, t);
      }
      if (a.filter && b.filter) {
        out.filter = Point{lerp(a.filter->x, b.filter->x, t), lerp(a.filter->y, b.filter->y, t)};
      }
      return out;
    }

  } // namespace

  std::string_view styleName(Style style) { return kStyleNames[static_cast<size_t>(style)]; }

  std::optional<Style> styleNamed(std::string_view name) {
    for (size_t i = 0; i < kStyleNames.size(); ++i) {
      if (kStyleNames[i] == name) {
        return static_cast<Style>(i);
      }
    }
    return std::nullopt;
  }

  Placement place(Style style, const Input& input) {
    if (input.width <= 0 || input.height <= 0) {
      return {};
    }
    switch (style) {
    case Style::Spaces:
      return placeBar(input, true);
    case Style::TaskView:
      return placeBar(input, false);
    case Style::Strip:
      return placeStrip(input);
    case Style::Deck:
      return placeDeckAsPlacement(input);
    case Style::Grid:
      return placeGrid(input);
    }
    return {};
  }

  Fit gridFit(const Input& input, const Rect& tile) {
    const double s = tile.w / input.usable.w;
    return {s, tile.x - input.usable.x * s, tile.y - input.usable.y * s};
  }

  Rect gridEnlarged(const Input& input, const Rect& tile) {
    const double side = kGridBigMargin * input.ui;
    const double bottom = kGridBigBottom * input.ui;
    const Rect& area = input.usable;
    // The tile keeps the work area's aspect, so on a short one the height is the limit.
    const double zoom = std::min({
        kGridBigShare * input.width / tile.w, (area.w - 2 * side) / tile.w,
        (area.h - side - bottom) / tile.h
    });
    const double w = tile.w * zoom;
    const double h = tile.h * zoom;
    return {
        std::max(area.x + side, std::min(tile.x + (tile.w - w) / 2, area.x + area.w - side - w)),
        std::max(area.y + side, std::min(tile.y + (tile.h - h) / 2, area.y + area.h - bottom - h)), w, h
    };
  }

  std::optional<size_t> gridStep(const Placement& placement, size_t from, int dx, int dy) {
    const auto& cards = placement.cards;
    if (from >= cards.size()) {
      return std::nullopt;
    }
    if (dx != 0) {
      const bool ends = dx < 0 ? from == 0 : from + 1 >= cards.size();
      return ends ? std::nullopt : std::optional(dx < 0 ? from - 1 : from + 1);
    }
    const Rect& start = cards[from].rect;
    std::optional<size_t> best;
    double bestRow = 0;
    double bestAside = 0;
    for (size_t i = 0; i < cards.size(); ++i) {
      const Rect& r = cards[i].rect;
      const double row = (r.y - start.y) * dy;
      if (row < start.h / 2) {
        continue;
      }
      const double aside = std::abs((r.x + r.w / 2) - (start.x + start.w / 2));
      if (!best.has_value() || row < bestRow - 0.5 || (row < bestRow + 0.5 && aside < bestAside - 0.5)) {
        best = i;
        bestRow = row;
        bestAside = aside;
      }
    }
    return best;
  }

  std::optional<Point> projectDeckPoint(const DeckCard& card, double u, double v) {
    return applyHomography(card.homography, u, v);
  }

  std::optional<Point> unprojectDeckPoint(const DeckCard& card, double x, double y) {
    return applyHomography(card.inverseHomography, x, y);
  }

  std::optional<std::array<double, 9>> invertHomography(const std::array<double, 9>& homography) {
    return invert3x3(homography);
  }

  std::optional<Point>
  pickDeckCard(const DeckCard& card, double width, double height, double radius, double x, double y) {
    const std::optional<Point> uv = unprojectDeckPoint(card, x, y);
    if (!uv.has_value() || uv->x < 0.0 || uv->x > 1.0 || uv->y < 0.0 || uv->y > 1.0) {
      return std::nullopt;
    }
    const Point local{uv->x * width, uv->y * height};
    const double r = std::clamp(radius, 0.0, 0.5 * std::min(width, height));
    // The distance past the corner arc's centre, on the corner's side, decides a corner point.
    const double dx = std::max(r - local.x, local.x - (width - r));
    const double dy = std::max(r - local.y, local.y - (height - r));
    if (dx > 0.0 && dy > 0.0 && std::hypot(dx, dy) > r) {
      return std::nullopt;
    }
    return local;
  }

  DeckPlacement placeDeck(const Input& input, double row, double unfold) {
    DeckPlacement out;
    if (input.width <= 0 || input.height <= 0) {
      return out;
    }

    const size_t n = input.workspaces.size();
    const double uClamped = std::clamp(unfold, 0.0, 1.0);
    const double gap = Tokens::spaceP32 * input.ui;
    const double margin = Tokens::spaceP16 * input.ui;
    const double extent1 =
        0.5 + deckEdgeExtentX(1.0, -1.0, 1.0, 1.0, 1.0, 1.0) + deckEdgeExtentX(1.0, 1.0, 1.0, 1.0, 1.0, 1.0);
    const double maxScale = (0.5 * input.width - gap - margin) / (extent1 * input.width);
    const double restScale = std::clamp(kDeckRestScale, kDeckMinScale, std::max(kDeckMinScale, maxScale));
    const double curScale = std::max(kDeckMinScale, lerp(1.0, restScale, uClamped));

    const double theta1 = deckTheta(1.0, 1.0);
    const double outerHeight1 =
        input.height * deckCardScale(1.0, restScale, 1.0) / (1.0 - kDeckDepthFactor * std::abs(std::sin(theta1)));
    const double topLimit = std::max(input.usable.y + Tokens::spaceChromeGap * input.ui, Tokens::spaceP16 * input.ui);
    const double restCenterY = std::max(0.5 * input.height, topLimit + 0.5 * outerHeight1);
    const double cy = lerp(0.5 * input.height, restCenterY, uClamped);

    out.restScale = restScale;
    out.gap = gap;
    out.centerY = cy;
    out.filter = Point{(input.width - kFilterWidth * input.ui) / 2.0, topFilterY(input)};
    out.cards.resize(n);

    struct Slot {
      size_t index = 0;
      bool plus = false;
      double effPos = 0;
      double d = 0;
    };
    std::vector<Slot> active;
    active.reserve(n + 1);

    const DeckJump collapse = deckJump(input.jump);
    const bool jumpActive = collapse.collapses && !behindJump(*input.jump, row);
    double focus = row;
    const double dir = collapse.dir;
    if (jumpActive) {
      const RowJump& jump = *input.jump;
      focus = jump.from + jumpProgress(jump, row) * (jump.to - dir * collapse.skipped - jump.from);
    }

    for (size_t k = 0; k <= n; ++k) {
      const bool plus = k == n;
      double effPos = static_cast<double>(k);
      if (jumpActive) {
        const double kd = static_cast<double>(k);
        if (dir * (kd - collapse.near) <= 0.0) {
          effPos = kd;
        } else if (dir * (kd - collapse.far) >= 0.0) {
          effPos = kd - dir * collapse.skipped;
        } else {
          if (!plus) {
            out.cards[k].workspace = k;
            out.cards[k].distance = dir * (kDeckVisibleCutoff + 0.5);
            out.cards[k].opacity = 0.0;
            out.cards[k].visible = false;
          }
          continue;
        }
      }
      active.push_back({k, plus, effPos, effPos - focus});
    }

    std::vector<double> centers(active.size(), 0.5 * input.width);
    if (active.size() > 1) {
      const auto sep = [&](size_t leftIdx) {
        const Slot& left = active[leftIdx];
        const Slot& right = active[leftIdx + 1];
        const double rightExt =
            deckEdgeExtentX(left.d, 1.0, input.width, curScale, left.plus ? kStripPlusShare : 1.0, uClamped);
        const double leftExt =
            deckEdgeExtentX(right.d, -1.0, input.width, curScale, right.plus ? kStripPlusShare : 1.0, uClamped);
        return rightExt + gap + leftExt;
      };
      const double anchor = std::clamp(focus, active.front().effPos, active.back().effPos);
      const size_t i0 =
          std::min(active.size() - 2, static_cast<size_t>(std::floor(anchor - active.front().effPos)));
      const double t = focus - active[i0].effPos;
      const double s0 = sep(i0);
      centers[i0] = 0.5 * input.width - t * s0;
      centers[i0 + 1] = 0.5 * input.width + (1.0 - t) * s0;
      for (size_t j = i0; j-- > 0;) {
        centers[j] = centers[j + 1] - sep(j);
      }
      for (size_t j = i0 + 2; j < active.size(); ++j) {
        centers[j] = centers[j - 1] + sep(j - 1);
      }
    }

    for (size_t m = 0; m < active.size(); ++m) {
      const Slot& slot = active[m];
      DeckCard card;
      card.workspace = slot.index;
      card.plus = slot.plus;
      card.distance = slot.d;
      card.centerX = centers[m];
      card.centerY = cy;
      card.angle = deckTheta(slot.d, uClamped);
      card.scale = deckCardScale(slot.d, curScale, uClamped);
      card.width = input.width * card.scale * (slot.plus ? kStripPlusShare : 1.0);
      card.height = input.height * card.scale;

      const double absD = std::abs(slot.d);
      if (absD > kDeckFadeStart) {
        card.opacity = std::clamp((kDeckVisibleCutoff - absD) / (kDeckVisibleCutoff - kDeckFadeStart), 0.0, 1.0);
      }

      const double halfW = 0.5 * card.width;
      const double halfH = 0.5 * card.height;
      const double cosTheta = std::cos(card.angle);
      const double k = kDeckDepthFactor * std::sin(card.angle);
      const double oneMinusK = 1.0 - k;
      const double twoK = 2.0 * k;
      card.homography = {
          twoK * card.centerX + 2.0 * halfW * cosTheta, 0.0, oneMinusK * card.centerX - halfW * cosTheta,
          twoK * card.centerY, 2.0 * halfH, oneMinusK * card.centerY - halfH,
          twoK, 0.0, oneMinusK,
      };
      if (const auto inv = invert3x3(card.homography)) {
        card.inverseHomography = *inv;
      }

      constexpr std::array<std::pair<double, double>, 4> kUnitCorners{{{0.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {0.0, 1.0}}};
      double minX = card.centerX;
      double minY = card.centerY;
      double maxX = card.centerX;
      double maxY = card.centerY;
      for (size_t c = 0; c < kUnitCorners.size(); ++c) {
        const Point pt = applyHomography(card.homography, kUnitCorners[c].first, kUnitCorners[c].second).value_or(Point{card.centerX, card.centerY});
        card.corners[c] = pt;
        if (c == 0) {
          minX = maxX = pt.x;
          minY = maxY = pt.y;
        } else {
          minX = std::min(minX, pt.x);
          minY = std::min(minY, pt.y);
          maxX = std::max(maxX, pt.x);
          maxY = std::max(maxY, pt.y);
        }
      }
      card.bounds = {minX, minY, maxX - minX, maxY - minY};
      const bool onscreen = card.bounds.x + card.bounds.w > 0.0 && card.bounds.x < input.width;
      card.inBand = absD <= kDeckVisibleCutoff;
      card.visible = card.inBand && onscreen && card.opacity > 0.0;

      if (slot.plus) {
        out.plus = card;
      } else {
        out.cards[slot.index] = card;
      }
    }

    return out;
  }

  const WindowPlace* findWindow(const Placement& placement, uint32_t id) {
    const auto it = std::ranges::find(placement.windows, id, &WindowPlace::id);
    return it == placement.windows.end() ? nullptr : &*it;
  }

  Placement placeAt(Style style, Input input, double row) {
    const size_t n = input.workspaces.size();
    if (n == 0) {
      return place(style, input);
    }
    row = std::clamp(row, 0.0, static_cast<double>(n - 1));
    if (!collapsesRows(style, input.jump) || behindJump(*input.jump, row)) {
      input.jump.reset();
    }
    input.current = static_cast<size_t>(std::lround(shownRow(input.jump, row, style)));
    input.stripRow = row;
    if (style != Style::Spaces && style != Style::TaskView) {
      return place(style, input);
    }
    if (input.jump.has_value()) {
      const RowJump jump = *input.jump;
      input.jump.reset();
      return blend(placeAt(style, input, jump.from), placeAt(style, input, jump.to), jumpProgress(jump, row));
    }
    const double lower = std::floor(row);
    const double t = row - lower;
    input.current = static_cast<size_t>(lower);
    const Placement a = place(style, input);
    if (t < 1e-6 || input.current + 1 >= n) {
      return a;
    }
    input.current += 1;
    return blend(a, place(style, input), t);
  }

  double jumpStart(const RowJump& jump) {
    return jump.to > jump.from ? std::floor(jump.from + 1e-6) : std::ceil(jump.from - 1e-6);
  }

  double shownRow(const std::optional<RowJump>& jump, double row, Style style) {
    if (!collapsesRows(style, jump) || behindJump(*jump, row)) {
      return row;
    }
    return jumpProgress(*jump, row) < 0.5 ? jump->from : jump->to;
  }

  Rect deskRect(const Input& input, const Rect& desk, size_t workspace, double row) {
    const double extent = input.horizontal ? input.width : input.height;
    const double offset = rowOffset(input, row, static_cast<double>(workspace)) * extent;
    return input.horizontal ? Rect{desk.x + offset, desk.y, desk.w, desk.h}
                            : Rect{desk.x, desk.y + offset, desk.w, desk.h};
  }

  Rect edgeRect(const Rect& desk, double width, double height) {
    return {std::clamp(desk.x, -desk.w, width), std::clamp(desk.y, -desk.h, height), desk.w, desk.h};
  }

  Rect cardDeskRect(const Input& input, const Card& card, double row) {
    // A thumb does not travel: it fades in its slot.
    if (card.kind == CardKind::Thumb) {
      return card.rect;
    }
    return deskRect(input, {0, 0, input.width, input.height}, card.workspace, row);
  }

  double thumbClearanceTop(const Placement& placement, double mainTop, const Rect& window) {
    if (placement.cards.empty() || !placement.plus.has_value() || window.y + window.h <= 0.0
        || window.x + window.w <= placement.cards.front().rect.x
        || window.x >= placement.plus->x + placement.plus->w) {
      return mainTop;
    }
    return std::min(mainTop, window.y);
  }

  double thumbReveal(Style style, const Placement& placement, double mainTop, double ui) {
    if (style != Style::Spaces || !placement.filter.has_value() || !placement.main.has_value()) {
      return 1.0;
    }
    // The search slot starts immediately below the thumbnails and their names.
    // Keep the entire strip out of the moving workspace frame, then ease into
    // view over the next 24 logical px. No independent timer can outrun a swipe.
    constexpr double kRevealTravel = 24.0;
    const double settledTop = placement.main->y;
    const double start = std::min(placement.filter->y, settledTop - 1.0);
    const double travel = std::min(std::max(1.0, kRevealTravel * ui), settledTop - start);
    const double t = std::clamp((mainTop - start) / travel, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  }

  double windowOpacity(const WindowPlace& place, bool minimized, double p) {
    p = std::clamp(p, 0.0, 1.0);
    double opacity = 1;
    if (minimized) {
      opacity = place.opacity * p;
    } else if (place.opacity <= 0) {
      opacity = 1 - std::min(1.0, p * kHiddenFade);
    } else {
      opacity = lerp(1, place.opacity, p);
    }
    return place.dimmed ? opacity * lerp(1, kDimmed, p) : opacity;
  }

} // namespace andromeda::ov
