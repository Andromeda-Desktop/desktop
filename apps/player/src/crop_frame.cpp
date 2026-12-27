#include "crop_frame.h"

#include "core/input/input_codes.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/flex.h"
#include "ui/controls/focus_ring.h"
#include "ui/controls/label.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

using photo_edit::Grip;
using photo_edit::Recipe;
using video_cut::View;

namespace {
  // As in the photo editor (andromeda-ui/src/ui/files/photo_editor.cpp).
  constexpr float kReach = 16.0F;
  constexpr float kMark = 24.0F;
  constexpr float kMarkLine = 4.0F;
  constexpr float kLeast = 48.0F; // the smallest crop on screen
  const Color kLeftOut{0.0F, 0.0F, 0.0F, 0.68F};
  const Color kWhite{1.0F, 1.0F, 1.0F, 1.0F};
  const Color kLine{1.0F, 1.0F, 1.0F, 0.75F};
  const Color kGrid{1.0F, 1.0F, 1.0F, 0.55F};
  const Color kDark{0.0F, 0.0F, 0.0F, 0.4F};
  const Color kChip{0.08F, 0.08F, 0.1F, 0.72F};
  const Color kNone{0.0F, 0.0F, 0.0F, 0.0F};

  Recipe recipeOf(const View& view) {
    Recipe out;
    out.turns = view.turns;
    out.cx = static_cast<float>(view.left + view.width / 2.0 - 0.5);
    out.cy = static_cast<float>(view.top + view.height / 2.0 - 0.5);
    out.cw = static_cast<float>(view.width);
    out.ch = static_cast<float>(view.height);
    return out;
  }

  View viewOf(const Recipe& recipe) {
    // A side a pixel or two from the edge is at the edge: nobody means so little, and all of the picture is then no crop.
    constexpr double kEdge = 0.002;
    const auto side = [](double middle, double length) {
      double from = middle + 0.5 - length / 2.0;
      double to = from + length;
      from = from < kEdge ? 0.0 : from;
      to = to > 1.0 - kEdge ? 1.0 : to;
      return std::pair{from, to - from};
    };
    const auto [left, width] = side(recipe.cx, recipe.cw);
    const auto [top, height] = side(recipe.cy, recipe.ch);
    return {.turns = recipe.turns, .left = left, .top = top, .width = width, .height = height};
  }
} // namespace

float CropShape::ratio(int width, int height) const {
  if (across == 0) {
    return 0.0F;
  }
  return across < 0 ? static_cast<float>(width) / static_cast<float>(std::max(1, height)) : static_cast<float>(across) / static_cast<float>(down);
}

std::string CropShape::name() const {
  return across == 0      ? i18n::tr("player.cut.shape-any")
      : across < 0        ? i18n::tr("player.cut.shape-video")
      : across == down    ? i18n::tr("player.cut.shape-square")
                          : std::format("{}:{}", across, down);
}

View CropFrame::shaped(int width, int height, const View& view, const CropShape& shape) {
  const photo_edit::Size video{.width = width, .height = height};
  const photo_edit::Size turned = photo_edit::turnedSize(video, view.turns);
  return viewOf(photo_edit::shaped(recipeOf(view), video, shape.ratio(turned.width, turned.height)));
}

View CropFrame::turned(const View& view, bool left) {
  Recipe recipe = recipeOf(view);
  for (int i = left ? 3 : 1; i > 0; --i) {
    recipe = photo_edit::turnedClockwise(recipe);
  }
  return viewOf(recipe);
}

float CropFrame::reach(float scale) { return kReach * scale; }

CropFrame::CropFrame(float scale, Host host) : m_scale(scale), m_host(std::move(host)) {
  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setAccessible({.role = AccessibleRole::Panel, .name = i18n::tr("player.cut.crop")});
  area->setOnPress([this](const InputArea::PointerData& data) {
    if (data.button != BTN_LEFT) {
      return;
    }
    if (!data.pressed) {
      if (std::exchange(m_dragging, false)) {
        m_host.end();
        markLayoutDirty();
      }
      return;
    }
    bool on = false;
    m_grip = gripAt(data.localX, data.localY, on);
    if (!on) {
      return;
    }
    m_dragging = true;
    m_from = m_view;
    m_pressX = data.localX;
    m_pressY = data.localY;
    m_host.begin();
  });
  area->setOnMotion([this](const InputArea::PointerData& data) {
    if (m_dragging) {
      drag(m_from, m_grip, (data.localX - m_pressX) / perPixel(), (data.localY - m_pressY) / perPixel());
      return;
    }
    bool on = false;
    const Grip grip = gripAt(data.localX, data.localY, on);
    m_area->setCursorShape(!on                          ? CursorShape::Default
                           : grip.x == 0 && grip.y == 0 ? CursorShape::Move
                           : grip.y == 0                ? CursorShape::EwResize
                           : grip.x == 0                ? CursorShape::NsResize
                           : grip.x == grip.y           ? CursorShape::NwseResize
                                                        : CursorShape::NeswResize);
  });
  area->setOnCancel([this] {
    if (std::exchange(m_dragging, false)) {
      m_host.end();
      markLayoutDirty();
    }
  });
  const auto ring = [this] {
    m_ring->setVisible(FocusRing::wanted(m_area));
    markPaintDirty();
  };
  area->setOnFocusGain(ring);
  area->setOnFocusLoss(ring);
  area->setOnFocusVisibleChange(ring);
  m_area = static_cast<InputArea*>(addChild(std::move(area)));

  const auto box = [this](const Color& color) {
    auto out = ui::box({});
    out->setFill(color);
    out->setHitTestVisible(false);
    return static_cast<Box*>(addChild(std::move(out)));
  };
  for (Box*& side : m_outside) {
    side = box(kLeftOut);
  }
  m_frame = box(kNone);
  m_frame->setBorder(kLine, std::max(1.0F, std::round(scale)));
  for (Box*& line : m_grid) {
    line = box(kGrid);
  }
  for (std::size_t i = 0; i < m_marks.size(); ++i) {
    m_marks[i] = box(i < m_marks.size() / 2 ? kDark : kWhite);
  }
  m_ring = box(kNone);
  m_ring->setBorder(focusRingColorSpec(), Style::focusRingWidth);
  m_ring->setVisible(false);

  auto chip = ui::row({.out = &m_chip, .align = FlexAlign::Center, .paddingH = Tokens::spaceP12 * scale, .height = Tokens::spaceP24 * scale});
  chip->setRadius(Tokens::spaceP12 * scale);
  chip->setFill(kChip);
  chip->setHitTestVisible(false);
  auto text = ui::label({.out = &m_chipText, .fontSize = Tokens::typeFootnote.size * scale, .fontWeight = FontWeight::SemiBold, .fontFeatures = "tnum",
                         .maxLines = 1});
  text->setColor(kWhite);
  chip->addChild(std::move(text));
  addChild(std::move(chip));
}

bool CropFrame::show(int width, int height, const View& view, const CropShape& shape) {
  m_shape = shape;
  if (m_video.width == width && m_video.height == height && m_view == view) {
    return false;
  }
  m_video = {.width = width, .height = height};
  m_view = view;
  markLayoutDirty();
  return true;
}

float CropFrame::perPixel() const {
  const photo_edit::Size turned = photo_edit::turnedSize(m_video, m_view.turns);
  return std::max(0.001F, (width() - 2.0F * reach(m_scale)) / static_cast<float>(std::max(1, turned.width)));
}

void CropFrame::drag(const View& from, Grip grip, float dx, float dy) {
  const photo_edit::Size turned = photo_edit::turnedSize(m_video, from.turns);
  const View next = viewOf(photo_edit::dragged(recipeOf(from), m_video, grip, dx, dy, m_shape.ratio(turned.width, turned.height),
                                               kLeast * m_scale / perPixel()));
  if (next != m_view) {
    m_host.change(next);
  }
}

void CropFrame::nudge(float dx, float dy, bool size) {
  const float one = static_cast<float>(std::max(m_video.width, m_video.height)) / 100.0F;
  drag(m_view, size ? Grip{.x = dx != 0.0F ? 1 : 0, .y = dy != 0.0F ? 1 : 0} : Grip{}, dx * one, dy * one);
}

Grip CropFrame::gripAt(float x, float y, bool& on) const {
  const float out = reach(m_scale);
  const float across = width() - 2.0F * out;
  const float down = height() - 2.0F * out;
  const LayoutRect c{.x = out + static_cast<float>(m_view.left) * across, .y = out + static_cast<float>(m_view.top) * down,
                     .width = static_cast<float>(m_view.width) * across, .height = static_cast<float>(m_view.height) * down};
  const auto side = [&](float at, float from, float length) {
    const float in = std::min(out, length / 4.0F); // a small one keeps a middle to move it by
    if (at > from - out && at < from + in) {
      return -1;
    }
    return at > from + length - in && at < from + length + out ? 1 : 0;
  };
  on = x > c.x - out && x < c.x + c.width + out && y > c.y - out && y < c.y + c.height + out;
  if (!on) {
    return {};
  }
  const Grip grip{.x = side(x, c.x, c.width), .y = side(y, c.y, c.height)};
  on = grip.x != 0 || grip.y != 0 || !m_view.whole(); // the whole picture has nowhere to go
  return grip;
}

void CropFrame::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float past = reach(s);
  const float across = width() - 2.0F * past;
  const float down = height() - 2.0F * past;
  const auto place = [](Node* node, float x, float y, float w, float h) {
    node->setPosition(x, y);
    node->setSize(std::max(0.0F, w), std::max(0.0F, h));
  };
  m_area->setSize(width(), height());
  const float left = std::round(past + static_cast<float>(m_view.left) * across);
  const float top = std::round(past + static_cast<float>(m_view.top) * down);
  const float right = std::round(past + static_cast<float>(m_view.left + m_view.width) * across);
  const float bottom = std::round(past + static_cast<float>(m_view.top + m_view.height) * down);
  place(m_outside[0], past, past, across, top - past);
  place(m_outside[1], past, bottom, across, past + down - bottom);
  place(m_outside[2], past, top, left - past, bottom - top);
  place(m_outside[3], right, top, past + across - right, bottom - top);

  const float w = right - left;
  const float h = bottom - top;
  const float hair = std::max(1.0F, std::round(s));
  place(m_frame, left - hair, top - hair, w + 2.0F * hair, h + 2.0F * hair);
  for (std::size_t i = 0; i < 2; ++i) {
    const float part = static_cast<float>(i + 1) / 3.0F;
    place(m_grid[i], std::round(left + w * part), top, hair, h);
    place(m_grid[i + 2], left, std::round(top + h * part), w, hair);
  }
  for (Box* line : m_grid) {
    line->setVisible(m_dragging);
  }
  // Corner arms and side bars lie on the line, a little outside it, so they hide none of the picture.
  const float line = kMarkLine * s;
  const float out = line - hair;
  const float arm = std::min({kMark * s, w / 3.0F, h / 3.0F});
  const float l = left - out;
  const float t = top - out;
  const float r = right + out;
  const float b = bottom + out;
  const std::array<LayoutRect, 12> marks{{
      {l, t, arm, line}, {l, t, line, arm},
      {r - arm, t, arm, line}, {r - line, t, line, arm},
      {l, b - line, arm, line}, {l, b - arm, line, arm},
      {r - arm, b - line, arm, line}, {r - line, b - arm, line, arm},
      {left + (w - arm) / 2.0F, t, arm, line}, {left + (w - arm) / 2.0F, b - line, arm, line},
      {l, top + (h - arm) / 2.0F, line, arm}, {r - line, top + (h - arm) / 2.0F, line, arm},
  }};
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const LayoutRect& m = marks[i];
    place(m_marks[i], m.x - hair, m.y - hair, m.width + 2.0F * hair, m.height + 2.0F * hair);
    place(m_marks[i + marks.size()], m.x, m.y, m.width, m.height);
  }
  const float ring = Style::focusRingGap + Style::focusRingWidth + out;
  place(m_ring, left - ring, top - ring, w + 2.0F * ring, h + 2.0F * ring);

  m_chip->setVisible(m_dragging);
  if (m_dragging) {
    const photo_edit::Size turned = photo_edit::turnedSize(m_video, m_view.turns);
    const auto even = [](double share, int all) { return std::lround(share * all / 2.0) * 2; };
    m_chipText->setText(std::format("{} × {}", even(m_view.width, turned.width), even(m_view.height, turned.height)));
    const LayoutSize size = m_chip->measure(renderer, {});
    // Inside at the bottom; above a crop too low for it.
    const float high = Tokens::spaceP24 * s;
    const float gap = Tokens::spaceP12 * s;
    const float y = h > 96.0F * s ? bottom - high - gap : top - high - gap;
    m_chip->arrange(renderer, {.x = std::round(left + (w - size.width) / 2.0F), .y = std::round(std::max(past, y)), .width = size.width, .height = high});
  }
  Node::doLayout(renderer);
}
