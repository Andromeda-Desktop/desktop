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
#include <format>
#include <linux/input-event-codes.h>
#include <map>
#include <numbers>
#include <string_view>
#include <utility>
#include <vector>

namespace {

  using desktop_clock::Settings;

  // Stacked lines: the mockup's 176 from one line to the next at digits 152 high.
  constexpr float kPitch = 176.0F / 152.0F;
  // Lines of words, over the height of a capital: room for what hangs below and stands above.
  constexpr float kWordsPitch = 1.62F;
  constexpr float kNepaliPitch = 2.05F;

  float pitchOf(const ClockState& state) {
    return !state.clockWords ? kPitch : desktop_clock::hasDevanagari(state.time) ? kNepaliPitch : kWordsPitch;
  }

  float tiltOf(const Settings& settings) {
    return -static_cast<float>(settings.tilt) * std::numbers::pi_v<float> / 180.0F;
  }

  // The box that holds one of `width` x `height` turned by `tilt`.
  std::pair<float, float> turned(float width, float height, float tilt) {
    const float c = std::abs(std::cos(tilt));
    const float s = std::abs(std::sin(tilt));
    return {width * c + height * s, width * s + height * c};
  }

  // `mask` turned by `tilt` about (cx, cy).
  GlassCoverage turnedMask(const GlassCoverage& mask, float tilt, float cx, float cy) {
    if (tilt == 0.0F || mask.alpha.empty()) {
      return mask;
    }
    const float c = std::cos(tilt);
    const float s = std::sin(tilt);
    const float scale = static_cast<float>(mask.pixelWidth) / static_cast<float>(std::max(1, mask.width));
    const auto [w, h] = turned(static_cast<float>(mask.width), static_cast<float>(mask.height), tilt);
    const float mx = static_cast<float>(mask.x) + static_cast<float>(mask.width) * 0.5F - cx;
    const float my = static_cast<float>(mask.y) + static_cast<float>(mask.height) * 0.5F - cy;
    const float midX = cx + mx * c - my * s;
    const float midY = cy + mx * s + my * c;
    GlassCoverage out;
    out.x = static_cast<int>(std::floor(midX - w * 0.5F));
    out.y = static_cast<int>(std::floor(midY - h * 0.5F));
    out.width = static_cast<int>(std::ceil(midX + w * 0.5F)) - out.x;
    out.height = static_cast<int>(std::ceil(midY + h * 0.5F)) - out.y;
    out.pixelWidth = static_cast<int>(std::ceil(static_cast<float>(out.width) * scale));
    out.pixelHeight = static_cast<int>(std::ceil(static_cast<float>(out.height) * scale));
    out.alpha.assign(static_cast<std::size_t>(out.pixelWidth) * static_cast<std::size_t>(out.pixelHeight), 0);
    const auto at = [&](int x, int y) -> float {
      if (x < 0 || y < 0 || x >= mask.pixelWidth || y >= mask.pixelHeight) {
        return 0.0F;
      }
      return mask.alpha[static_cast<std::size_t>(y) * static_cast<std::size_t>(mask.pixelWidth) + static_cast<std::size_t>(x)];
    };
    for (int y = 0; y < out.pixelHeight; ++y) {
      const float dy = static_cast<float>(out.y) + (static_cast<float>(y) + 0.5F) / scale - cy;
      for (int x = 0; x < out.pixelWidth; ++x) {
        const float dx = static_cast<float>(out.x) + (static_cast<float>(x) + 0.5F) / scale - cx;
        const float fx = (cx + dx * c + dy * s - static_cast<float>(mask.x)) * scale - 0.5F;
        const float fy = (cy - dx * s + dy * c - static_cast<float>(mask.y)) * scale - 0.5F;
        const float x0 = std::floor(fx);
        const float y0 = std::floor(fy);
        const float u = fx - x0;
        const float v = fy - y0;
        const int ix = static_cast<int>(x0);
        const int iy = static_cast<int>(y0);
        const float value = (at(ix, iy) * (1.0F - u) + at(ix + 1, iy) * u) * (1.0F - v)
            + (at(ix, iy + 1) * (1.0F - u) + at(ix + 1, iy + 1) * u) * v;
        out.alpha[static_cast<std::size_t>(y) * static_cast<std::size_t>(out.pixelWidth) + static_cast<std::size_t>(x)] =
            static_cast<std::uint8_t>(std::lround(value));
      }
    }
    return out;
  }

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
  std::string widestOf(Renderer& renderer, const std::vector<std::string>& texts, float size, const TextFont& font) {
    std::map<std::string_view, float> parts;
    const auto width = [&](std::string_view part) {
      const auto [it, added] = parts.try_emplace(part, 0.0F);
      if (added && !part.empty()) {
        it->second = renderer.measureText(part, size, font).width;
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
      const float measured = renderer.measureText(text, size, font).width;
      if (measured > most) {
        most = measured;
        widest = text;
      }
    }
    return std::string(widest);
  }

  constexpr std::chrono::sys_days kReference =
      std::chrono::year(2024) / std::chrono::January / std::chrono::day(1);

  // What a clock may say, whatever its font and size: writing it takes longer than a frame, and a slider asks at each
  // step.
  struct SaidTexts {
    std::string face;
    std::string format;
    std::string timezone;
    bool hour24 = false;
    bool stacked = false;
    // Another language writes these another way.
    std::string morning;
    std::string evening;
    std::string date;

    // Every minute of a day, line by line.
    std::vector<std::vector<std::string>> lines;
    // Every weekday in every month, with a day of two digits.
    std::vector<std::string> dates;

    // The widest text of a list in a font. `ends`: its first and last text measure the same as long as the font draws the
    // same.
    struct Widest {
      std::size_t list = 0; // a line, or lines.size() for the dates
      TextFont font;
      float size = 0.0F;
      std::pair<float, float> ends;
      std::string text;
    };
    mutable std::vector<Widest> widest;
  };

  std::string widestOf(
      Renderer& renderer, const SaidTexts& said, std::size_t list, float size, const TextFont& font
  ) {
    const std::vector<std::string>& texts = list < said.lines.size() ? said.lines[list] : said.dates;
    const auto width = [&](const std::string& text) { return renderer.measureText(text, size, font).width; };
    const std::pair ends{width(texts.front()), width(texts.back())};
    const auto same = [&](const SaidTexts::Widest& kept) {
      return kept.list == list && kept.size == size && kept.font == font;
    };
    auto it = std::ranges::find_if(said.widest, same);
    if (it != said.widest.end() && it->ends == ends) {
      return it->text;
    }
    std::string text = widestOf(renderer, texts, size, font);
    constexpr std::size_t kKept = 8;
    if (it != said.widest.end() || said.widest.size() == kKept) {
      said.widest.erase(it != said.widest.end() ? it : said.widest.begin());
    }
    said.widest.push_back({.list = list, .font = font, .size = size, .ends = ends, .text = text});
    return text;
  }

  // Main thread only.
  const SaidTexts& saidTexts(const Settings& settings, bool hour24) {
    using namespace std::chrono;
    static std::vector<SaidTexts> known;
    Settings all = settings;
    all.date = true;
    const ClockState first = stateAt(all, kReference, hour24);
    Settings timeOnly = settings;
    timeOnly.date = false;
    SaidTexts said{
        .face = settings.face,
        .format = settings.format,
        .timezone = settings.timezone,
        .hour24 = hour24,
        .stacked = settings.stacked,
        .morning = first.time,
        .evening = stateAt(timeOnly, kReference + hours(13), hour24).time,
        .date = first.date,
        .lines = {},
        .dates = {}
    };
    const auto it = std::ranges::find_if(known, [&said](const SaidTexts& kept) {
      return kept.face == said.face
          && kept.format == said.format
          && kept.timezone == said.timezone
          && kept.hour24 == said.hour24
          && kept.stacked == said.stacked
          && kept.morning == said.morning
          && kept.evening == said.evening
          && kept.date == said.date;
    });
    if (it != known.end()) {
      return *it;
    }
    for (int minute = 0; minute < 24 * 60; ++minute) {
      ClockState state = stateAt(timeOnly, kReference + minutes(minute), hour24);
      said.lines.resize(std::max(said.lines.size(), state.clockLines.size()));
      for (std::size_t i = 0; i < state.clockLines.size(); ++i) {
        said.lines[i].push_back(std::move(state.clockLines[i]));
      }
    }
    for (unsigned month = 1; month <= 12; ++month) {
      for (unsigned day = 22; day <= 28; ++day) {
        const sys_days date = 2024y / std::chrono::month(month) / std::chrono::day(day);
        said.dates.push_back(stateAt(all, date + hours(12), hour24).date);
      }
    }
    constexpr std::size_t kKept = 4;
    if (known.size() >= kKept) {
      known.erase(known.begin());
    }
    return known.emplace_back(std::move(said));
  }

  // What the clock says with its widest time of day and its widest date.
  ClockState widestState(Renderer& renderer, const Settings& settings, bool hour24, float scale) {
    if (settings.words) {
      return stateAt(settings, {}, hour24);
    }
    ClockState widest = stateAt(settings, kReference, hour24);
    const SaidTexts& said = saidTexts(settings, hour24);
    const TextFont digits = digitsFont(widest);
    widest.clockLines.clear();
    for (std::size_t line = 0; line < said.lines.size(); ++line) {
      widest.clockLines.push_back(widestOf(renderer, said, line, kRef, digits));
    }
    widest.time = widest.clockLines.front();
    if (!settings.date) {
      return widest;
    }
    widest.date = widestOf(
        renderer, said, said.lines.size(), Tokens::typeTitle2.size * scale, TextFont{.weight = FontWeight::Medium}
    );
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
    float inkHeight = 0.0F;
  };

  ClockPlacement digitsAt(const ClockState& widest, float cap, float fontSize, float scale) {
    return {
        .align = ClockAlign::Start,
        .size = fontSize,
        .lines = static_cast<int>(widest.clockLines.size()),
        .linePitch = cap * pitchOf(widest),
        .scale = scale,
        .dateLine = Tokens::typeTitle2.line * scale,
        .dateSize = Tokens::typeTitle2.size * scale,
        .dateWeight = FontWeight::Medium,
    };
  }

  Measure measure(ClockView& view, Renderer& renderer, const ClockState& widest, float cap, float scale) {
    const std::string_view digits = widest.clockWords ? (desktop_clock::hasDevanagari(widest.time) ? "क" : "H")
        : widest.time.find_first_of("0123456789") != std::string::npos ? "0123456789"
                                                                       : "०१२३४५६७८९";
    const TextMetrics metrics = renderer.measureText(digits, kRef, digitsFont(widest));
    Measure out;
    out.fontSize = cap * kRef / std::max(1.0F, metrics.inkBottom - metrics.inkTop);
    view.layout(renderer, widest, digitsAt(widest, cap, out.fontSize, scale));
    const AuthRect bounds = view.digitsBounds(renderer);
    out.digitsWidth = bounds.w;
    out.inkOffset = bounds.y;
    out.inkHeight = bounds.h;
    out.dateWidth = view.dateBounds().w;
    return out;
  }

  float dateBlock(const ClockState& widest, float scale) {
    return widest.date.empty() ? 0.0F : (Tokens::typeTitle2.line + Tokens::spaceP20) * scale;
  }

  float digitsHeight(const ClockState& widest, float cap) {
    return cap * (1.0F + static_cast<float>(widest.clockLines.size() - 1) * pitchOf(widest));
  }

  // Where a clock stands in a box of width x height: its digits at its size, smaller where the box is, with the date
  // over them and both in its middle, everywhere on the screen: a clock lands where it was held.
  ClockPlacement placeIn(
      ClockView& view, Renderer& renderer, const Settings& settings, const ClockState& widest, float scale, float width,
      float height
  ) {
    float cap = settings.size * scale;
    const float pad = Tokens::spaceP16 * scale;
    if (settings.words) {
      Measure size = measure(view, renderer, widest, cap, scale);
      const auto [w, h] = turned(size.digitsWidth, size.inkHeight, tiltOf(settings));
      const float fit = std::clamp(
          std::min((width - 2.0F * pad) / std::max(1.0F, w), (height - 2.0F * pad) / std::max(1.0F, h)), 0.1F, 1.0F
      );
      if (fit < 1.0F) {
        cap *= fit;
        size = measure(view, renderer, widest, cap, scale);
      }
      ClockPlacement place = digitsAt(widest, cap, size.fontSize, scale);
      place.align = ClockAlign::Centre;
      place.grow = desktop_clock::strokeGrow(settings, cap);
      place.x = std::round(width / 2.0F);
      place.y = std::round((height - size.inkHeight) / 2.0F - size.inkOffset);
      return place;
    }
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
    const float digitsTop = top + date;
    ClockPlacement place = digitsAt(widest, cap, size.fontSize, scale);
    place.align = ClockAlign::Centre;
    place.grow = desktop_clock::strokeGrow(settings, cap);
    place.steadyWidth = size.digitsWidth;
    place.x = std::round(width / 2.0F);
    place.y = std::round(digitsTop - size.inkOffset);
    place.dateY = std::round(top);
    return place;
  }

} // namespace

std::pair<float, float>
clockBox(Renderer& renderer, const desktop_clock::Settings& settings, bool hour24, float scale) {
  const float cap = settings.size * scale;
  const ClockState widest = widestState(renderer, settings, hour24, scale);
  Node root;
  AnimationManager animations;
  ClockView view;
  view.build(root, animations);
  const Measure size = measure(view, renderer, widest, cap, scale);
  const float pad = 2.0F * Tokens::spaceP16 * scale;
  const float grown = 2.0F * desktop_clock::strokeGrow(settings, cap);
  if (settings.words) {
    const auto [w, h] = turned(size.digitsWidth + grown, size.inkHeight + grown, tiltOf(settings));
    return {w + pad, h + pad};
  }
  return {
      std::max(size.digitsWidth + grown, size.dateWidth) + pad,
      dateBlock(widest, scale) + digitsHeight(widest, cap) + grown + pad
  };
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
  m_tilted = m_content->addChild(ui::node({}));
  m_view->build(*m_tilted, *m_animations);
  m_cutInk.build(*m_content, m_onLock ? m_animations : nullptr);
  m_view->setGlassInk(m_dateInk, false);
  m_view->setGlassDrawn(m_drawn);

  auto area = std::make_unique<InputArea>();
  // Words lead nowhere.
  area->setFocusable(!m_settings.words);
  area->setCursorShape(m_settings.words ? CursorShape::Default : CursorShape::Pointer);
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
  if (m_settings.words) {
    return;
  }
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
        m_probe, renderer, m_settings, widest, contentScale(), m_boxWidth, m_boxHeight
    );
  }
  const Frame frame = frameNow();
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
  if (m_shown) {
    m_tilted->setSize(m_shown->frame.width, m_shown->frame.height);
    m_tilted->setRotation(m_shown->frame.tilt);
  }
  m_view->setGlassDrawn(m_drawn || m_cutInk.shown());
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
    draw(renderer, frameNow());
    // Glass is laid out when its worker is done.
    if (m_shown && m_shown->frame.state == m_state) {
      requestLayout();
    }
  }
  schedule();
}

DesktopGlassClock::Frame DesktopGlassClock::frameNow() const {
  return {m_state, *m_place, m_settings.words ? tiltOf(m_settings) : 0.0F, m_boxWidth, m_boxHeight};
}

void DesktopGlassClock::draw(Renderer& renderer, const Frame& frame) {
  m_wanted = frame;
  // Ink needs a coverage only for what may stand in front of it.
  if (!frame.state.clockGlass && !m_settings.behind) {
    m_shown = Shown{.frame = frame, .mask = {}, .shape = {}};
    m_inkStale = true;
    return;
  }
  if (m_drawing) {
    return;
  }
  m_drawing = true;
  // On the lock screen it shares its glass with the clock, which has one size of pixel.
  const bool moving = m_rest.active() && !m_onLock && frame.state.clockGlass;
  if (!m_shown || m_shown->frame != frame) {
    m_rest.start(moving_glass::kRest, [this] {
      if (m_shown && m_shown->coarse) {
        m_wanted.reset();
        requestLayout();
      }
    });
  }
  m_probeRoot->rebindRenderer(renderer);
  m_probe.layout(renderer, frame.state, frame.place);
  ClockState covered = frame.state;
  covered.clockGlass = true;
  BlockingPool::instance().run<Shown>(
      m_alive,
      [frame, moving, mask = m_probe.maskJob(renderer, covered)] {
        Shown shown{
            .frame = frame,
            .mask = turnedMask(mask(), frame.tilt, frame.width * 0.5F, frame.height * 0.5F),
            .shape = {}
        };
        if (shown.mask.alpha.empty()) {
          return shown;
        }
        if (frame.state.clockGlass) {
          if (moving) {
            const int across = shown.mask.pixelWidth;
            shown.mask = coarser(shown.mask, moving_glass::kMostPixels);
            shown.coarse = shown.mask.pixelWidth != across;
          }
          shown.shape = glassShape(shown.mask);
        } else {
          shown.mask = CutInk::padded(shown.mask, frame.place.scale);
          shown.halo = CutInk::haloOf(shown.mask, frame.place.scale);
        }
        return shown;
      },
      [this](Shown shown) {
        m_drawing = false;
        if (!m_visible) {
          return;
        }
        // Behind a moving slider it is not the newest: it shows on the way there, and the layout asks for the next.
        if (m_wanted != shown.frame || (shown.coarse && !m_rest.active())) {
          m_wanted.reset();
        }
        m_shown = std::move(shown);
        m_inkStale = true;
        requestLayout();
      }
  );
}

void DesktopGlassClock::schedule() {
  m_timer.stop();
  if (m_visible && !m_paused && !m_sample && !m_settings.words) {
    // Just past the minute, so the time read then is the new one.
    m_timer.start(
        desktop_clock::untilNextMinute(std::chrono::system_clock::now()) + std::chrono::milliseconds(20),
        [this] { requestUpdate(); }
    );
  }
}

std::vector<DesktopWidget::BackgroundRect> DesktopGlassClock::drawnRects() const {
  std::vector<BackgroundRect> parts;
  if (!m_shown) {
    return parts;
  }
  for (const AuthRect& part : {m_digits, m_dateArea}) {
    if (!part.empty()) {
      parts.push_back(upright(m_shown->frame, part));
    }
  }
  return parts;
}

DesktopWidget::BackgroundRect DesktopGlassClock::upright(const Frame& frame, const AuthRect& part) {
  const float across = std::abs(std::cos(frame.tilt));
  const float along = std::abs(std::sin(frame.tilt));
  // Turned about the middle of the box: the upright box round it.
  const float dx = part.x + part.w * 0.5F - frame.width * 0.5F;
  const float dy = part.y + part.h * 0.5F - frame.height * 0.5F;
  const float x = frame.width * 0.5F + dx * std::cos(frame.tilt) - dy * std::sin(frame.tilt);
  const float y = frame.height * 0.5F + dx * std::sin(frame.tilt) + dy * std::cos(frame.tilt);
  const float width = part.w * across + part.h * along;
  const float height = part.w * along + part.h * across;
  return {x - width * 0.5F, y - height * 0.5F, width, height};
}

void DesktopGlassClock::setShown(bool shown) {
  if (shown == m_visible) {
    return;
  }
  m_visible = shown;
  if (!shown) {
    m_timer.stop();
    m_rest.stop();
    m_wanted.reset();
    m_shown.reset();
    m_front.clear();
    dropInk();
    return;
  }
  requestLayout();
}

void DesktopGlassClock::setPaused(bool paused) {
  if (std::exchange(m_paused, paused) == paused) {
    return;
  }
  if (paused) {
    m_timer.stop();
  } else {
    requestUpdate();
  }
}

void DesktopGlassClock::syncAccessible() {
  m_area->setAccessible(
      {.role = m_settings.words ? AccessibleRole::Label : AccessibleRole::Button,
       .name = desktop_clock::spokenText(m_settings, std::chrono::system_clock::now(), hour24()),
       .actionName = m_settings.words ? "" : "press"}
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
  Color digits = m_state.clockInk != 0 ? rgbaHex(m_state.clockInk) : lock_ink::ink1();
  if (m_state.clockTint || m_state.clockGlass) {
    digits.a *= ClockView::kTintShare;
  }
  // The time has to be read at a glance; the user's own words may be as quiet as they chose.
  const float contrast = m_settings.words ? 2.3F : 3.0F;
  // Glass digits are marked by their own rim and shadow.
  const float inkHalo = m_drawn ? 0.0F : halo(m_digits, digits, contrast);
  if (std::exchange(m_inkHalo, inkHalo) != inkHalo) {
    m_inkStale = true;
  }
  // An ink that is cut has its halo cut with it.
  const bool cut = m_cutInk.shown();
  m_view->setHalo(
      cut ? 0.0F : inkHalo, darkDate ? 0.0F : halo(m_dateArea, lock_ink::ink1(), 4.5F)
  );
}

void DesktopGlassClock::setInkWhole(bool whole) {
  m_cutInk.setWhole(whole);
  // It may move now.
  requestFrameTick();
}

GlassCoverage DesktopGlassClock::placed(GlassCoverage mask) const {
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_content, x, y);
  mask.x += static_cast<int>(std::lround(x));
  mask.y += static_cast<int>(std::lround(y));
  return mask;
}

GlassCoverage DesktopGlassClock::clockGlassMask(Renderer& /*renderer*/) const {
  return m_shown && m_shown->frame.state.clockGlass && !m_shown->mask.alpha.empty() ? placed(m_shown->mask)
                                                                                    : GlassCoverage{};
}

GlassCoverage DesktopGlassClock::inkMask() const {
  return m_shown && !m_shown->frame.state.clockGlass && !m_shown->mask.alpha.empty() ? placed(m_shown->mask)
                                                                                     : GlassCoverage{};
}

void DesktopGlassClock::setInkFront(Renderer& renderer, std::vector<std::uint8_t> front) {
  if (!m_view || (front == m_front && !m_inkStale)) {
    return;
  }
  m_front = std::move(front);
  m_inkStale = false;
  drawInk(renderer);
}

void DesktopGlassClock::drawInk(Renderer& renderer) {
  if (!m_shown || m_shown->frame.state.clockGlass || m_front.empty()) {
    dropInk();
    return;
  }
  const ClockState& state = m_shown->frame.state;
  Color ink = state.clockInk != 0 ? rgbaHex(state.clockInk) : lock_ink::ink1();
  if (state.clockTint) {
    ink.a *= ClockView::kTintShare;
  }
  m_cutInk.draw(renderer, m_shown->mask, m_shown->halo, m_front, {.colour = ink, .halo = m_inkHalo});
  m_view->setGlassDrawn(m_drawn || m_cutInk.shown());
  updateHalo();
}

void DesktopGlassClock::dropInk() {
  if (m_cutInk.shown()) {
    m_cutInk.drop();
    m_view->setGlassDrawn(m_drawn);
    updateHalo();
  }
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

std::vector<DesktopWidget::BackgroundRect> DesktopGlassClock::inkRects() const {
  std::vector<BackgroundRect> parts = drawnRects();
  if (m_drawn && !m_digits.empty() && !parts.empty()) {
    parts.erase(parts.begin());
  }
  return parts;
}

std::optional<std::vector<DesktopWidget::BackgroundRect>> DesktopGlassClock::paintedRects() const {
  if (!m_drawn || !m_shown || !m_view || m_cutInk.shown()) {
    return std::nullopt;
  }
  const std::optional<AuthRect> date = m_view->paintedDate();
  if (!date) {
    return std::nullopt;
  }
  return date->empty() ? std::vector<BackgroundRect>{} : std::vector{upright(m_shown->frame, *date)};
}

void DesktopGlassClock::setClockGlassDrawn(bool drawn) {
  if (drawn == m_drawn) {
    return;
  }
  m_drawn = drawn;
  if (m_view) {
    m_view->setGlassDrawn(drawn || m_cutInk.shown());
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
