#pragma once

#include "render/core/image_file_loader.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/clock_depth.h"
#include "shell/auth/clock_search.h"
#include "shell/auth/clock_spot.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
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

  using Want = ClockWant;

  // The place for the clock of `state`, which gets the weight and width that go with it; nullopt until the first is
  // found.
  [[nodiscard]] std::optional<ClockSpot>
  spot(Renderer& renderer, ClockState& state, const AuthClockOptions& options, const Want& want);

  // The picture's mask may have been made: the next spot() looks again.
  void forget() { m_stale = true; }
  // spot() gives the last place while the one asked for is looked for.
  [[nodiscard]] bool looking() const noexcept { return m_looking; }

private:
  struct Key {
    ClockBackdrop backdrop;
    std::string look;
    std::string date;
    float sw = 0.0F;
    float sh = 0.0F;
    float scale = 1.0F;
    float size = 0.0F;
    std::optional<ClockAt> at;
    bool reasonCard = false;
    bool luma = false;
    bool operator==(const Key&) const = default;
  };

  // The last places found: the lock screen comes up with the time in the picture it locked with before. UI thread only.
  struct Known {
    Key key;
    std::string mask;
    ClockSpot spot;
    std::vector<ClockLook> looks;
  };
  static constexpr std::size_t kKnown = 8;
  static std::vector<Known> s_known;

  const std::filesystem::path m_maskDir;
  std::function<void()> m_ready;
  std::optional<Key> m_key;
  std::optional<ClockSpot> m_spot;
  // Those that m_spot chose from.
  std::vector<ClockLook> m_looks;
  std::uint64_t m_generation = 0;
  bool m_stale = false;
  bool m_looking = false;
  bool m_running = false;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
