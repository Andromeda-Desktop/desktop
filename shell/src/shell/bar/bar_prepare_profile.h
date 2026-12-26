#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <map>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>

namespace bar_prepare_profile {
  enum class Phase : std::uint8_t { Update, UpdateLayout, LayoutOnly, SectionLayout, FitLayout };
  inline const char* phaseName(Phase phase) {
    switch (phase) {
    case Phase::Update: return "update";
    case Phase::UpdateLayout: return "update-layout";
    case Phase::LayoutOnly: return "layout-only";
    case Phase::SectionLayout: return "section-layout";
    case Phase::FitLayout: return "fit-layout";
    }
    return "unknown";
  }

  struct Timing {
    std::uint64_t calls = 0;
    double wallMs = 0.0;
    double cpuMs = 0.0;
    double maxWallMs = 0.0;
  };
  using Rows = std::map<std::pair<Phase, std::string>, Timing>;
  inline bool enabled = false;
  inline Rows rows;

  inline void setEnabled(bool on) {
    enabled = on;
    rows.clear();
  }

  inline Rows take() { return std::exchange(rows, {}); }

  inline double threadCpuMs() {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
      return 0.0;
    }
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1e6;
  }

  template <typename Widget, typename Fn>
  void measure(Phase phase, const Widget& widget, Fn&& fn) {
    if (!enabled) {
      std::forward<Fn>(fn)();
      return;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto cpuStart = threadCpuMs();
    std::forward<Fn>(fn)();
    const auto cpuEnd = threadCpuMs();
    const double wall = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto name = widget.configName();
    std::string label(name.empty() ? std::string_view(typeid(widget).name()) : name);
    auto& row = rows[{phase, std::move(label)}];
    ++row.calls;
    row.wallMs += wall;
    row.cpuMs += std::max(0.0, cpuEnd - cpuStart);
    row.maxWallMs = std::max(row.maxWallMs, wall);
  }
} // namespace bar_prepare_profile
