#pragma once

#include "platform/frame_stats_sink.h"
#include "wayland/presentation_run.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct wp_presentation;
struct wl_output;
struct wl_surface;
struct wp_presentation_feedback;

// DESK_FRAME_STATS=1 reports each surface animation; trace also records the raw wp_presentation feedback.
class FrameStats final : public FrameStatsSink {
public:
  [[nodiscard]] static bool enabled();

  using OutputLookup = std::function<OutputId(wl_output*)>;
  FrameStats(wp_presentation* presentation, wl_surface* surface, std::string name, OutputLookup outputId);
  ~FrameStats() override;
  FrameStats(const FrameStats&) = delete;
  FrameStats& operator=(const FrameStats&) = delete;

  void addCpu(float ms) noexcept override { m_cpuMs += ms; }
  void beginFrame(bool animating) override;
  void dropFrame() override;
  void idleTick() override;
  void endFrame() override;
  void stateCommit();

  void onSyncOutput(wp_presentation_feedback* feedback, wl_output* output);
  void onPresented(wp_presentation_feedback* feedback, wayland::Presentation sample, std::uint32_t flags);
  void onDiscarded(wp_presentation_feedback* feedback);

private:
  struct Pending {
    wp_presentation_feedback* feedback;
    std::size_t frame;
    bool afterIdle;
    bool beforeStateCommit = false;
    OutputId output = OutputId::None;
  };

  Pending take(wp_presentation_feedback* feedback);
  void finishIfDone();

  wp_presentation* m_presentation;
  OutputLookup m_outputId;
  wl_surface* m_surface;
  std::string m_name;
  std::vector<Pending> m_pending;
  bool m_idleTick = false;
  std::vector<float> m_cpu;
  float m_cpuMs = 0.0F;
  bool m_active = false;
  bool m_ending = false;
  bool m_frameInRun = false;
  wayland::PresentationRun m_results;
  std::uint32_t m_run = 0;
};
