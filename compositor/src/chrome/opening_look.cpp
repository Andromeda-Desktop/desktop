#include "chrome/opening_look.h"

#include "core/log.h"
#include "output/output.h"
#include "scene/adapt_hold.h"
#include "wlr.h"

extern "C" {
#include <andromedafx/render/backdrop_probe.h>
}

#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    constexpr Logger kLog("glass");

    // The look is over and saw nothing. Spelled out: std::optional(std::optional<float>()) is a copy, with no answer.
    constexpr std::optional<std::optional<float>> kNothing{std::in_place};
  }

  void OpeningLook::start(Output* output, const wlr_box& behind) {
    if (running() || output == nullptr) {
      return;
    }
    m_since = std::chrono::steady_clock::now();
    m_behind = behind;
    if (m_probe == nullptr) {
      m_probe = fx_backdrop_probe_create(output->wlr()->renderer);
    }
    m_sampled = output->sampleLastFrame(m_probe, m_behind) == Output::FrameSample::Started;
    output->pollBackdropsIn(1);
  }

  std::optional<float> OpeningLook::poll(Output* output, std::optional<float> nothing) {
    if (!running()) {
      return std::nullopt;
    }
    std::optional<std::optional<float>> answer = output != nullptr ? measure(output) : kNothing;
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - *m_since;
    if (took > kLimit) {
      answer = kNothing;
    }
    if (!answer) {
      output->pollBackdropsIn(1);
      return std::nullopt;
    }
    const std::optional<float> bright = answer->has_value() ? *answer : nothing;
    kLog.debug(
        "opening glass at {},{} {}x{}: brightness {:.2f}{} after {:.1f} ms", m_behind.x, m_behind.y, m_behind.width,
        m_behind.height, bright.value_or(0.0F), answer->has_value() ? "" : " (nothing seen)", took.count()
    );
    reset();
    return bright;
  }

  std::optional<std::optional<float>> OpeningLook::measure(Output* output) {
    if (!m_sampled) {
      const Output::FrameSample sample = output->sampleLastFrame(m_probe, m_behind);
      m_sampled = sample == Output::FrameSample::Started;
      return sample == Output::FrameSample::None ? kNothing : std::nullopt;
    }
    fx_backdrop_luminance luminance{};
    if (!fx_backdrop_probe_poll(m_probe, &luminance)) {
      return fx_backdrop_probe_pending(m_probe) ? std::nullopt : kNothing;
    }
    std::vector<adapt::Patch> patches;
    for (const float sample : luminance.samples) {
      patches.push_back({.brightness = sample, .area = 1.0F});
    }
    return std::optional<std::optional<float>>(std::in_place, adapt::brightOver(patches));
  }

  void OpeningLook::reset() {
    fx_backdrop_probe_destroy(std::exchange(m_probe, nullptr));
    m_since.reset();
  }

} // namespace andromeda
