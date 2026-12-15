#include "wayland/frame_stats.h"

#include "core/log.h"
#include "presentation-time-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace {
  constexpr Logger kLog("frame-stats");

  bool trace() {
    static const bool on = [] {
      const char* env = std::getenv("DESK_FRAME_STATS");
      return env != nullptr && std::string_view(env) == "trace";
    }();
    return on;
  }

  std::string outputName(OutputId id) {
    return id == OutputId::None ? "n/a" : std::to_string(std::to_underlying(id));
  }

  void handlePresented(
      void* data, struct wp_presentation_feedback* feedback, std::uint32_t secHi, std::uint32_t secLo, std::uint32_t nsec,
      std::uint32_t refresh, std::uint32_t seqHi, std::uint32_t seqLo, std::uint32_t flags
  ) {
    const std::uint64_t sec = (static_cast<std::uint64_t>(secHi) << 32U) | secLo;
    const std::uint64_t seq = (static_cast<std::uint64_t>(seqHi) << 32U) | seqLo;
    static_cast<FrameStats*>(data)->onPresented(
        feedback, {.timeNs = sec * 1'000'000'000ULL + nsec, .refreshNs = refresh, .sequence = seq}, flags
    );
  }

  void handleDiscarded(void* data, struct wp_presentation_feedback* feedback) {
    static_cast<FrameStats*>(data)->onDiscarded(feedback);
  }

  void handleSyncOutput(void* data, struct wp_presentation_feedback* feedback, wl_output* output) {
    static_cast<FrameStats*>(data)->onSyncOutput(feedback, output);
  }

  const wp_presentation_feedback_listener kListener = {
      .sync_output = handleSyncOutput,
      .presented = handlePresented,
      .discarded = handleDiscarded,
  };
} // namespace

bool FrameStats::enabled() {
  static const bool on = [] {
    const char* env = std::getenv("DESK_FRAME_STATS");
    return env != nullptr && env[0] != '\0' && env[0] != '0';
  }();
  return on;
}

FrameStats::FrameStats(wp_presentation* presentation, wl_surface* surface, std::string name, OutputLookup outputId)
    : m_presentation(presentation), m_outputId(std::move(outputId)), m_surface(surface), m_name(std::move(name)) {}

FrameStats::~FrameStats() {
  for (const auto& frame : m_pending) {
    if (frame.feedback) {
      wp_presentation_feedback_destroy(frame.feedback);
    }
  }
  if (m_active) {
    kLog.info("incomplete {}#{} swap_attempts {} pending {} missed n/a", m_name, m_run, m_cpu.size(), m_pending.size());
  }
}

void FrameStats::beginFrame(bool animating) {
  // Once the run ends, only its pending frames count; a surface that keeps repainting must not hold the run open.
  if ((!m_active && !animating) || (m_active && m_ending)) {
    m_frameInRun = false;
    return;
  }
  if (!m_active) {
    m_active = true;
    m_ending = false;
    m_cpu.clear();
    m_results = {};
    m_idleTick = false;
    ++m_run;
  }
  m_ending = m_ending || !animating;
  m_frameInRun = true;
  auto* feedback = m_presentation ? wp_presentation_feedback(m_presentation, m_surface) : nullptr;
  if (feedback && wp_presentation_feedback_add_listener(feedback, &kListener, this) != 0) {
    wp_presentation_feedback_destroy(feedback);
    feedback = nullptr;
  }
  m_pending.push_back({feedback, m_cpu.size() + 1, std::exchange(m_idleTick, false)});
}

void FrameStats::dropFrame() {
  if (!m_frameInRun || m_pending.empty()) {
    return;
  }
  if (auto* feedback = m_pending.back().feedback) {
    wp_presentation_feedback_destroy(feedback);
  }
  m_pending.pop_back();
  m_idleTick = true;
  m_frameInRun = false;
  m_cpuMs = 0.0F;
  finishIfDone();
}

void FrameStats::stateCommit() {
  if (!m_pending.empty() && !m_frameInRun) {
    m_pending.back().beforeStateCommit = true;
  }
}

void FrameStats::idleTick() {
  if (m_active) {
    m_idleTick = true;
  }
}

void FrameStats::endFrame() {
  if (m_frameInRun) {
    m_cpu.push_back(m_cpuMs);
    if (trace()) {
      kLog.info("swap_attempt {}#{} surface {} frame {} cpu_ms {:.2f}", m_name, m_run,
                wl_proxy_get_id(reinterpret_cast<wl_proxy*>(m_surface)), m_cpu.size(), m_cpuMs);
    }
    if (!m_pending.empty() && !m_pending.back().feedback) {
      m_pending.pop_back();
    }
  }
  m_cpuMs = 0.0F;
  m_frameInRun = false;
  finishIfDone();
}

void FrameStats::onSyncOutput(struct wp_presentation_feedback* feedback, wl_output* output) {
  const auto id = m_outputId(output);
  if (id != OutputId::None) {
    auto it = std::ranges::find(m_pending, feedback, &Pending::feedback);
    if (it != m_pending.end()) {
      it->output = id;
    }
  }
}

FrameStats::Pending FrameStats::take(struct wp_presentation_feedback* feedback) {
  const auto it = std::ranges::find(m_pending, feedback, &Pending::feedback);
  // This listener is registered only for pending feedback and destroyed with it.
  const Pending frame = *it;
  m_pending.erase(it);
  wp_presentation_feedback_destroy(feedback);
  return frame;
}

void FrameStats::onPresented(
    struct wp_presentation_feedback* feedback, wayland::Presentation sample, std::uint32_t flags
) {
  const Pending frame = take(feedback);
  sample.output = frame.output;
  m_results.present(sample, frame.afterIdle);
  if (trace()) {
    kLog.info(
        "presented {}#{} surface {} requested_for_attempt {} output {} time_ns {} refresh_ns {} sequence {} flags {} after_idle {}",
        m_name, m_run, wl_proxy_get_id(reinterpret_cast<wl_proxy*>(m_surface)), frame.frame, outputName(sample.output),
        sample.timeNs, sample.refreshNs, sample.sequence, flags, frame.afterIdle
    );
  }
  finishIfDone();
}

void FrameStats::onDiscarded(struct wp_presentation_feedback* feedback) {
  const Pending frame = take(feedback);
  m_results.discard(frame.beforeStateCommit);
  if (trace()) {
    kLog.info("discarded {}#{} surface {} requested_for_attempt {} state_commit {}", m_name, m_run,
              wl_proxy_get_id(reinterpret_cast<wl_proxy*>(m_surface)), frame.frame, frame.beforeStateCommit);
  }
  finishIfDone();
}

void FrameStats::finishIfDone() {
  if (!m_active || !m_ending || m_frameInRun || !m_pending.empty()) {
    return;
  }
  std::vector<float> cpu = m_cpu;
  std::string p99 = "n/a";
  if (!cpu.empty()) {
    const auto rank = static_cast<std::size_t>(std::ceil(0.99 * static_cast<double>(cpu.size()))) - 1;
    std::ranges::nth_element(cpu, cpu.begin() + static_cast<std::ptrdiff_t>(rank));
    p99 = std::format("{:.2f}", cpu[rank]);
  }
  const auto& r = m_results;
  const auto unavailable = m_cpu.size() - r.presented - r.discarded - r.stateDiscards;
  const auto missed = r.missed();
  const auto known = r.knownMisses();
  kLog.info(
      "anim {}#{} frames {} p99_cpu_ms {} missed {} discarded {} swap_attempts {} unavailable {} "
      "state_discards {} output {} missing_output {} sequence_pairs {} sequence_gaps {} estimated_pairs {} "
      "estimated_gaps {} unknown_pairs {} untimed_pairs {} known_missed {} swap_match unverified",
      m_name, m_run, r.presented, p99, missed && !unavailable ? std::to_string(*missed) : "n/a", r.discarded,
      m_cpu.size(), unavailable, r.stateDiscards, r.mixed ? "mixed" : outputName(r.output), r.missingOutput,
      r.sequencePairs, r.sequencePairs ? std::to_string(r.sequenceGaps) : "n/a", r.estimatedPairs,
      r.estimatedPairs ? std::to_string(r.estimatedGaps) : "n/a", r.unknownPairs, r.untimedPairs,
      known ? std::to_string(*known) : "n/a"
  );
  m_active = false;
  m_ending = false;
}
