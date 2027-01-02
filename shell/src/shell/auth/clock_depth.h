#pragma once

#include "core/files/file_watcher.h"
#include "core/signal.h"
#include "render/core/glass_shape.h"
#include "wallpaper/depth_front.h"
#include "wallpaper/wallpaper_depth.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class TextureManager;
struct TextureHandle;

// What a glass clock stands over: the still wallpaper, drawn sharp. An empty path = nothing that can stand in front.
struct ClockBackdrop {
  std::string wallpaper;
  DepthView view;
  // Where on the screen the clock's surface starts: the coverage's rectangle counts from there.
  int originX = 0;
  int originY = 0;
  // The screen's pixels per surface px.
  float pixelScale = 1.0F;
  bool operator==(const ClockBackdrop&) const = default;
};

// What stands in front of a glass clock, as ClockGlassSync asks for it (the greeter has none and links no loader).
class ClockFront {
public:
  virtual ~ClockFront() = default;

  // The front over `coverage`, its size, empty when nothing is; nullopt while the mask for a new wallpaper loads.
  [[nodiscard]] virtual std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage) = 0;

  // Adds what lies over the glass on its own surface to `front`, `across` x `down` points of `mask`'s rectangle or
  // empty, into `out`; false: nothing does.
  [[nodiscard]] virtual bool cover(
      const GlassCoverage& /*mask*/, int /*across*/, int /*down*/, const std::vector<std::uint8_t>& /*front*/,
      std::vector<std::uint8_t>& /*out*/
  ) const {
    return false;
  }
};

// The mask kept in `maskFile` with its picture; nullopt while there is none. Reads the disk.
[[nodiscard]] std::optional<DepthMask> readDepthMask(const std::filesystem::path& maskFile);
// The mask of a live wallpaper of our own at rest, which comes with it, `width` pixels wide;
// nullopt for one where nothing stands in front.
[[nodiscard]] std::optional<DepthMask> liveDepthMask(const std::string& wallpaper, int width);

// The wallpaper's cached mask, cut to a clock's box wherever it goes. It never makes a mask (WallpaperDepth does).
class ClockDepth final : public ClockFront {
public:
  // What the last front() or screenFront() came to. Nothing: no wallpaper is asked for, or its mask is not there yet; Flat: nothing in
  // the picture stands out in front; Beside: nothing does where the clock is; Crowded: shown, and about half of the
  // clock or more is hidden.
  enum class Answer : std::uint8_t { Nothing, Flat, Beside, Crowded, Shown };

  explicit ClockDepth(std::filesystem::path cacheDir);
  ~ClockDepth() override;

  // Runs when front() has something new to say.
  void setOnReady(std::function<void()> ready) { m_ready = std::move(ready); }
  // A mask that is not there yet is waited for on `files`, for an owner nothing else tells (the lock process).
  void setFileWatcher(FileWatcher* files);
  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage) override;
  // The front over the whole screen as an alpha texture, for what is cut as it is drawn: one for all that stand over the
  // same picture, freed with the last of them. Null while nothing stands in front. `box`, on the surface, is where the
  // asker is, for answer().
  [[nodiscard]] std::shared_ptr<const TextureHandle>
  screenFront(TextureManager& textures, const ClockBackdrop& backdrop, DepthBox box);
  [[nodiscard]] Answer answer() const;
  // A mask may have been made: looks again, and setOnReady() tells what came of it.
  void forget();

private:
  class Sheet;
  struct Cut {
    DepthBox box;
    std::uint64_t version = 0;
    std::vector<std::uint8_t> front;
    float hidden = 0.0F;
  };

  // Takes the sheet of `backdrop`, none for no wallpaper.
  void standOver(const ClockBackdrop& backdrop);
  void take(std::shared_ptr<Sheet> sheet);
  void onSheet();
  void awaitMask();
  void stopAwaiting();

  const std::filesystem::path m_cacheDir;
  std::function<void()> m_ready;
  FileWatcher* m_files = nullptr;
  std::optional<FileWatcher::WatchId> m_watch;
  std::shared_ptr<Sheet> m_sheet;
  Signal<>::ScopedConnection m_sheetChanged;
  std::optional<Cut> m_cut;
};

// What there is to say of a clock's depth, as the key of a text; empty for nothing.
// `status`: of the wallpaper's mask; none = there is nothing that could make one.
[[nodiscard]] std::string_view depthNoteFor(std::optional<WallpaperDepth::Status> status, ClockDepth::Answer answer);
