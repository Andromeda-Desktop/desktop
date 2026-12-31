#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What the game's part of the stats card says and offers. Pure, so it can be tested without a game.
namespace game_tools {

  inline constexpr double kLeastLimit = 30.0; // under it the limit itself is a stutter
  inline constexpr double kMostLimit = 165.0; // over it only the display's own rate makes sense
  inline constexpr std::size_t kMostSteps = 3;

  // The limits to offer on a display of `refresh`, highest first: its rate and whole parts of it, where every frame
  // shows for as long as the one before. A limit from a window rule that is none of them is offered too.
  [[nodiscard]] inline std::vector<int> limitSteps(double refresh, double current) {
    std::vector<int> steps;
    const double rate = refresh > 0.0 ? refresh : 60.0;
    for (int part = 1; steps.size() < kMostSteps; ++part) {
      const double step = rate / part;
      if (step < kLeastLimit - 0.5) {
        break;
      }
      const double whole = std::round(step);
      // 75 / 2 is 37.5: 38 would not line up with the display, and the frames would come unevenly.
      if (step <= kMostLimit + 0.5 && std::abs(step - whole) <= 0.01 * step) {
        steps.push_back(static_cast<int>(whole));
      }
    }
    if (steps.empty()) {
      steps.push_back(static_cast<int>(std::round(rate)));
    }
    const int now = static_cast<int>(std::lround(current));
    if (now > 0 && !std::ranges::contains(steps, now)) {
      if (steps.size() == kMostSteps) {
        // In place of the nearest, so that the row stays as wide.
        *std::ranges::min_element(steps, {}, [now](int step) { return std::abs(step - now); }) = now;
      } else {
        steps.push_back(now);
      }
      std::ranges::sort(steps, std::ranges::greater());
    }
    return steps;
  }

  // The limits of the games, kept as "60 steam_app_7" or "off steam_app_7", the newest last. An app id has no spaces.
  [[nodiscard]] inline std::optional<std::string> keptLimit(const std::vector<std::string>& kept, std::string_view appId) {
    for (const std::string& entry : kept) {
      if (const std::size_t space = entry.find(' '); space != std::string::npos && std::string_view(entry).substr(space + 1) == appId) {
        return entry.substr(0, space);
      }
    }
    return std::nullopt;
  }
  [[nodiscard]] inline std::vector<std::string> keepLimit(std::vector<std::string> kept, std::string_view appId, std::string_view limit) {
    constexpr std::size_t kMostGames = 200;
    std::erase_if(kept, [&](const std::string& entry) {
      const std::size_t space = entry.find(' ');
      return space == std::string::npos || std::string_view(entry).substr(space + 1) == appId;
    });
    kept.push_back(std::string(limit) + " " + std::string(appId));
    if (kept.size() > kMostGames) {
      kept.erase(kept.begin());
    }
    return kept;
  }

  // Without a limit of its own: the game goes with all the others.
  [[nodiscard]] inline std::vector<std::string> dropLimit(std::vector<std::string> kept, std::string_view appId) {
    std::erase_if(kept, [&](const std::string& entry) {
      const std::size_t space = entry.find(' ');
      return space == std::string::npos || std::string_view(entry).substr(space + 1) == appId;
    });
    return kept;
  }

  // The games that were played, the last one first, as "app-id title". An app id has no space.
  struct Played {
    std::string appId;
    std::string title;
  };
  [[nodiscard]] inline std::vector<Played> playedGames(const std::vector<std::string>& kept) {
    std::vector<Played> out;
    for (const std::string& entry : kept) {
      if (const std::size_t space = entry.find(' '); space != std::string::npos && space > 0) {
        out.push_back({.appId = entry.substr(0, space), .title = entry.substr(space + 1)});
      }
    }
    return out;
  }
  [[nodiscard]] inline std::vector<std::string> dropPlayed(std::vector<std::string> kept, std::string_view appId) {
    std::erase_if(kept, [&](const std::string& entry) { return std::string_view(entry).substr(0, entry.find(' ')) == appId; });
    return kept;
  }
  [[nodiscard]] inline std::vector<std::string>
  keepPlayed(std::vector<std::string> kept, std::string_view appId, std::string_view title) {
    constexpr std::size_t kMostPlayed = 24;
    if (appId.empty() || appId.contains(' ')) {
      return kept;
    }
    kept = dropPlayed(std::move(kept), appId);
    kept.insert(kept.begin(), std::string(appId) + " " + std::string(title.empty() ? appId : title));
    kept.resize(std::min(kept.size(), kMostPlayed));
    return kept;
  }

  // The slowest frames as a line from 0 to 1, and which of them are stutters: slower than twice the usual frame and
  // more than 8 ms over it. A tenth of a second in which no frame ended keeps the value before it.
  struct Line {
    std::vector<float> values;
    std::vector<std::size_t> stutters; // indices into values
  };
  [[nodiscard]] inline Line frameLine(std::span<const float> slowest) {
    Line line;
    std::vector<float> times;
    for (const float time : slowest) {
      if (time > 0.0F) {
        times.push_back(time);
      } else if (!times.empty()) {
        times.push_back(times.back());
      }
    }
    if (times.size() < 2) {
      return line;
    }
    std::vector<float> sorted = times;
    std::ranges::nth_element(sorted, sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2));
    const float usual = sorted[sorted.size() / 2];
    const float top = std::max(3.0F * usual, usual + 16.0F);
    for (std::size_t i = 0; i < times.size(); ++i) {
      line.values.push_back(std::clamp(times[i] / top, 0.0F, 1.0F));
      if (times[i] > std::max(2.0F * usual, usual + 8.0F) && (i == 0 || times[i] >= times[i - 1])) {
        if (!line.stutters.empty() && line.stutters.back() + 1 == i) {
          line.stutters.back() = i; // one stutter over two tenths
        } else {
          line.stutters.push_back(i);
        }
      }
    }
    return line;
  }

  // What keeps the frame rate from going higher. Only what the numbers show; none: they do not say.
  // Heat: the processor slowed itself. Busy: the processor is the limit, and another app takes much of it.
  enum class Holds : std::uint8_t { Limit, Display, Graphics, Processor, Heat, Busy };
  [[nodiscard]] inline std::optional<Holds> whatHolds(
      double rate, double limit, double refresh, std::optional<double> graphicsPercent, bool hot = false,
      bool busy = false
  ) {
    if (rate <= 0.0) {
      return std::nullopt;
    }
    if (limit > 0.0 && rate >= limit * 0.97) {
      return Holds::Limit;
    }
    if (hot && (refresh <= 0.0 || rate < refresh * 0.98)) {
      return Holds::Heat;
    }
    if (graphicsPercent && *graphicsPercent >= 95.0) {
      return Holds::Graphics;
    }
    if (refresh > 0.0 && std::abs(rate - refresh) <= refresh * 0.02) {
      return Holds::Display;
    }
    if (graphicsPercent && *graphicsPercent < 85.0) {
      return busy ? Holds::Busy : Holds::Processor; // the graphics card waits for work
    }
    return std::nullopt;
  }

  struct Stream {
    std::uint32_t id = 0;
    std::uint32_t pid = 0;
    std::vector<std::string> names; // of the app: its id, its program, its name
  };

  [[nodiscard]] inline std::string plain(std::string_view name) {
    std::string out;
    for (const char c : name) {
      if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
    }
    if (out.ends_with("exe") && name.ends_with(".exe")) {
      out.resize(out.size() - 3);
    }
    return out;
  }

  // The streams of the game: of its process, else of a program with the name of its window. Steam and Flatpak run a
  // game where its process number says nothing out here.
  [[nodiscard]] inline std::vector<std::uint32_t>
  streamsOf(std::span<const Stream> streams, std::uint32_t pid, std::string_view appId, std::string_view title) {
    std::vector<std::uint32_t> out;
    for (const Stream& stream : streams) {
      if (pid != 0 && stream.pid == pid) {
        out.push_back(stream.id);
      }
    }
    if (!out.empty()) {
      return out;
    }
    const std::string wanted[] = {plain(appId), plain(title)};
    for (const Stream& stream : streams) {
      if (std::ranges::any_of(stream.names, [&](const std::string& name) {
            const std::string have = plain(name);
            return have.size() >= 3 && std::ranges::contains(wanted, have);
          })) {
        out.push_back(stream.id);
      }
    }
    return out;
  }

  // The streams of voice chat: of another app than the game that also listens to a microphone.
  [[nodiscard]] inline std::vector<std::uint32_t> voiceStreams(
      std::span<const Stream> streams, std::span<const std::uint32_t> game, std::span<const std::uint32_t> listeningPids
  ) {
    std::vector<std::uint32_t> out;
    for (const Stream& stream : streams) {
      if (stream.pid != 0 && std::ranges::contains(listeningPids, stream.pid) && !std::ranges::contains(game, stream.id)) {
        out.push_back(stream.id);
      }
    }
    return out;
  }

} // namespace game_tools
