#pragma once

#include "render/core/image_file_loader.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_spot.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Finds the clock's place in the picture for the Picture layout, off the UI thread: once for a picture, a screen and a
// look, whatever the time. While a new place is looked for the last one stays.
class ClockPlacer {
public:
  // `maskDir`: where the pictures' foreground masks are kept (WallpaperDepth::defaultCacheDir()).
  explicit ClockPlacer(std::filesystem::path maskDir) : m_maskDir(std::move(maskDir)) {}

  // Runs when spot() has something new to say.
  void setOnReady(std::function<void()> ready) { m_ready = std::move(ready); }

  struct Want {
    // Its picture's foreground counts; an empty path = nothing stands in front.
    ClockBackdrop backdrop;
    // The picture's brightness over the screen, for a picture without a mask.
    LumaGrid luma;
    float sw = 0.0F;
    float sh = 0.0F;
    float scale = 1.0F;
    // Surface px; 0 = what suits the picture.
    float size = 0.0F;
    bool reasonCard = false;
  };

  struct Look {
    int weight = 0;
    std::string variations;
  };
  // One search: the letters are shaped here, everything else is done by `run`, on any thread.
  struct Search {
    using Reads = std::function<bool(std::span<const GlassCoverage> every)>;
    std::function<ClockSpot(const SpotScene& scene, Reads reads)> run;
    // The look of each cut that ClockSpot::cut names.
    std::vector<Look> looks;
  };
  [[nodiscard]] static Search
  search(Renderer& renderer, const ClockState& state, const AuthClockOptions& options, const Want& want);

  // The place for the clock of `state`, which gets the weight and width that go with it; nullopt until the first is
  // found.
  [[nodiscard]] std::optional<ClockSpot>
  spot(Renderer& renderer, ClockState& state, const AuthClockOptions& options, const Want& want);

  // The picture's mask may have been made: the next spot() looks again.
  void forget() { m_stale = true; }

private:
  struct Key {
    ClockBackdrop backdrop;
    std::string look;
    std::string date;
    float sw = 0.0F;
    float sh = 0.0F;
    float scale = 1.0F;
    float size = 0.0F;
    bool reasonCard = false;
    bool luma = false;
    bool operator==(const Key&) const = default;
  };

  // The last places found: the lock screen comes up with the time in the picture it locked with before. UI thread only.
  struct Known {
    Key key;
    std::string mask;
    ClockSpot spot;
    std::vector<Look> looks;
  };
  static constexpr std::size_t kKnown = 8;
  static std::vector<Known> s_known;

  const std::filesystem::path m_maskDir;
  std::function<void()> m_ready;
  std::optional<Key> m_key;
  std::optional<ClockSpot> m_spot;
  // Those that m_spot chose from.
  std::vector<Look> m_looks;
  std::uint64_t m_generation = 0;
  bool m_stale = false;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
