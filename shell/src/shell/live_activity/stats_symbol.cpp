#include "shell/live_activity/stats_symbol.h"

#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <cmath>
#include <utility>

namespace {

  ColorSpec inkOf(bool hot) { return colorSpecFromRole(hot ? ColorRole::Warning : ColorRole::Label1); }

} // namespace

const char* StatsSymbol::glyphName(stats_pick::Metric metric) {
  using stats_pick::Metric;
  switch (metric) {
  case Metric::Cpu: return "cpu";
  case Metric::Memory: return "database";
  case Metric::CpuTemperature:
  case Metric::GpuTemperature: return "temperature";
  case Metric::Gpu: return "andromeda-graphics-card";
  case Metric::Network: return "arrows-down-up";
  case Metric::FrameRate: return "device-gamepad-2";
  }
  return "cpu";
}

StatsSymbol::StatsSymbol(stats_pick::Metric metric, float scale)
    : m_size(std::round(Tokens::sizeSymbol * scale)), m_owned(std::make_unique<Node>()) {
  m_owned->setHitTestVisible(false);
  m_owned->setSize(m_size, m_size);
  m_owned->addChild(ui::glyph({.out = &m_glyph, .glyph = glyphName(metric), .glyphSize = m_size, .color = inkOf(false)}));
}

std::unique_ptr<Node> StatsSymbol::takeRoot() { return std::move(m_owned); }

void StatsSymbol::set(bool hot) { m_glyph->setColor(inkOf(hot)); }
