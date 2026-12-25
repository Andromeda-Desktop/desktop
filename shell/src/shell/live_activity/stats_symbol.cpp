#include "shell/live_activity/stats_symbol.h"

#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  using stats_pick::Metric;

  constexpr float kHigh = 14.0F;
  constexpr float kEmptyOpacity = 0.28F; // the part above the level
  constexpr float kFullOpacity = 0.9F;
  constexpr float kLeast = 2.0F; // a low level still shows as a line at the bottom

  ColorSpec inkOf(bool hot) { return colorSpecFromRole(hot ? ColorRole::Warning : ColorRole::Label1, kFullOpacity); }

} // namespace

StatsSymbol::StatsSymbol(Metric metric, float scale) : m_scale(scale), m_owned(std::make_unique<Node>()) {
  m_root = m_owned.get();
  m_root->setHitTestVisible(false);
  m_height = kHigh * scale;
  switch (metric) {
  case Metric::Cpu: // a chip with three legs on each side
    m_width = 14.0F * scale;
    for (const float at : {3.0F, 6.0F, 9.0F}) {
      solid(at, 0.0F, 2.0F, 1.0F, 0.0F);
      solid(at, 13.0F, 2.0F, 1.0F, 0.0F);
      solid(0.0F, at, 1.0F, 2.0F, 0.0F);
      solid(13.0F, at, 1.0F, 2.0F, 0.0F);
    }
    tank(2.0F, 2.0F, 10.0F, 10.0F, 2.0F, 2.0F, false);
    break;
  case Metric::Memory: // a memory bar on its contacts, with the notch between them
    m_width = 14.0F * scale;
    tank(0.0F, 1.0F, 14.0F, 8.0F, 2.0F, 2.0F, true);
    for (const float at : {1.0F, 4.0F, 8.0F, 11.0F}) {
      solid(at, 10.0F, 2.0F, 3.0F, 0.0F);
    }
    break;
  case Metric::Gpu: // a graphics card: its bracket, the board and the connector under it
    m_width = 15.0F * scale;
    solid(0.0F, 1.0F, 1.0F, 12.0F, 0.0F);
    tank(2.0F, 2.0F, 13.0F, 8.0F, 2.0F, 2.0F, true);
    solid(4.0F, 11.0F, 6.0F, 2.0F, 0.0F);
    break;
  case Metric::CpuTemperature:
  case Metric::GpuTemperature: // a thermometer: the bulb is always full
    m_width = 7.0F * scale;
    tank(2.0F, 0.0F, 3.0F, 7.0F, 1.5F, 0.0F, false);
    solid(0.0F, 7.0F, 7.0F, 7.0F, 3.5F);
    break;
  case Metric::Network: // one arrow down, one up
    m_width = 11.0F * scale;
    solid(2.0F, 1.0F, 1.0F, 9.0F, 0.0F);
    solid(0.0F, 10.0F, 5.0F, 1.0F, 0.0F);
    solid(1.0F, 11.0F, 3.0F, 1.0F, 0.0F);
    solid(2.0F, 12.0F, 1.0F, 1.0F, 0.0F);
    solid(8.0F, 1.0F, 1.0F, 1.0F, 0.0F);
    solid(7.0F, 2.0F, 3.0F, 1.0F, 0.0F);
    solid(6.0F, 3.0F, 5.0F, 1.0F, 0.0F);
    solid(8.0F, 4.0F, 1.0F, 9.0F, 0.0F);
    break;
  case Metric::FrameRate: break;
  }
  if (metric == Metric::FrameRate) {
    // A game: its rate has no top to fill up to, for the display's is only one of many.
    m_width = 16.0F * scale;
    m_root->addChild(ui::glyph({.out = &m_glyph, .glyph = "device-gamepad-2", .glyphSize = m_width, .color = inkOf(false)}));
    m_glyph->setPosition(0.0F, std::round((m_height - m_width) * 0.5F));
  }
  m_root->setSize(m_width, m_height);
  set(0.0F, false);
}

std::unique_ptr<Node> StatsSymbol::takeRoot() { return std::move(m_owned); }

Box* StatsSymbol::solid(float x, float y, float width, float height, float radius) {
  Box* box = nullptr;
  m_root->addChild(ui::box({
      .out = &box,
      .fill = inkOf(false),
      .radius = radius * m_scale,
      .width = width * m_scale,
      .height = height * m_scale,
  }));
  box->setPosition(x * m_scale, y * m_scale);
  m_solid.push_back(box);
  return box;
}

void StatsSymbol::tank(
    float x, float y, float width, float height, float topRadius, float bottomRadius, bool sideways
) {
  const Radii radii{topRadius * m_scale, topRadius * m_scale, bottomRadius * m_scale, bottomRadius * m_scale};
  m_tank = {.x = x * m_scale, .y = y * m_scale, .width = width * m_scale, .height = height * m_scale, .sideways = sideways};
  auto room = std::make_unique<Node>();
  room->setPosition(m_tank.x, m_tank.y);
  room->setSize(m_tank.width, m_tank.height);
  room->setClipChildren(true);
  room->setClipRadii(radii);
  Box* empty = nullptr;
  room->addChild(ui::box({
      .out = &empty,
      .fill = colorSpecFromRole(ColorRole::Label1, kEmptyOpacity),
      .width = m_tank.width,
      .height = m_tank.height,
  }));
  room->addChild(ui::box({.out = &m_tank.fill, .fill = inkOf(false)}));
  m_root->addChild(std::move(room));
}

void StatsSymbol::set(float level, bool hot) {
  for (Box* box : m_solid) {
    box->setFill(inkOf(hot));
  }
  if (m_glyph != nullptr) {
    m_glyph->setColor(inkOf(hot));
  }
  if (m_tank.fill == nullptr) {
    return;
  }
  m_tank.fill->setFill(inkOf(hot));
  const float length = m_tank.sideways ? m_tank.width : m_tank.height;
  // Whole pixels: a level between two of them would be a grey line.
  const float filled = std::clamp(std::round(length * std::clamp(level, 0.0F, 1.0F)), std::min(length, std::round(kLeast * m_scale)), length);
  if (m_tank.sideways) {
    m_tank.fill->setPosition(0.0F, 0.0F);
    m_tank.fill->setSize(filled, m_tank.height);
  } else {
    m_tank.fill->setPosition(0.0F, m_tank.height - filled);
    m_tank.fill->setSize(m_tank.width, filled);
  }
}
