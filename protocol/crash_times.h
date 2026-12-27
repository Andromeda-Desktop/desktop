#pragma once

#include <algorithm>
#include <charconv>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

// The crashes a systemd unit counts: its ExecStopPost writes one line per crash with the first word of /proc/uptime,
// the time after boot in seconds. That clock also runs in suspend and never jumps when the date is set.
namespace andromeda::crash_times {

  inline double now() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
  }

  inline std::string read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  }

  // The crashes after `since` up to `now`. A line that is no time, or one from the future, is not a crash.
  inline int count(std::string_view text, double since, double now) {
    int crashes = 0;
    for (std::size_t start = 0; start < text.size();) {
      const std::size_t end = std::min(text.find('\n', start), text.size());
      const std::string_view line = text.substr(start, end - start);
      start = end + 1;
      double at = 0.0;
      const auto [rest, error] = std::from_chars(line.data(), line.data() + line.size(), at);
      if (error == std::errc{} && rest == line.data() + line.size() && at <= now && at > since) {
        ++crashes;
      }
    }
    return crashes;
  }

} // namespace andromeda::crash_times
