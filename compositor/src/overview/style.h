#pragma once

#include "overview/arrange.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// Where everything sits when the overview is fully open, per style. Pure: the controller lerps each window from its
// desktop rect to the rect here by the open progress. Coordinates are output-local layout pixels.
namespace andromeda::ov {

  // `overview.style`. Spaces = workspace thumbs on top, current workspace below (macOS Mission Control). TaskView =
  // the current workspace's windows spread out, desktops along the bottom (Windows 11). Strip = one zoomed row per
  // workspace stacked vertically (niri). Deck = workspaces fanned along a horizontal perspective carousel. Grid = every
  // workspace on screen at once in rows and columns; the one under the pointer enlarges.
  enum class Style : uint8_t { Spaces, TaskView, Strip, Deck, Grid };

  // How much of the + must show before it takes a press.
  inline constexpr float kPlusHitAlpha = 0.5F;

  [[nodiscard]] std::string_view styleName(Style style);
  [[nodiscard]] std::optional<Style> styleNamed(std::string_view name);

  // How a workspace arranges its windows, as far as placement cares: Free spreads out (exposé), Scrolling shows its
  // whole strip, Tiled (Split, Main + Stack) scales its real boxes.
  enum class Arrangement : uint8_t { Free, Scrolling, Tiled };

  struct Member {
    uint32_t id = 0;
    // The rect the layout gives the window on its own workspace, output-local; a scrolled-away column lies partly or
    // wholly outside the output. A minimized window keeps its last rect here.
    Rect desk;
    bool minimized = false;

    bool operator==(const Member&) const = default;
  };

  struct Workspace {
    Arrangement arrangement = Arrangement::Scrolling;
    std::vector<Member> members;

    bool operator==(const Workspace&) const = default;
  };

  // A row move from `from` to `to`. When it passes more than one row, the rows between are skipped, so it looks
  // like a one-row move.
  struct RowJump {
    double from = 0;
    double to = 0;
    bool operator==(const RowJump&) const = default;
  };

  struct Input {
    double width = 0;
    double height = 0;
    Rect usable; // the work area (output minus bars and docks)
    std::vector<Workspace> workspaces;
    size_t current = 0;
    // Strip only: the row the column is centred on, fractional while it scrolls. Unset = `current`.
    std::optional<double> stripRow;
    // Strip only: each row's share of the output (`overview.zoom`), and whether rows step along x (the output's
    // workspace axis is horizontal) instead of y.
    double stripScale = 0.5;
    bool horizontal = false;
    double ui = 1; // the shell's ui_scale: chrome sizes (the filter field, the gaps around it) scale by it
    // The row move in flight; placeAt skips the rows it passes over.
    std::optional<RowJump> jump = std::nullopt;

    bool operator==(const Input&) const = default;
  };

  struct Insets {
    double top = 0;
    double right = 0;
    double bottom = 0;
    double left = 0;
    bool operator==(const Insets&) const = default;
  };

  struct WindowPlace {
    uint32_t id = 0;
    size_t workspace = 0;
    Rect rect;
    double opacity = 1;
    bool dimmed = false;        // off screen in its strip; drawn at half strength
    std::optional<Insets> clip; // in desk-rect pixels: the part outside the output, cut away
  };

  enum class CardKind : uint8_t { Thumb, Frame };

  struct Card {
    size_t workspace = 0;
    Rect rect;
    CardKind kind = CardKind::Thumb;
  };

  struct Point {
    double x = 0;
    double y = 0;
  };

  struct Placement {
    std::vector<WindowPlace> windows;
    std::vector<Card> cards;
    std::optional<Rect> plus; // the new-workspace target
    std::optional<Rect> main; // the area the current workspace fills (Spaces, Task View)
    // Spaces, Task View: the current workspace's desktop -> the main area. A spread (exposé) workspace has no single
    // map, so it is the whole output fitted into the area.
    std::optional<Fit> mainFit;
    std::optional<Point> filter;  // filter field, top-left corner; kFilterWidth wide
    std::optional<Rect> viewport; // Spaces + Scrolling: the area that is on screen
    // Spaces, Task View: the current workspace's windows in its thumb. They also sit in the main area, so the thumb
    // draws them as second copies.
    std::vector<WindowPlace> currentThumb;
  };

  struct DeckCard {
    size_t workspace = 0;
    bool plus = false;
    double distance = 0;
    double centerX = 0;
    double centerY = 0;
    double width = 0;
    double height = 0;
    double scale = 1;
    double angle = 0;
    double opacity = 1;
    bool visible = false;
    // The card is within the distance the deck draws; a desktop beyond it (or a row a jump collapsed) is not in view.
    bool inBand = false;
    // Row-major 3x3 homography mapping normalized card coords [0, 1]^2 -> output-local layout px, and its inverse.
    std::array<double, 9> homography{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<double, 9> inverseHomography{1, 0, 0, 0, 1, 0, 0, 0, 1};
    // Projected quad corners in clockwise order from top-left: (0,0), (1,0), (1,1), (0,1).
    std::array<Point, 4> corners{};
    Rect bounds;
  };

  struct DeckPlacement {
    std::vector<DeckCard> cards;
    std::optional<DeckCard> plus;
    std::optional<Point> filter;
    double restScale = 0.38;
    double gap = 32;
    double centerY = 0;
  };

  inline constexpr double kFilterWidth = 320;
  // The deck draws a card within this many card steps of the chosen one; a desktop farther off is not in view.
  inline constexpr double kDeckVisibleCutoff = 2.5;

  [[nodiscard]] DeckPlacement placeDeck(const Input& input, double row, double unfold = 1.0);
  [[nodiscard]] std::optional<Point> projectDeckPoint(const DeckCard& card, double u, double v);
  [[nodiscard]] std::optional<Point> unprojectDeckPoint(const DeckCard& card, double x, double y);
  [[nodiscard]] std::optional<std::array<double, 9>> invertHomography(const std::array<double, 9>& homography);
  // The point of the desktop a card shows under (x, y), in desktop pixels of a `width` x `height` desktop: nothing
  // where the point lies behind the card's horizon or outside its quad with corners rounded by `radius` desktop pixels.
  [[nodiscard]] std::optional<Point>
  pickDeckCard(const DeckCard& card, double width, double height, double radius, double x, double y);

  [[nodiscard]] Placement place(Style style, const Input& input);
  // Grid: maps the output onto a tile, which shows the work area.
  [[nodiscard]] Fit gridFit(const Input& input, const Rect& tile);
  // Grid: the rect the workspace in `tile` enlarges to, centred on the tile and kept inside the work area.
  [[nodiscard]] Rect gridEnlarged(const Input& input, const Rect& tile);
  // Grid: the desktop an arrow key goes to from `from`: `dx` the previous or next one, `dy` the nearest one in the row
  // above or below. Nothing past either end.
  [[nodiscard]] std::optional<size_t> gridStep(const Placement& placement, size_t from, int dx, int dy);
  [[nodiscard]] const WindowPlace* findWindow(const Placement& placement, uint32_t id);

  // The placement while the chosen workspace is `row`, fractional while the wheel, a key or a swipe moves it. Strip
  // scrolls its column; Spaces and Task View morph between the two neighbouring workspaces' placements.
  // `input.current` and `input.stripRow` are ignored.
  [[nodiscard]] Placement placeAt(Style style, Input input, double row);
  // The chosen workspace that `row` shows: `row` itself, or one end of a jump that skips rows.
  // `style` decides which jumps collapse rows: every style collapses the rows a multi-row move passes, except the
  // Deck, which collapses only the rows beyond the cards in view at either end.
  [[nodiscard]] double shownRow(const std::optional<RowJump>& jump, double row, Style style = Style::Spaces);
  // The whole row a jump left: `from` itself, or the row behind a fractional `from` (a fling released between rows).
  [[nodiscard]] double jumpStart(const RowJump& jump);

  // Where a window of workspace `workspace` sits on the desktop while the workspaces are scrolled to `row`: its own
  // rect, one output away per workspace along the workspace axis. Open progress 0 starts here.
  // Moves an off-screen window rect to just outside the nearest screen edge, so it enters without streaking.
  [[nodiscard]] Rect edgeRect(const Rect& desk, double width, double height);
  [[nodiscard]] Rect deskRect(const Input& input, const Rect& desk, size_t workspace, double row);
  // Where a workspace card starts at open progress 0: a thumb in its own slot (it fades in there), frames and tiles
  // grow from the full output one workspace step away.
  [[nodiscard]] Rect cardDeskRect(const Input& input, const Card& card, double row);
  // A partly off-screen floating window can lead the main frame's top edge.
  [[nodiscard]] double thumbClearanceTop(const Placement& placement, double mainTop, const Rect& window);
  // Spaces reveals its thumbnail strip when its images and name slots are clear.
  // Other styles keep their existing fade.
  [[nodiscard]] double thumbReveal(Style style, const Placement& placement, double mainTop, double ui);
  [[nodiscard]] constexpr bool thumbInteractive(Style style, double alpha) {
    return style != Style::Spaces || alpha >= 0.5;
  }

  // A window's opacity at open progress `p` in [0, 1]: a minimized window fades in from 0, a window that the
  // placement hides fades out early, an off-screen strip column dims to half.
  [[nodiscard]] double windowOpacity(const WindowPlace& place, bool minimized, double p);

} // namespace andromeda::ov
