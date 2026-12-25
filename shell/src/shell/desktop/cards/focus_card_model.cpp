#include "shell/desktop/cards/focus_card_model.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

namespace desktop_cards {

  namespace {

    using std::chrono::milliseconds;
    using std::chrono::seconds;

    milliseconds leftOf(const focus_timer::Running& run, focus_timer::TimePoint now) {
      return std::clamp<milliseconds>(
          std::chrono::ceil<milliseconds>(run.end - now), milliseconds::zero(), run.length
      );
    }

    void show(FocusCardData& card, milliseconds left, seconds length) {
      const auto total = std::chrono::ceil<seconds>(left).count();
      card.hours = total >= 3600;
      card.time = card.hours ? std::format("{}:{:02}:{:02}", total / 3600, total / 60 % 60, total % 60)
                             : std::format("{}:{:02}", total / 60, total % 60);
      if (card.phase != FocusPhase::Idle && left > milliseconds::zero()) {
        const double share = std::chrono::duration<double>(left) / std::chrono::duration<double>(length);
        card.lit = std::clamp(static_cast<int>(std::lround(share * kFocusTicks)), 1, kFocusTicks);
      }
    }

  } // namespace

  seconds focusLength(std::int64_t minutes) {
    return std::chrono::minutes{std::clamp<std::int64_t>(
        minutes, focus_timer::kMinLength.count(), focus_timer::kMaxLength.count()
    )};
  }

  FocusCardData focusCard(const focus_timer::State& state, seconds length, focus_timer::TimePoint now) {
    struct Visitor {
      seconds length;
      focus_timer::TimePoint now;

      FocusCardData operator()(const focus_timer::Idle&) const {
        FocusCardData card;
        show(card, length, length);
        return card;
      }
      FocusCardData operator()(const focus_timer::Running& run) const {
        FocusCardData card{.phase = FocusPhase::Running};
        show(card, leftOf(run, now), run.length);
        return card;
      }
      FocusCardData operator()(const focus_timer::Paused& paused) const {
        FocusCardData card{.phase = FocusPhase::Paused};
        show(card, paused.left, paused.length);
        return card;
      }
    };
    return std::visit(Visitor{length, now}, state);
  }

  std::optional<milliseconds> focusNextChange(const focus_timer::State& state, focus_timer::TimePoint now) {
    const auto* run = std::get_if<focus_timer::Running>(&state);
    if (run == nullptr) {
      return std::nullopt;
    }
    const milliseconds left = leftOf(*run, now);
    if (left <= milliseconds::zero()) {
      return std::nullopt;
    }
    const milliseconds into = left % seconds{1};
    return into == milliseconds::zero() ? milliseconds{seconds{1}} : into;
  }

  focus_timer::Event focusPress(const focus_timer::State& state, seconds length) {
    struct Visitor {
      seconds length;

      focus_timer::Event operator()(const focus_timer::Idle&) const { return focus_timer::Start{length}; }
      focus_timer::Event operator()(const focus_timer::Running&) const { return focus_timer::Pause{}; }
      focus_timer::Event operator()(const focus_timer::Paused&) const { return focus_timer::Resume{}; }
    };
    return std::visit(Visitor{length}, state);
  }

  float focusGlowAlpha(float distance) {
    // The mockup's stops: 0.62 at the centre, 0.26 at 35 % of the radius, nothing at its edge.
    constexpr float kMiddle = 0.35F * kFocusGlowRadius;
    if (distance <= kMiddle) {
      return std::lerp(0.62F, 0.26F, std::max(distance, 0.0F) / kMiddle);
    }
    return std::lerp(0.26F, 0.0F, std::min(1.0F, (distance - kMiddle) / (kFocusGlowRadius - kMiddle)));
  }

  float focusGlowUnder(float x, float y, float width, float height) {
    float strongest = 0.0F;
    for (int tick = 0; tick < kFocusTicks; ++tick) {
      const float angle = static_cast<float>(tick) * 2.0F * std::numbers::pi_v<float> / kFocusTicks;
      const float centreX = kFocusCentre + std::sin(angle) * kFocusGlowRing;
      const float centreY = kFocusCentre - std::cos(angle) * kFocusGlowRing;
      const float dx = centreX - std::clamp(centreX, x, x + width);
      const float dy = centreY - std::clamp(centreY, y, y + height);
      strongest = std::max(strongest, focusGlowAlpha(std::hypot(dx, dy)));
    }
    return strongest;
  }

} // namespace desktop_cards
