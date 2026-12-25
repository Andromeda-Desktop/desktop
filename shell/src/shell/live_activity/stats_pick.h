#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the stats pill says: up to three plain numbers the user picks and orders (user, 2026-12-25: "12%  24G  54°"),
// without names: the symbol before each says what it is and fills up to its level (StatsSymbol). The pill's width comes from the widest usual value of each, so it stays still while the numbers change.
namespace stats_pick {

  enum class Metric : std::uint8_t { Cpu, Memory, CpuTemperature, Gpu, GpuTemperature, Network, FrameRate };

  inline constexpr std::size_t kMost = 3; // more would make a large pill

  struct Name {
    Metric metric;
    std::string_view key;
  };
  // The values a desktop pill can show, and the same with the frame rate for the set of a game.
  inline constexpr std::array<Name, 6> kNames{{
      {Metric::Cpu, "cpu"},
      {Metric::Memory, "memory"},
      {Metric::CpuTemperature, "cpu_temperature"},
      {Metric::Gpu, "gpu"},
      {Metric::GpuTemperature, "gpu_temperature"},
      {Metric::Network, "network"},
  }};
  inline constexpr std::array<Name, 7> kGameNames = [] {
    std::array<Name, 7> names{};
    std::ranges::copy(kNames, names.begin());
    names.back() = {Metric::FrameRate, "frame_rate"};
    return names;
  }();
  [[nodiscard]] constexpr std::span<const Name> names(bool game) {
    return game ? std::span<const Name>(kGameNames) : std::span<const Name>(kNames);
  }

  // What this computer reads now; none: it has no such sensor, or the graphics card sleeps.
  struct Reading {
    std::optional<double> cpu;
    std::optional<std::uint64_t> memoryUsedMb;
    std::uint64_t memoryTotalMb = 0;
    std::optional<double> cpuTemperature;
    std::optional<double> gpu;
    std::optional<double> gpuTemperature;
    std::optional<double> networkBytesPerSecond; // both ways
    std::optional<double> frameRate;             // of the open game
  };

  [[nodiscard]] inline std::string_view keyOf(Metric metric) {
    const auto it = std::ranges::find(kGameNames, metric, &Name::metric);
    return it != kGameNames.end() ? it->key : std::string_view();
  }

  // The translation key of its full name.
  [[nodiscard]] inline std::string nameKey(Metric metric) {
    std::string name = "stats.names." + std::string(keyOf(metric));
    std::ranges::replace(name, '_', '-');
    return name;
  }

  // The user's keys in their order: unknown ones and repeats are left out, and the first three count.
  [[nodiscard]] inline std::vector<Metric> parse(std::span<const std::string> keys) {
    std::vector<Metric> out;
    for (const std::string& key : keys) {
      const auto it = std::ranges::find(kGameNames, key, &Name::key);
      if (it != kGameNames.end() && !std::ranges::contains(out, it->metric) && out.size() < kMost) {
        out.push_back(it->metric);
      }
    }
    return out;
  }

  [[nodiscard]] inline std::string percent(double value) { return std::format("{}%", std::lround(std::clamp(value, 0.0, 100.0))); }
  [[nodiscard]] inline std::string degrees(double celsius) { return std::format("{}°", std::lround(celsius)); }

  [[nodiscard]] inline std::string frames(double perSecond) { return std::format("{}fps", std::lround(std::max(0.0, perSecond))); }

  // "24G"; under one gigabyte "800M".
  [[nodiscard]] inline std::string memory(std::uint64_t megabytes) {
    return megabytes < 1000 ? std::format("{}M", megabytes)
                            : std::format("{}G", std::lround(static_cast<double>(megabytes) / 1024.0));
  }

  // "0K", "820K", "3.4M", "48M", "1.2G" a second.
  [[nodiscard]] inline std::string rate(double bytesPerSecond) {
    double value = std::max(0.0, bytesPerSecond) / 1000.0;
    std::size_t unit = 0;
    constexpr std::string_view kUnits = "KMG";
    while (std::lround(value) >= 1000 && unit + 1 < kUnits.size()) {
      value /= 1000.0;
      ++unit;
    }
    return unit > 0 && value < 9.95 ? std::format("{:.1f}{}", value, kUnits[unit])
                                    : std::format("{}{}", std::lround(value), kUnits[unit]);
  }

  [[nodiscard]] inline std::optional<std::string> text(Metric metric, const Reading& reading) {
    const auto as = [](const auto& value, auto&& write) {
      return value.has_value() ? std::optional<std::string>(write(*value)) : std::nullopt;
    };
    switch (metric) {
    case Metric::Cpu: return as(reading.cpu, percent);
    case Metric::Memory: return as(reading.memoryUsedMb, memory);
    case Metric::CpuTemperature: return as(reading.cpuTemperature, degrees);
    case Metric::Gpu: return as(reading.gpu, percent);
    case Metric::GpuTemperature: return as(reading.gpuTemperature, degrees);
    case Metric::Network: return as(reading.networkBytesPerSecond, rate);
    case Metric::FrameRate: return as(reading.frameRate, frames);
    }
    return std::nullopt;
  }

  // How full its symbol is, 0 to 1; none: it has no top to be measured against. A temperature runs from a cool computer
  // to one that slows down.
  inline constexpr double kCool = 30.0;
  inline constexpr double kSlows = 95.0;
  [[nodiscard]] inline std::optional<float> level(Metric metric, const Reading& reading) {
    const auto of = [](const std::optional<double>& value, double from, double to) -> std::optional<float> {
      return value.has_value() ? std::optional(static_cast<float>(std::clamp((*value - from) / (to - from), 0.0, 1.0)))
                               : std::nullopt;
    };
    switch (metric) {
    case Metric::Cpu: return of(reading.cpu, 0.0, 100.0);
    case Metric::Gpu: return of(reading.gpu, 0.0, 100.0);
    case Metric::CpuTemperature: return of(reading.cpuTemperature, kCool, kSlows);
    case Metric::GpuTemperature: return of(reading.gpuTemperature, kCool, kSlows);
    case Metric::Memory:
      return reading.memoryUsedMb.has_value() && reading.memoryTotalMb > 0
          ? of(static_cast<double>(*reading.memoryUsedMb), 0.0, static_cast<double>(reading.memoryTotalMb))
          : std::nullopt;
    case Metric::Network:
    case Metric::FrameRate: return std::nullopt;
    }
    return std::nullopt;
  }

  // Too hot: from here on the computer slows itself down. It stays so until it has cooled by a few degrees, so the
  // colour does not flicker. Nothing else is a warning: a busy processor is one that works.
  [[nodiscard]] inline bool hot(Metric metric, const Reading& reading, bool before) {
    const std::optional<double>& celsius = metric == Metric::CpuTemperature ? reading.cpuTemperature : reading.gpuTemperature;
    if ((metric != Metric::CpuTemperature && metric != Metric::GpuTemperature) || !celsius.has_value()) {
      return false;
    }
    return *celsius >= (before ? kSlows - 5.0 : kSlows);
  }

  // The digits and the sign behind them, which is written smaller: "24" and "G".
  [[nodiscard]] inline std::pair<std::string, std::string> split(std::string_view text) {
    const auto end = text.find_last_of("0123456789");
    const std::size_t digits = end == std::string_view::npos ? text.size() : end + 1;
    return {std::string(text.substr(0, digits)), std::string(text.substr(digits))};
  }

  // The widest value that is usual. A wider one, 100% or 100°, takes its room from the gaps between the values.
  [[nodiscard]] inline std::string usual(Metric metric, const Reading& reading) {
    switch (metric) {
    case Metric::Cpu:
    case Metric::Gpu: return "88%";
    case Metric::CpuTemperature:
    case Metric::GpuTemperature: return "88°";
    case Metric::Memory: {
      const std::string total = memory(reading.memoryTotalMb);
      return std::string(std::max<std::size_t>(2, total.size()) - 1, '8') + "G";
    }
    case Metric::Network: return "888K";
    case Metric::FrameRate: return "888fps";
    }
    return {};
  }

  struct Sample {
    std::chrono::steady_clock::time_point at;
    float share = 0.0F; // 0..1
  };

  // `samples`, oldest first and at any distance from each other, as `points` values over the last `span`. Before the
  // first sample the line keeps the first value.
  [[nodiscard]] inline std::vector<float>
  series(std::span<const Sample> samples, std::chrono::steady_clock::time_point now, std::chrono::duration<double> span, std::size_t points) {
    std::vector<float> out;
    if (samples.empty() || points < 2) {
      return out;
    }
    out.reserve(points);
    std::size_t after = 0; // the first sample not before the point
    for (std::size_t i = 0; i < points; ++i) {
      const auto at = now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                span * (1.0 - static_cast<double>(i) / static_cast<double>(points - 1))
                            );
      while (after < samples.size() && samples[after].at < at) {
        ++after;
      }
      if (after == 0) {
        out.push_back(samples.front().share);
      } else if (after == samples.size()) {
        out.push_back(samples.back().share);
      } else {
        const Sample& left = samples[after - 1];
        const Sample& right = samples[after];
        const std::chrono::duration<float> whole = right.at - left.at;
        const float part = whole.count() > 0.0F ? std::chrono::duration<float>(at - left.at) / whole : 1.0F;
        out.push_back(left.share + (right.share - left.share) * part);
      }
    }
    return out;
  }

  // Where each value starts. The first one starts at `start` and the last one ends at `end`, whatever they say, so the
  // padding of the pill is the same at both ends; what is left goes between them in equal parts.
  [[nodiscard]] inline std::vector<float> places(std::span<const float> widths, float start, float end) {
    std::vector<float> out;
    float total = 0.0F;
    for (const float width : widths) {
      total += width;
    }
    if (widths.size() == 1) {
      return {std::round((start + end - total) * 0.5F)};
    }
    const float gap = widths.empty() ? 0.0F : (end - start - total) / static_cast<float>(widths.size() - 1);
    float x = start;
    for (const float width : widths) {
      out.push_back(std::round(x));
      x += width + gap;
    }
    return out;
  }

  // The same on the taskbar, where the place is wider than the values need: the room at both ends and between them is
  // equal, so two values stand as evenly as three.
  [[nodiscard]] inline std::vector<float> evenPlaces(std::span<const float> widths, float least, float width) {
    float left = width;
    for (const float each : widths) {
      left -= each;
    }
    const float end = std::max(least, left / static_cast<float>(widths.size() + 1));
    return places(widths, end, width - end);
  }

} // namespace stats_pick
