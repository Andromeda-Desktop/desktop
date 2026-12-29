#include "shell/desktop/glass_clock_widget.h"

#include "config/config_service.h"
#include "config/locale_settings.h"
#include "core/blocking_pool.h"
#include "core/input/keybind_matcher.h"
#include "core/ui_phase.h"
#include "shell/desktop/cards/card_samples.h"
#include "render/core/renderer.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "shell/auth/auth_layout.h"
#include "shell/auth/lock_ink.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  using desktop_clock::Settings;

  // Stacked lines: the mockup's 176 from one line to the next at digits 152 high.
  constexpr float kPitch = 176.0F / 152.0F;

  ClockState stateAt(const Settings& settings, std::chrono::system_clock::time_point time, bool hour24) {
    return desktop_clock::stateAt(settings, time, hour24, !Style::reduceTransparency());
  }

  // The size texts are measured at; widths scale with it.
  constexpr float kRef = 100.0F;

  TextFont digitsFont(const ClockState& state) {
    return {
        .weight = static_cast<FontWeight>(state.clockWeight),
        .family = state.clockFamily,
        .features = state.clockProportional ? "" : "tnum",
        .tracking = state.clockTracking,
        .variations = state.clockVariations
    };
  }

  // The text drawn widest. What stands before and after the colon repeats all day, so every text is weighed by those
  // two widths and only the widest few are shaped whole.
  std::string widestOf(Renderer& renderer, const std::vector<std::string>& texts, const TextFont& font) {
    std::map<std::string_view, float> parts;
    const auto width = [&](std::string_view part) {
      const auto [it, added] = parts.try_emplace(part, 0.0F);
      if (added && !part.empty()) {
        it->second = renderer.measureText(part, kRef, font).width;
      }
      return it->second;
    };
    std::vector<std::pair<float, std::string_view>> sums;
    sums.reserve(texts.size());
    for (const std::string& text : texts) {
      const std::string_view view = text;
      const std::size_t colon = view.find(':');
      const float sum = colon == std::string_view::npos
          ? width(view)
          : width(view.substr(0, colon + 1)) + width(view.substr(colon + 1));
      sums.emplace_back(sum, view);
    }
    constexpr std::size_t kClosest = 8;
    const auto top = static_cast<std::ptrdiff_t>(std::min(kClosest, sums.size()));
    std::ranges::partial_sort(sums, sums.begin() + top, std::ranges::greater{});
    std::string_view widest = sums.front().second;
    float most = 0.0F;
    for (std::ptrdiff_t i = 0; i < top; ++i) {
      const std::string_view text = sums[static_cast<std::size_t>(i)].second;
      const float measured = renderer.measureText(text, kRef, font).width;
      if (measured > most) {
        most = measured;
        widest = text;
      }
    }
    return std::string(widest);
  }

  // What the clock says with its widest time of day and its widest date.
  ClockState widestState(Renderer& renderer, const Settings& settings, bool hour24, float scale) {
    using namespace std::chrono;
    const sys_days reference = 2024y / January / 1d;
    ClockState widest = stateAt(settings, reference, hour24);
    // Every minute of a day, line by line; the date is measured apart.
    Settings timeOnly = settings;
    timeOnly.date = false;
    std::vector<std::vector<std::string>> lines(widest.clockLines.size());
    for (int minute = 0; minute < 24 * 60; ++minute) {
      const ClockState state = stateAt(timeOnly, reference + minutes(minute), hour24);
      lines.resize(std::max(lines.size(), state.clockLines.size()));
      for (std::size_t i = 0; i < state.clockLines.size(); ++i) {
        lines[i].push_back(state.clockLines[i]);
      }
    }
    const TextFont digits = digitsFont(widest);
    widest.clockLines.clear();
    for (const std::vector<std::string>& line : lines) {
      widest.clockLines.push_back(widestOf(renderer, line, digits));
    }
    widest.time = widest.clockLines.front();
    if (!settings.date) {
      return widest;
    }
    const TextFont font{.weight = FontWeight::Medium};
    float width = 0.0F;
    for (unsigned month = 1; month <= 12; ++month) {
      // Every weekday, with a day of two digits.
      for (unsigned day = 22; day <= 28; ++day) {
        const sys_days date = 2024y / std::chrono::month(month) / std::chrono::day(day);
        const ClockState state = stateAt(settings, date + hours(12), hour24);
        const float measured = renderer.measureText(state.date, Tokens::typeTitle2.size * scale, font).width;
        if (measured > width) {
          width = measured;
          widest.date = state.date;
        }
      }
    }
    return widest;
  }

  // A clock that counts like `widest`, laid out on a view of its own with digits `cap` high.
  struct Measure {
    // The font size that draws digits `cap` high.
    float fontSize = 0.0F;
    float digitsWidth = 0.0F;
    float dateWidth = 0.0F;
    // Where the digits' ink starts under ClockPlacement::y.
    float inkOffset = 0.0F;
  };

  ClockPlacement digitsAt(const ClockState& widest, float cap, float fontSize, float scale) {
    return {
        .align = ClockAlign::Start,
        .size = fontSize,
        .lines = static_cast<int>(widest.clockLines.size()),
        .linePitch = cap * kPitch,
        .scale = scale,
        .dateLine = Tokens::typeTitle2.line * scale,
        .dateSize = Tokens::typeTitle2.size * scale,
        .dateWeight = FontWeight::Medium,
    };
  }

  Measure measure(ClockView& view, Renderer& renderer, const ClockState& widest, float cap, float scale) {
    const std::string_view digits =
        widest.time.find_first_of("0123456789") != std::string::npos ? "0123456789" : "०१२३४५६७८९";
    const TextMetrics metrics = renderer.measureText(digits, kRef, digitsFont(widest));
    Measure out;
    out.fontSize = cap * kRef / std::max(1.0F, metrics.inkBottom - metrics.inkTop);
    view.layout(renderer, widest, digitsAt(widest, cap, out.fontSize, scale));
    const AuthRect bounds = view.digitsBounds(renderer);
    out.digitsWidth = bounds.w;
    out.inkOffset = bounds.y;
    out.dateWidth = view.dateBounds().w;
    return out;
  }

  float dateBlock(const ClockState& widest, float scale) {
    return widest.date.empty() ? 0.0F : (Tokens::typeTitle2.line + Tokens::spaceP20) * scale;
  }

  float digitsHeight(const ClockState& widest, float cap) {
    return cap * (1.0F + static_cast<float>(widest.clockLines.size() - 1) * kPitch);
  }

  // Where a clock stands in a box of width x height: its digits at its size, smaller where the box is, with the date
  // over them when they are centred and under them otherwise.
  ClockPlacement placeIn(
      ClockView& view, Renderer& renderer, const Settings& settings, const ClockState& widest, float scale,
      ClockAlign align, float width, float height
  ) {
    float cap = settings.size * scale;
    const float pad = Tokens::spaceP16 * scale;
    const float date = dateBlock(widest, scale);
    Measure size = measure(view, renderer, widest, cap, scale);
    const float fit = std::clamp(
        std::min(
            (width - 2.0F * pad) / std::max(1.0F, size.digitsWidth),
            (height - 2.0F * pad - date) / std::max(1.0F, digitsHeight(widest, cap))
        ),
        0.1F, 1.0F
    );
    if (fit < 1.0F) {
      cap *= fit;
      size = measure(view, renderer, widest, cap, scale);
    }
    const float digits = digitsHeight(widest, cap);
    // The clock hangs from the top of its cells; the focus ring keeps its room above.
    const float top = std::clamp(height - date - digits, 0.0F, Tokens::spaceP8 * scale);
    const bool dateAbove = align == ClockAlign::Centre && date > 0.0F;
    const float digitsTop = top + (dateAbove ? date : 0.0F);
    ClockPlacement place = digitsAt(widest, cap, size.fontSize, scale);
    place.align = align;
    place.grow = desktop_clock::strokeGrow(settings, cap);
    place.steadyWidth = size.digitsWidth;
    place.x = align == ClockAlign::Start ? pad : align == ClockAlign::Centre ? std::round(width / 2.0F) : width - pad;
    place.y = std::round(digitsTop - size.inkOffset);
    place.dateY = std::round(dateAbove ? top : digitsTop + digits + Tokens::spaceP20 * scale);
    return place;
  }

  // Left third of the screen left, the middle one centred, the right one right.
  ClockAlign alignAt(const desktop_widgets::WidgetBox& box, float screenWidth) {
    const float centre = box.x + box.width / 2.0F;
    if (centre < screenWidth / 3.0F) {
      return ClockAlign::Start;
    }
    return centre > screenWidth * 2.0F / 3.0F ? ClockAlign::End : ClockAlign::Centre;
  }

} // namespace

desktop_widgets::GridSpan clockFootprint(
    Renderer& renderer, const desktop_clock::Settings& settings, bool hour24, const desktop_widgets::GridSpec& grid
) {
  const float scale = grid.scale;
  const float cap = settings.size * scale;
  const ClockState widest = widestState(renderer, settings, hour24, scale);
  Node root;
  AnimationManager animations;
  ClockView view;
  view.build(root, animations);
  const Measure size = measure(view, renderer, widest, cap, scale);
  const float pad = Tokens::spaceP16 * scale;
  const float grown = 2.0F * desktop_clock::strokeGrow(settings, cap);
  const float width = std::max(size.digitsWidth + grown, size.dateWidth) + 2.0F * pad;
  const float height = dateBlock(widest, scale) + digitsHeight(widest, cap) + grown + 2.0F * pad;

  int columns = 1;
  while (columns < grid.columns && desktop_widgets::boxOf(grid, {}, {columns, 1}).width < width) {
    ++columns;
  }
  int rows = 1;
  while (rows < grid.rows && desktop_widgets::boxOf(grid, {}, {1, rows}).height < height) {
    ++rows;
  }
  if (columns % 2 != grid.columns % 2 && columns < grid.columns) {
    ++columns;
  }
  return {columns, rows};
}

DesktopGlassClock::DesktopGlassClock(desktop_clock::Settings settings, const ConfigService* config)
    : m_settings(std::move(settings)), m_config(config) {}

DesktopGlassClock::~DesktopGlassClock() = default;

void DesktopGlassClock::create() {
  auto content = ui::node({});
  m_content = content.get();
  setRoot(std::move(content));
  m_probeRoot = ui::node({});
  m_probe.build(*m_probeRoot, m_probeAnimations);
}

bool DesktopGlassClock::hour24() const {
  return m_config == nullptr || formatIs24Hour(localeSettings(m_config->config()).timeFormat);
}

ClockState DesktopGlassClock::stateNow() const {
  return stateAt(m_settings, m_sample ? desktop_cards::sample::now() : std::chrono::system_clock::now(), hour24());
}

void DesktopGlassClock::setPlace(float screenWidth, float screenHeight, const desktop_widgets::WidgetBox& box) {
  if (m_screenWidth != screenWidth
      || m_screenHeight != screenHeight
      || m_box.x != box.x
      || m_box.y != box.y
      || m_box.width != box.width
      || m_box.height != box.height) {
    m_place.reset();
  }
  m_screenWidth = screenWidth;
  m_screenHeight = screenHeight;
  m_box = box;
}

void DesktopGlassClock::setSettings(desktop_clock::Settings settings) {
  if (settings == m_settings) {
    return;
  }
  m_settings = std::move(settings);
  m_place.reset();
  requestLayout();
}

void DesktopGlassClock::setBackdropLuma(LumaGrid luma) {
  m_luma = std::move(luma);
  updateHalo();
}

void DesktopGlassClock::build() {
  m_view.emplace();
  m_view->build(*m_content, *m_animations);
  m_view->setGlassInk(m_dateInk, false);
  m_view->setGlassDrawn(m_drawn);

  auto area = std::make_unique<InputArea>();
  area->setFocusable(true);
  area->setCursorShape(CursorShape::Pointer);
  area->setZIndex(1);
  area->setOnFocusGain([this] { syncRing(); });
  area->setOnFocusLoss([this] { syncRing(); });
  area->setOnFocusVisibleChange([this] { syncRing(); });
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button == BTN_LEFT) {
      open();
    }
  });
  area->setOnKeyDown([this](const InputArea::KeyData& key) {
    if (key.pressed && KeybindMatcher::matches(KeybindAction::Validate, key.sym, key.modifiers)) {
      open();
    }
  });
  m_area = static_cast<InputArea*>(m_content->addChild(std::move(area)));
}

void DesktopGlassClock::open() {
  if (PanelManager* panels = PanelManager::current(); panels != nullptr) {
    panels->openPanel("calendar", {});
  }
}

void DesktopGlassClock::layout(Renderer& renderer) {
  UiPhaseScope layoutPhase(UiPhase::Layout);
  m_inLayout = true;
  doLayout(renderer);
  applyBackground();
  m_inLayout = false;
}

void DesktopGlassClock::doLayout(Renderer& renderer) {
  m_content->setSize(m_boxWidth, m_boxHeight);
  // The pass that measures the widget for its surface has no animations yet: nothing is drawn from it.
  if (m_animations == nullptr) {
    return;
  }
  if (!m_view) {
    build();
  }
  m_state = stateNow();
  if (!m_place || m_place->scale != contentScale()) {
    const ClockState widest = widestState(renderer, m_settings, hour24(), contentScale());
    m_probeRoot->rebindRenderer(renderer);
    m_place = placeIn(
        m_probe, renderer, m_settings, widest, contentScale(), alignAt(m_box, m_screenWidth), m_boxWidth, m_boxHeight
    );
  }
  const Frame frame{m_state, *m_place};
  if (m_visible && m_wanted != frame) {
    draw(renderer, frame);
  }
  if (m_shown) {
    m_view->layout(renderer, m_shown->frame.state, m_shown->frame.place);
  } else {
    ClockPlacement none = *m_place;
    none.shown = false;
    m_view->layout(renderer, m_state, none);
  }
  m_view->setGlassDrawn(m_drawn);
  m_digits = m_view->digitsBounds(renderer);
  m_dateArea = m_view->dateBounds();
  m_area->setPosition(m_digits.x, m_digits.y);
  m_area->setFrameSize(m_digits.w, m_digits.h);
  m_area->setEnabled(!m_digits.empty());
  syncAccessible();
  syncRing();
  updateHalo();
  schedule();
}

void DesktopGlassClock::doUpdate(Renderer& renderer) {
  if (!m_view || !m_visible) {
    return;
  }
  const ClockState state = stateNow();
  if (state != m_state && m_place) {
    m_state = state;
    syncAccessible();
    draw(renderer, {m_state, *m_place});
    // Glass is laid out when its worker is done.
    if (m_shown && m_shown->frame.state == m_state) {
      requestLayout();
    }
  }
  schedule();
}

void DesktopGlassClock::draw(Renderer& renderer, const Frame& frame) {
  m_wanted = frame;
  if (!frame.state.clockGlass) {
    m_shown = Shown{.frame = frame, .mask = {}, .shape = {}};
    return;
  }
  if (m_drawing) {
    return;
  }
  m_drawing = true;
  m_probeRoot->rebindRenderer(renderer);
  m_probe.layout(renderer, frame.state, frame.place);
  BlockingPool::instance().run<Shown>(
      m_alive,
      [frame, mask = m_probe.maskJob(renderer, frame.state)] {
        Shown shown{.frame = frame, .mask = mask(), .shape = {}};
        if (!shown.mask.alpha.empty()) {
          shown.shape = glassShape(shown.mask);
        }
        return shown;
      },
      [this](Shown shown) {
        m_drawing = false;
        if (!m_visible) {
          return;
        }
        // Behind a moving slider it is not the newest: it shows on the way there, and the layout asks for the next.
        if (m_wanted != shown.frame) {
          m_wanted.reset();
        }
        m_shown = std::move(shown);
        requestLayout();
      }
  );
}

void DesktopGlassClock::schedule() {
  m_timer.stop();
  if (m_visible && !m_sample) {
    // Just past the minute, so the time read then is the new one.
    m_timer.start(
        desktop_clock::untilNextMinute(std::chrono::system_clock::now()) + std::chrono::milliseconds(20),
        [this] { requestUpdate(); }
    );
  }
}

void DesktopGlassClock::setShown(bool shown) {
  if (shown == m_visible) {
    return;
  }
  m_visible = shown;
  if (!shown) {
    m_timer.stop();
    m_wanted.reset();
    m_shown.reset();
    return;
  }
  requestLayout();
}

void DesktopGlassClock::syncAccessible() {
  m_area->setAccessible(
      {.role = AccessibleRole::Button,
       .name = desktop_clock::spokenText(m_settings, std::chrono::system_clock::now(), hour24()),
       .actionName = "press"}
  );
}

void DesktopGlassClock::syncRing() {
  if (m_area == nullptr) {
    return;
  }
  const float out = Tokens::spaceP8 * contentScale();
  m_ring.sync(
      *m_content, FocusRing::wanted(m_area),
      {m_digits.x - out, m_digits.y - out, m_digits.w + 2.0F * out, m_digits.h + 2.0F * out,
       Style::scaledRadius(Tokens::radiusR16, contentScale())}
  );
}

void DesktopGlassClock::updateHalo(bool animate) {
  if (!m_view) {
    return;
  }
  const auto greyOf = [&](const AuthRect& area, std::size_t tenths) {
    return authBackdropGrey(
        m_luma, {area.x + m_box.x, area.y + m_box.y, area.w, area.h}, m_screenWidth, m_screenHeight, tenths
    );
  };
  // Dark glass takes the date along only where dark ink reads on the date's own backdrop.
  const bool darkDate =
      m_drawn
      && m_ink == glass::Ink::Black
      && !m_luma.empty()
      && !m_dateArea.empty()
      && authBackdropHolds(
          {.grey = greyOf(m_dateArea, 1), .ink = lock_ink::darkInk1(), .fill = {.a = 0.0F}, .contrast = 4.5F}
      );
  const glass::Ink dateInk = darkDate ? glass::Ink::Black : glass::Ink::White;
  if (dateInk != m_dateInk) {
    m_dateInk = dateInk;
    m_view->setGlassInk(dateInk, animate);
  }
  // How dark a halo round the letters must be for `ink` to read on the brightest backdrop under `area`.
  const auto halo = [&](const AuthRect& area, const Color& ink, float contrast) {
    // The share of the halo's opacity that reaches the pixels beside a letter's edge.
    constexpr float kReaches = 0.65F;
    if (area.empty()) {
      return 0.0F;
    }
    // A picture that is not known may be white.
    const float grey = m_luma.empty() ? 1.0F : greyOf(area, 10);
    const AuthBackdropText text{.grey = grey, .ink = ink, .fill = {.a = 0.0F}, .contrast = contrast};
    return std::min(1.0F, authBackdropDim(0.0F, {&text, 1}) / kReaches);
  };
  Color digits = lock_ink::ink1();
  if (m_state.clockTint || m_state.clockGlass) {
    digits.a *= 0.55F;
  }
  // Glass digits are marked by their own rim and shadow.
  m_view->setHalo(
      m_drawn ? 0.0F : halo(m_digits, digits, 3.0F), darkDate ? 0.0F : halo(m_dateArea, lock_ink::ink1(), 4.5F)
  );
}

GlassCoverage DesktopGlassClock::clockGlassMask(Renderer& /*renderer*/) const {
  if (!m_shown || m_shown->mask.alpha.empty()) {
    return {};
  }
  GlassCoverage mask = m_shown->mask;
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_content, x, y);
  mask.x += static_cast<int>(std::lround(x));
  mask.y += static_cast<int>(std::lround(y));
  return mask;
}

GlassShape DesktopGlassClock::clockGlassShape(const GlassCoverage& mask) const {
  if (!m_shown || mask.alpha.empty()) {
    return {};
  }
  GlassShape shape = m_shown->shape;
  shape.x += mask.x - m_shown->mask.x;
  shape.y += mask.y - m_shown->mask.y;
  return shape;
}

std::string DesktopGlassClock::clockPlace() const {
  return m_shown ? m_view->placeName(m_shown->frame.state, "desktop") : std::string("desktop");
}

ClockFacesJob DesktopGlassClock::clockGlassFaces(Renderer& renderer) const {
  if (!m_shown) {
    return [] { return std::vector<GlassCoverage>{}; };
  }
  m_probeRoot->rebindRenderer(renderer);
  m_probe.layout(renderer, m_shown->frame.state, m_shown->frame.place);
  return m_probe.facesJob(renderer, m_shown->frame.state);
}

void DesktopGlassClock::setClockGlassDrawn(bool drawn) {
  if (drawn == m_drawn) {
    return;
  }
  m_drawn = drawn;
  if (m_view) {
    m_view->setGlassDrawn(drawn);
    updateHalo();
  }
}

void DesktopGlassClock::setClockGlassInk(glass::Ink ink, bool animate) {
  m_ink = ink;
  if (m_view) {
    updateHalo(animate);
    requestRedraw();
  }
}
