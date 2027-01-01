#include "shell/bar/widgets/show_desktop_widget.h"

#include "i18n/i18n.h"
#include "platform/input_events.h"
#include "render/animation/motion_service.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <memory>
#include <utility>

namespace {
  // The logo's eye beside symbols of 16. Its line and its smile are heavier than in the logo, to read at this size.
  constexpr float kEyeWidth = 28.0F;
  constexpr float kEyeHeight = 14.0F;
  constexpr float kEyeLine = 1.6F;
  constexpr float kSmileSize = 18.0F;
  constexpr float kPupilWidth = 2.8F;
  constexpr float kPupilHeight = 6.0F;
  constexpr float kPupilClosed = 1.8F;
  constexpr float kPupilOffset = 5.6F; // from the middle of the eye to the middle of a pupil
  // How far the pupils go: along the eye's length and across it.
  constexpr float kLookLong = 3.4F;
  constexpr float kLookShort = 1.2F;
  constexpr float kWideWidth = 4.6F;
  constexpr float kWideHeight = 7.6F;
  constexpr float kSleepyWidth = 5.2F;
  constexpr float kLidWidth = 6.2F;
  constexpr float kLidHeight = 1.6F;
  constexpr float kFlatDrop = 1.6F; // shut eyes lie lower: they sleep
  constexpr float kHappyRise = 1.0F;
  // The middle of a banner, from the trailing end of the screen (notifications come there, on the bar's side).
  constexpr float kBannerMiddle = 200.0F;
  // A place or a size of the drawing is there when it is this near.
  constexpr Threshold kNear = [] {
    Threshold near = Unit::Px;
    near.value = 0.05F;
    return near;
  }();
  // The logo's own colours, the same in light and dark.
  constexpr Color kVisor = rgba(0.055F, 0.055F, 0.075F, 1.0F);
  constexpr Color kRim = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  constexpr Color kLight = rgba(0.486F, 0.961F, 0.902F, 1.0F);

  double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  bool withoutMotion() { return MotionService::instance().reduced() || !MotionService::instance().enabled(); }
} // namespace

ShowDesktopWidget::ShowDesktopWidget(std::string_view barPosition, BarEyeFeed* feed, Options options)
    : m_feed(options.moves ? feed : nullptr), m_mind(options.moves), m_moves(options.moves),
      m_verticalBar(barPosition == "left" || barPosition == "right"),
      m_inward(barPosition == "right" || barPosition == "bottom" ? -1.0F : 1.0F) {
  m_parts[PupilWidth] = {.value = kPupilWidth, .target = kPupilWidth};
  m_parts[PupilHeight] = {.value = kPupilHeight, .target = kPupilHeight};
}

void ShowDesktopWidget::create() {
  auto area = ui::inputArea({});
  const std::string name = i18n::tr("settings.gestures.actions.show-desktop");
  area->setTooltip(name);
  area->setAccessible({.role = AccessibleRole::Button, .name = name, .actionName = "press"});
  area->setOnEnter([this](const InputArea::PointerData&) { setHovered(true); });
  area->setOnLeave([this] { setHovered(false); });
  area->addChild(ui::box({.out = &m_visor, .fill = fixedColorSpec(kVisor)}));
  area->addChild(ui::glyph({.out = &m_smile, .glyph = "andromeda-eyes-smile", .color = fixedColorSpec(kLight)}));
  area->addChild(ui::glyph({.out = &m_happy, .glyph = "andromeda-eyes-happy", .color = fixedColorSpec(kLight)}));
  for (std::array<Box*, 2>* pair : {&m_pupils, &m_lids}) {
    for (Box*& box : *pair) {
      area->addChild(ui::box({.out = &box, .fill = fixedColorSpec(kLight)}));
    }
  }
  setRoot(std::move(area));
  if (m_feed != nullptr) {
    m_news = m_feed->news().connect([this](BarEyeFeed::News news) { onNews(news); });
    syncStill();
    m_mind.prompt(m_feed->promptOpen(), nowMs());
  }
}

void ShowDesktopWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  auto* node = root();
  if (node == nullptr) {
    return;
  }
  // A bar that stands on its side may be narrower than the eye.
  const float air = 2.0F * Tokens::spaceP2 * m_contentScale;
  m_unit = m_verticalBar ? std::min(m_contentScale, std::max(0.0F, containerWidth - air) / kEyeWidth) : m_contentScale;
  m_length = m_verticalBar ? containerHeight : containerWidth;
  const float pixel = 1.0F / std::max(0.1F, renderer.renderScale());
  const auto whole = [pixel](float value) { return std::round(value / pixel) * pixel; };
  const auto missing = [&](const std::optional<float>& room) {
    return room.has_value() ? std::max(0.0F, Tokens::spaceP12 * m_contentScale - *room) : 0.0F;
  };

  const float width = whole(kEyeWidth * m_unit);
  const float height = whole(kEyeHeight * m_unit);
  const float before = whole(missing(m_roomBefore));
  const float ends = before + missing(m_roomAfter);
  node->setSize(m_verticalBar ? containerWidth : width + ends, m_verticalBar ? height + ends : containerHeight);

  const float x = m_verticalBar ? whole((containerWidth - width) * 0.5F) : before;
  const float y = m_verticalBar ? before : whole((containerHeight - height) * 0.5F);
  m_visor->setPosition(x, y);
  m_visor->setSize(width, height);
  m_visor->setRadius(height * 0.5F);
  m_visor->setBorder(fixedColorSpec(kRim), std::max(pixel, kEyeLine * m_unit));
  for (Glyph* eyes : {m_smile, m_happy}) {
    eyes->setGlyphSize(kSmileSize * m_unit);
    eyes->measure(renderer);
    eyes->setPosition(
        x + (width - eyes->width()) * 0.5F,
        y + (height - eyes->height()) * 0.5F - (eyes == m_happy ? kHappyRise * m_unit : 0.0F)
    );
  }
  apply();
}

void ShowDesktopWidget::placed() { m_mind.setPlace(barEyePlace(middleAlong(), m_length)); }

float ShowDesktopWidget::middleAlong() const {
  if (m_visor == nullptr) {
    return 0.0F;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_visor, m_visor->width() * 0.5F, m_visor->height() * 0.5F, x, y);
  return m_verticalBar ? y : x;
}

// The bar draws the new minute anyway; the eye takes that moment to look around.
void ShowDesktopWidget::doUpdate(Renderer& /*renderer*/) {
  if (!m_moves) {
    return;
  }
  const auto now = std::chrono::system_clock::now();
  const auto minute = std::chrono::floor<std::chrono::minutes>(now).time_since_epoch().count();
  if (const auto last = std::exchange(m_minute, minute); last == minute || last == 0) {
    return;
  }
  const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
  std::tm local{};
  localtime_r(&seconds, &local);
  syncStill();
  m_mind.minute(local.tm_hour, nowMs());
  follow();
}

bool ShowDesktopWidget::onPointerEvent(const PointerEvent& event) {
  if (!m_moves || event.touch) {
    return false;
  }
  if (event.type == PointerEvent::Type::Leave) {
    m_mind.pointerLeft(nowMs());
    follow();
  } else if (event.type == PointerEvent::Type::Enter || event.type == PointerEvent::Type::Motion) {
    if (event.type == PointerEvent::Type::Enter) {
      syncStill();
    }
    const auto along = static_cast<float>(m_verticalBar ? event.sy : event.sx);
    m_mind.pointer(barEyeAim(along - middleAlong(), m_contentScale), nowMs());
    follow();
  }
  return false;
}

void ShowDesktopWidget::onNews(BarEyeFeed::News news) {
  const double now = nowMs();
  syncStill();
  switch (news) {
  case BarEyeFeed::News::Resting:
    m_mind.resting(true, now);
    break;
  case BarEyeFeed::News::Active:
    m_mind.resting(false, now);
    break;
  case BarEyeFeed::News::Notice: {
    // A bar on its side has the banner across from it, at the top.
    const float at = m_verticalBar ? 0.0F : m_length - kBannerMiddle * m_contentScale;
    const float along = barEyeAim(at - middleAlong(), m_contentScale);
    m_mind.notice(along, m_verticalBar || std::abs(along) < 0.5F ? 1.0F : 0.6F, now);
    break;
  }
  case BarEyeFeed::News::Prompt:
    m_mind.prompt(m_feed->promptOpen(), now);
    break;
  case BarEyeFeed::News::Done:
    m_mind.done(now);
    break;
  }
  follow();
}

void ShowDesktopWidget::setPaused(bool paused) {
  if (m_moves && std::exchange(m_paused, paused) != paused) {
    syncStill();
    follow();
  }
}

void ShowDesktopWidget::syncStill() {
  m_mind.setStill(m_paused || withoutMotion() || (m_feed != nullptr && m_feed->quiet()), nowMs());
}

void ShowDesktopWidget::follow() {
  if (const auto at = m_mind.wakeAt(); at.has_value()) {
    // Rounded up: a timer that ends early would find nothing to do and run again.
    const double wait = std::max(0.0, std::ceil(*at - nowMs()));
    m_timer.start(std::chrono::milliseconds(static_cast<std::int64_t>(wait)), [this] {
      m_mind.advance(nowMs());
      follow();
    });
  } else {
    m_timer.stop();
  }
  const BarEyePose pose = m_mind.pose();
  if (std::exchange(m_shown, pose) == pose || m_visor == nullptr) {
    return;
  }

  struct Look {
    float open = 1.0F;
    float happy = 0.0F;
    float flat = 0.0F;
    float lid = 0.0F;
    float width = kPupilWidth;
    float height = kPupilHeight;
    float drop = 0.0F;
  };
  Look look;
  const auto* sizes = &Tokens::springSnap;
  switch (pose.face) {
  case BarEyeFace::Smile:
    look.open = 0.0F;
    break;
  case BarEyeFace::Open:
    break;
  case BarEyeFace::Wide:
    look.width = kWideWidth;
    look.height = kWideHeight;
    sizes = &Tokens::springRelease;
    break;
  case BarEyeFace::Sleepy:
    look.lid = 0.44F;
    look.width = kSleepyWidth;
    look.drop = 0.5F;
    sizes = &Tokens::springMorph;
    break;
  case BarEyeFace::Heavy:
    look.lid = 0.64F;
    look.width = kSleepyWidth;
    look.drop = 0.8F;
    sizes = &Tokens::springMorph;
    break;
  case BarEyeFace::Asleep:
    look.flat = 1.0F;
    look.drop = kFlatDrop;
    sizes = &Tokens::springMorph;
    break;
  case BarEyeFace::Shut:
    look.flat = 1.0F;
    break;
  case BarEyeFace::Happy:
    look.open = 0.0F;
    look.happy = 1.0F;
    break;
  }
  const float along = pose.along * (m_verticalBar ? kLookShort : kLookLong);
  const float inward = pose.inward * m_inward * kLookShort;
  const auto fades = [this](Part part, float target) {
    moveTo(part, target, Style::spring(Tokens::springFade), Unit::Opacity);
  };
  fades(Open, look.open);
  fades(Happy, look.happy);
  fades(Flat, look.flat);
  moveTo(Lid, look.lid, Style::spring(*sizes), Unit::Scale);
  moveTo(PupilWidth, look.width, Style::spring(*sizes), kNear);
  moveTo(PupilHeight, look.height, Style::spring(*sizes), kNear);
  moveTo(LookX, m_verticalBar ? inward : along, Style::spring(*sizes), kNear);
  moveTo(LookY, (m_verticalBar ? along : inward) + look.drop, Style::spring(*sizes), kNear);
  if (pose.blinks != m_blinks) {
    m_blinks = pose.blinks;
    blink();
  }
  requestRedraw();
}

void ShowDesktopWidget::moveTo(Part part, float target, const desk::motion::SpringConfig& spring, Threshold unit) {
  Moving& moving = m_parts[part];
  if (moving.target == target && (moving.anim != 0 || moving.value == target)) {
    return;
  }
  moving.target = target;
  if (m_animations == nullptr) {
    moving.value = target;
    apply();
    return;
  }
  moving.anim = m_animations->drive(
      moving.anim, moving.value, target, spring,
      [this, &moving](float value) {
        moving.value = value;
        apply();
        requestRedraw();
      },
      [&moving] { moving.anim = 0; }, this, 0.0F, unit, true
  );
}

// The eye shuts at once and opens again. Without motion it opens in the same frame, so nothing flickers.
void ShowDesktopWidget::blink() {
  Moving& open = m_parts[Open];
  if (m_animations != nullptr && open.anim != 0) {
    m_animations->cancel(open.anim);
    open.anim = 0;
  }
  open.value = 0.0F;
  open.target = 0.0F;
  apply();
  moveTo(Open, 1.0F, Style::spring(Tokens::springFade), Unit::Opacity);
}

void ShowDesktopWidget::apply() {
  const auto part = [this](Part which) { return m_parts[which].value; };
  const float open = std::clamp(part(Open), 0.0F, 1.0F);
  const float happy = std::clamp(part(Happy), 0.0F, 1.0F);
  const float flat = std::clamp(part(Flat), 0.0F, 1.0F);
  // The smile leaves in the first half; the pupils come before it is gone and grow from its line. Happy eyes come the
  // same way, after whatever was there.
  const float others = std::clamp(1.0F - 2.0F * happy, 0.0F, 1.0F);
  m_smile->setOpacity(std::clamp(1.0F - 2.0F * open, 0.0F, 1.0F) * others);
  m_happy->setVisible(happy > 0.5F);
  m_happy->setOpacity(std::clamp(2.0F * happy - 1.0F, 0.0F, 1.0F));

  const float shown = std::clamp((open - 0.2F) / 0.4F, 0.0F, 1.0F) * others;
  const float width = std::lerp(std::max(0.4F, part(PupilWidth)), kLidWidth, flat);
  const float height = std::lerp(std::lerp(kPupilClosed, part(PupilHeight), open), kPupilClosed, flat);
  const float lid = std::clamp(part(Lid), 0.0F, 0.8F);
  // A lid cuts the pupil from above and lies on the cut.
  const float cut = height * lid;
  const float lidShown = std::clamp(lid * 3.0F, 0.0F, 1.0F);
  const float lidWidth = std::lerp(width, kLidWidth, lidShown);
  const float round = std::min(width, height) * 0.5F;
  const float middleX = m_visor->x() + m_visor->width() * 0.5F + part(LookX) * m_unit;
  const float top = m_visor->y() + m_visor->height() * 0.5F + (part(LookY) - height * 0.5F + cut) * m_unit;
  for (std::size_t i = 0; i < m_pupils.size(); ++i) {
    const float x = middleX + (i == 0 ? -kPupilOffset : kPupilOffset) * m_unit;
    Box* pupil = m_pupils[i];
    pupil->setVisible(shown > 0.0F);
    pupil->setOpacity(shown);
    pupil->setSize(width * m_unit, (height - cut) * m_unit);
    const float upper = std::max(0.0F, round - cut) * m_unit;
    const float lower = std::min(round, height - cut) * m_unit;
    pupil->setRadii(Radii(upper, upper, lower, lower));
    pupil->setPosition(x - width * 0.5F * m_unit, top);
    Box* over = m_lids[i];
    over->setVisible(shown > 0.0F && lidShown > 0.0F);
    over->setOpacity(shown * lidShown);
    over->setSize(lidWidth * m_unit, kLidHeight * m_unit);
    over->setRadius(kLidHeight * 0.5F * m_unit);
    over->setPosition(x - lidWidth * 0.5F * m_unit, top + (0.3F - kLidHeight * 0.5F) * m_unit);
  }
}

void ShowDesktopWidget::setHovered(bool hovered) {
  m_hovered = hovered;
  m_mind.hover(hovered, nowMs());
  follow();
}

// A press is answered with a blink.
void ShowDesktopWidget::onGestureDispatch(
    noctalia::bar::Gesture /*gesture*/, const noctalia::bar::WidgetAction& /*action*/
) {
  if (m_hovered) {
    blink();
  }
}
