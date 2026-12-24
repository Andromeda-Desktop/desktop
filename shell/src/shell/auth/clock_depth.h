#pragma once

#include "render/core/glass_shape.h"
#include "shell/wallpaper/depth_front.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What a glass clock stands over: the still wallpaper, drawn sharp. An empty path = nothing that can stand in front.
struct ClockBackdrop {
  std::string wallpaper;
  DepthView view;
  bool operator==(const ClockBackdrop&) const = default;
};

// What stands in front of a glass clock, as ClockGlassSync asks for it (the greeter has none and links no loader).
class ClockFront {
public:
  virtual ~ClockFront() = default;

  // The front over `coverage`, its size, empty when nothing is (or the time would not stay readable); nullopt while the
  // mask for a new wallpaper or box loads. `look`: the time changed, so look again for a mask that was not there.
  [[nodiscard]] virtual std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, bool look) = 0;
};

// The wallpaper's cached mask cut to one surface's clock box off the UI thread. It never makes a mask (WallpaperDepth
// does).
class ClockDepth final : public ClockFront {
public:
  explicit ClockDepth(std::filesystem::path cacheDir);

  // Runs when front() has something new to say.
  void setOnReady(std::function<void()> ready) { m_ready = std::move(ready); }
  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, bool look) override;
  // A mask may have been made: the next front() looks again.
  void forget() { m_stale = true; }

private:
  struct Key {
    ClockBackdrop backdrop;
    DepthBox box;
    bool operator==(const Key&) const = default;
  };
  struct Loaded;

  void load();
  void onLoaded(std::uint64_t generation, Loaded loaded);

  const std::filesystem::path m_cacheDir;
  std::function<void()> m_ready;
  std::optional<Key> m_key;
  // The cut for m_key; nullopt until the first load of it ends.
  std::optional<std::vector<std::uint8_t>> m_cut;
  // The last mask read, kept for the next box of the same wallpaper.
  std::shared_ptr<const DepthMask> m_mask;
  std::filesystem::path m_maskFile;
  std::uint64_t m_generation = 0;
  bool m_loading = false;
  bool m_missing = false;
  bool m_stale = false;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
