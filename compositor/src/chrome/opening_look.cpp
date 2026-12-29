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

  std::optional<float> OpeningLook::poll(Output* output) {
    if (!running()) {
      return std::nullopt;
    }
    std::optional<float> bright = output != nullptr ? measure(output) : 0.0F;
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - *m_since;
    if (took > kLimit) {
      bright = 0.0F;
    }
    if (bright) {
      kLog.debug(
          "opening glass at {},{} {}x{}: brightness {:.2f} after {:.1f} ms", m_behind.x, m_behind.y, m_behind.width,
          m_behind.height, *bright, took.count()
      );
      reset();
    } else {
      output->pollBackdropsIn(1);
    }
    return bright;
  }

  std::optional<float> OpeningLook::measure(Output* output) {
    if (!m_sampled) {
      const Output::FrameSample sample = output->sampleLastFrame(m_probe, m_behind);
      m_sampled = sample == Output::FrameSample::Started;
      return sample == Output::FrameSample::None ? std::optional(0.0F) : std::nullopt;
    }
    fx_backdrop_luminance luminance{};
    if (!fx_backdrop_probe_poll(m_probe, &luminance)) {
      return fx_backdrop_probe_pending(m_probe) ? std::nullopt : std::optional(0.0F);
    }
    std::vector<adapt::Patch> patches;
    for (const float sample : luminance.samples) {
      patches.push_back({.brightness = sample, .area = 1.0F});
    }
    return adapt::brightOver(patches);
  }

  void OpeningLook::reset() {
    fx_backdrop_probe_destroy(std::exchange(m_probe, nullptr));
    m_since.reset();
  }

} // namespace andromeda
