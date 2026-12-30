#include "subtitle_timing.h"

#include "i18n/i18n.h"
#include "tokens/menu.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace {
  // One column of the menu, top to bottom (logical px).
  constexpr float kTitle = 28.0F;
  constexpr float kGap = 4.0F;
  float rowHeight() { return Tokens::sizeControlM; }
  float hintHeight() { return Tokens::sizeControlS; }
} // namespace

double SubtitleTiming::fitted(double delay) {
  const double whole = std::round(std::clamp(delay, -kMost, kMost) / kStep) * kStep;
  return std::abs(whole) < kStep / 2.0 ? 0.0 : whole;
}

std::string SubtitleTiming::text(double delay) {
  if (std::abs(delay) < kStep / 2.0) {
    return i18n::tr("player.timing.on-time");
  }
  return i18n::tr(delay > 0.0 ? "player.timing.later-by" : "player.timing.earlier-by", "seconds", std::format("{:.1f}", std::abs(delay)));
}

float SubtitleTiming::blockHeight() {
  return Tokens::componentMenuSeparator + kTitle + rowHeight() + kGap + hintHeight() + rowHeight() + Tokens::spaceP8;
}

SubtitleTiming::SubtitleTiming(float scale, float width, Host host) : m_scale(scale), m_host(std::move(host)) {
  const float s = scale;
  const float small = Tokens::typeFootnote.size * s;
  const float row = rowHeight() * s;
  setSize(width, blockHeight() * s);
  addChild(ui::box({.out = &m_line, .fill = colorSpecFromRole(ColorRole::Separator)}));
  addChild(ui::label({.out = &m_title, .text = i18n::tr("player.timing.title"), .fontSize = Tokens::typeBody.size * s,
                      .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 1}));
  addChild(ui::label({.out = &m_delay, .fontSize = small, .fontFeatures = "tnum", .color = colorSpecFromRole(ColorRole::Label2),
                      .maxLines = 1}));
  const auto button = [&](Button** out, const char* text, std::function<void()> action) {
    addChild(ui::button({.out = out, .text = i18n::tr(text), .fontSize = small, .controlHeight = row, .variant = ButtonVariant::Tonal,
                         .paddingV = 0.0F, .paddingH = Tokens::spaceP12 * s, .radius = row / 2.0F, .height = row,
                         .onClick = std::move(action)}));
  };
  button(&m_earlier, "player.timing.earlier", [this] { move(m_host.delay() - kStep); });
  addChild(ui::slider({.out = &m_slider, .minValue = -kReach, .maxValue = kReach, .step = kStep,
                       .trackHeight = Tokens::spaceP4 * s, .thumbSize = Tokens::spaceP12 * s, .controlHeight = row,
                       .onValueChanged = [this](double value) {
                         if (!m_syncing) {
                           move(value);
                         }
                       }}));
  button(&m_later, "player.timing.later", [this] { move(m_host.delay() + kStep); });
  addChild(ui::label({.out = &m_hint, .fontSize = small, .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1,
                      .ellipsize = TextEllipsize::End}));
  button(&m_heard, "player.timing.heard", [this] { press(ByEar::Press::Heard); });
  button(&m_seen, "player.timing.seen", [this] { press(ByEar::Press::Seen); });
  sync();
}

bool SubtitleTiming::focused() const {
  return std::ranges::any_of(std::array{m_earlier, m_later, m_heard, m_seen}, [](const Button* b) { return b->inputArea()->focused(); })
      || m_slider->inputArea()->focused();
}

void SubtitleTiming::move(double delay) {
  m_host.set(fitted(delay));
  sync();
}

void SubtitleTiming::press(ByEar::Press press) {
  if (const auto by = m_byEar.press(press, m_host.now())) {
    m_host.set(fitted(m_host.delay() + *by));
  }
  sync();
}

void SubtitleTiming::sync() {
  m_syncing = true;
  const double delay = m_host.delay();
  m_delay->setText(text(delay));
  m_slider->setValue(std::clamp(delay, -kReach, kReach));
  const auto waits = m_byEar.waitsAfter();
  m_hint->setText(i18n::tr(!waits                          ? "player.timing.by-ear"
                               : waits == ByEar::Press::Heard ? "player.timing.now-see"
                                                              : "player.timing.now-hear"));
  // The press that is awaited stands out.
  m_heard->setVariant(waits == ByEar::Press::Seen ? ButtonVariant::Primary : ButtonVariant::Tonal);
  m_seen->setVariant(waits == ByEar::Press::Heard ? ButtonVariant::Primary : ButtonVariant::Tonal);
  m_syncing = false;
  markLayoutDirty();
  m_host.changed();
}

void SubtitleTiming::doLayout(Renderer& renderer) {
  const float s = m_scale;
  const float inset = (Tokens::componentMenuPadding + Tokens::spaceP8) * s;
  const float w = width() - 2.0F * inset;
  const float row = rowHeight() * s;
  const bool rtl = Style::rtl();
  const auto sizeOf = [&](Node& node) { return node.measure(renderer, {}); };
  const auto put = [&](Node& node, float x, float y, float width, float height) {
    node.arrange(renderer, {.x = inset + (rtl ? w - x - width : x), .y = y, .width = width, .height = height});
  };
  float y = Tokens::componentMenuSeparator * s;
  put(*m_line, 0.0F, std::round(y / 2.0F), w, std::max(1.0F, std::round(s)));
  const LayoutSize delay = sizeOf(*m_delay);
  const LayoutSize title = sizeOf(*m_title);
  const float line = kTitle * s;
  put(*m_title, 0.0F, y + std::round((line - title.height) / 2.0F), std::min(title.width, w - delay.width), title.height);
  put(*m_delay, w - delay.width, y + std::round((line - delay.height) / 2.0F), delay.width, delay.height);
  y += line;
  const float earlier = sizeOf(*m_earlier).width;
  const float later = sizeOf(*m_later).width;
  const float gap = Tokens::spaceP8 * s;
  put(*m_earlier, 0.0F, y, earlier, row);
  put(*m_slider, earlier + gap, y, std::max(0.0F, w - earlier - later - 2.0F * gap), row);
  put(*m_later, w - later, y, later, row);
  y += row + kGap * s;
  m_hint->setMaxWidth(w);
  const LayoutSize hint = sizeOf(*m_hint);
  put(*m_hint, 0.0F, y + std::round((hintHeight() * s - hint.height) / 2.0F), std::min(hint.width, w), hint.height);
  y += hintHeight() * s;
  const float half = std::round((w - gap) / 2.0F);
  put(*m_heard, 0.0F, y, half, row);
  put(*m_seen, w - half, y, half, row);
}
