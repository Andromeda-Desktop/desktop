#include "platform/popup_place.h"
#include "tests/test_main.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/popup_chrome.h"

#include <cstdio>
#include <cstdlib>
#include <random>

namespace {
  int g_failures = 0;

  void check(bool ok, const char* what, const PopupSurfaceConfig& c, const PopupBox& box) {
    if (!ok) {
      ++g_failures;
      std::fprintf(stderr, "FAIL %s: anchor=%u gravity=%u adjust=%u rect=%d,%d %dx%d size=%ux%u -> %d,%d\n", what,
                   static_cast<unsigned>(c.anchor), static_cast<unsigned>(c.gravity), c.constraintAdjustment, c.anchorX,
                   c.anchorY, c.anchorWidth, c.anchorHeight, c.width, c.height, box.x, box.y);
    }
  }

  bool inside(const PopupBox& box, const PopupBox& bounds) {
    return box.x >= bounds.x && box.y >= bounds.y && box.x + box.width <= bounds.x + bounds.width
        && box.y + box.height <= bounds.y + bounds.height;
  }
} // namespace

// Random anchors, gravities, sizes and offsets on a 1920x1080 output with the parent anywhere on it.
TEST_MAIN(popup_place) {
  std::mt19937 rng(7);
  const PopupBox bounds{.x = 0, .y = 25, .width = 1920, .height = 1055};
  auto pick = [&rng](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
  for (int i = 0; i < 20000; ++i) {
    PopupSurfaceConfig c;
    c.anchor = static_cast<PopupAnchor>(pick(0, 8));
    c.gravity = static_cast<PopupGravity>(pick(0, 8));
    c.anchorX = pick(-50, 900);
    c.anchorY = pick(-50, 700);
    c.anchorWidth = pick(1, 300);
    c.anchorHeight = pick(1, 60);
    c.width = static_cast<std::uint32_t>(pick(1, 1900));
    c.height = static_cast<std::uint32_t>(pick(1, 1000));
    c.offsetX = pick(-20, 20);
    c.offsetY = pick(-20, 20);
    c.constraintAdjustment = static_cast<std::uint32_t>(pick(0, 15));
    const int parentX = pick(-200, 1800);
    const int parentY = pick(0, 1000);
    const PopupBox box = placePopup(c, parentX, parentY, bounds);

    check(box.width == static_cast<int>(c.width) && box.height == static_cast<int>(c.height), "keeps size", c, box);
    const std::uint32_t slide = PopupConstraint::SlideX | PopupConstraint::SlideY;
    if ((c.constraintAdjustment & slide) == slide) {
      check(inside(box, bounds), "slide keeps the popup on the output", c, box);
    }
  }
  // A menu below its anchor (anchor and gravity Bottom) with only FlipY allowed.
  for (int i = 0; i < 20000; ++i) {
    PopupSurfaceConfig c;
    c.anchor = PopupAnchor::Bottom;
    c.gravity = PopupGravity::Bottom;
    c.constraintAdjustment = PopupConstraint::FlipY;
    c.anchorY = pick(0, 1000);
    c.anchorHeight = pick(1, 60);
    c.height = static_cast<std::uint32_t>(pick(1, 900));
    c.width = 100;
    const PopupBox box = placePopup(c, 0, 0, bounds);
    const int anchorTop = c.anchorY;
    const int anchorBottom = anchorTop + c.anchorHeight;
    const bool below = anchorBottom + box.height <= bounds.y + bounds.height;
    const bool above = anchorTop - box.height >= bounds.y;
    if (!below && above) {
      check(box.y + box.height == anchorTop, "flip puts a menu that does not fit below above its anchor", c, box);
    } else {
      check(box.y == anchorBottom, "a menu stays below its anchor unless flipping makes it fit", c, box);
    }
  }
  const auto shadowed = [&pick] {
    popup_chrome::Geometry chrome{.contentWidth = 160.0F, .contentHeight = 60.0F};
    chrome.bleed = {.left = pick(0, 24), .right = pick(0, 24), .up = pick(0, 24), .down = pick(0, 24)};
    chrome.surfaceWidth = 160U + static_cast<std::uint32_t>(chrome.bleed.left + chrome.bleed.right);
    chrome.surfaceHeight = 60U + static_cast<std::uint32_t>(chrome.bleed.up + chrome.bleed.down);
    return chrome;
  };
  // A card with its shadow, right-aligned under a control of any size: it keeps its gap below and above.
  for (int i = 0; i < 20000; ++i) {
    const popup_chrome::Geometry chrome = shadowed();
    const int gap = pick(0, 8);
    const PopupSurfaceConfig control{
        .anchorX = pick(300, 1600), .anchorY = pick(200, 1000), .anchorWidth = pick(1, 200), .anchorHeight = pick(1, 60),
        .anchor = PopupAnchor::BottomRight, .gravity = PopupGravity::BottomLeft,
        .constraintAdjustment = PopupConstraint::FlipY, .offsetY = gap,
    };
    PopupSurfaceConfig c = control;
    popup_chrome::applyToConfig(c, chrome);
    check(c.offsetX == 0 && c.offsetY == 0, "a flip has no offset to carry to the wrong side", c, {});
    const PopupBox box = placePopup(c, 0, 0, bounds);
    const int top = box.y + chrome.bleed.up;
    const int below = control.anchorY + control.anchorHeight + gap;
    check(box.x + chrome.bleed.left + 160 == control.anchorX + control.anchorWidth, "right edges line up", c, box);
    check(top == below || std::abs(top + 60 - (control.anchorY - gap)) <= 1, "the gap holds above and below", c, box);
  }
  // A right-click menu with its shadow: a corner of the card stays at the pointer on every side of the screen.
  for (int i = 0; i < 20000; ++i) {
    const popup_chrome::Geometry chrome = shadowed();
    const auto place = ContextMenuPopup::pointerPlacement();
    const int x = pick(200, 1880);
    const int y = pick(200, 1040);
    const auto at = ContextMenuPopup::pointerAnchor(x, y);
    PopupSurfaceConfig c{
        .anchorX = at.x, .anchorY = at.y, .anchorWidth = at.width, .anchorHeight = at.height,
        .anchor = place.anchor, .gravity = place.gravity,
        .constraintAdjustment = PopupConstraint::FlipX | PopupConstraint::FlipY,
        .offsetX = place.offsetX, .offsetY = place.offsetY,
    };
    popup_chrome::applyToConfig(c, chrome);
    const PopupBox box = placePopup(c, 0, 0, bounds);
    const int left = box.x + chrome.bleed.left;
    const int top = box.y + chrome.bleed.up;
    check(left == x || std::abs(left + 160 - x) <= 1, "the card's side is at the pointer", c, box);
    check(top == y || std::abs(top + 60 - y) <= 1, "the card's top or bottom is at the pointer", c, box);
  }
  // A submenu card with its shadow beside a row: the card keeps its gap from the row on either side.
  for (int i = 0; i < 20000; ++i) {
    const popup_chrome::Geometry chrome = shadowed();
    const int gap = pick(0, 8);
    const popup_chrome::Attachment attachment{
        .horizontal = popup_chrome::HorizontalAttachment::Left, .vertical = popup_chrome::VerticalAttachment::Top
    };
    const PopupSurfaceConfig row{
        .anchorX = pick(300, 1700), .anchorY = 400, .anchorWidth = 200, .anchorHeight = 28,
        .anchor = PopupAnchor::TopRight, .gravity = PopupGravity::BottomRight,
        .constraintAdjustment = PopupConstraint::FlipX, .offsetX = gap,
    };
    PopupSurfaceConfig c = row;
    popup_chrome::applyToConfig(c, chrome);
    const PopupBox box = placePopup(c, 0, 0, bounds);
    const int cardLeft = box.x + chrome.bleed.left;
    const bool right = popup_chrome::drawnAttachment(row, chrome, attachment, box.x, box.y).horizontal
        == popup_chrome::HorizontalAttachment::Left;
    check(right == (cardLeft >= row.anchorX + row.anchorWidth), "the card grows from the row's side", c, box);
    check(
        right ? cardLeft == row.anchorX + row.anchorWidth + gap : cardLeft + 160 == row.anchorX - gap,
        "a flipped submenu keeps its gap from the row", c, box
    );
    check(box.y + chrome.bleed.up == row.anchorY, "the card stays level with its row", c, box);
  }
  const auto p = ContextMenuPopup::pointerPlacement();
  const auto at = ContextMenuPopup::pointerAnchor(950, 500);
  PopupSurfaceConfig pointer{
      .anchorX = at.x, .anchorY = at.y, .anchorWidth = at.width, .anchorHeight = at.height,
      .width = 160, .height = 80, .anchor = p.anchor, .gravity = p.gravity,
      .constraintAdjustment = PopupConstraint::FlipX | PopupConstraint::FlipY | PopupConstraint::SlideX | PopupConstraint::SlideY,
      .offsetX = p.offsetX, .offsetY = p.offsetY,
  };
  auto box = placePopup(pointer, 0, 0, bounds);
  check(box.x == 950 && box.y == 500, "top-left at pointer", pointer, box);
  pointer.anchorX = ContextMenuPopup::pointerAnchor(1900, 500).x;
  box = placePopup(pointer, 0, 0, bounds);
  check(box.x + box.width <= 1900 && box.y == 500, "flip at right edge", pointer, box);
  pointer.anchorY = ContextMenuPopup::pointerAnchor(1900, 1060).y;
  box = placePopup(pointer, 0, 0, bounds);
  check(box.x + box.width <= 1900 && box.y + box.height <= 1060, "flip at bottom edge", pointer, box);
  return g_failures == 0 ? 0 : 1;
}
