#pragma once

#include "core/files/file_watcher.h"
#include "render/core/glass_shape.h"
#include "shell/auth/glass_clock.h"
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

// What a glass clock stands over: the still wallpaper, drawn sharp. An empty path = nothing that can stand in front.
struct ClockBackdrop {
  std::string wallpaper;
  DepthView view;
  // Where on the screen the clock's surface starts: the coverage's rectangle counts from there.
  int originX = 0;
  int originY = 0;
  bool operator==(const ClockBackdrop&) const = default;
};

// What a cut is judged on, so that the answer does not change with the time shown.
struct ClockFaces {
  // GlassClock::clockPlace.
  std::string place;
  // GlassClock::clockGlassFaces, asked only when a cut has to be judged.
  std::function<ClockFacesJob()> draw;
  // GlassClock::clockIsWords: whatever stands in front may.
  bool words = false;
};

// What stands in front of a glass clock, as ClockGlassSync asks for it (the greeter has none and links no loader).
class ClockFront {
public:
  virtual ~ClockFront() = default;

  // The front over `coverage`, its size, empty when nothing is (or the time would not stay readable); nullopt while the
  // mask for a new wallpaper or box loads.
  [[nodiscard]] virtual std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& faces) = 0;
};

// The mask kept in `maskFile` with its picture; nullopt while there is none. Reads the disk.
[[nodiscard]] std::optional<DepthMask> readDepthMask(const std::filesystem::path& maskFile);
// The mask of a live wallpaper of our own at rest, which comes with it, `width` pixels wide;
// nullopt for one where nothing stands in front.
[[nodiscard]] std::optional<DepthMask> liveDepthMask(const std::string& wallpaper, int width);

// The wallpaper's cached mask cut to one surface's clock box off the UI thread. It never makes a mask (WallpaperDepth
// does).
class ClockDepth final : public ClockFront {
public:
  // What the last front() came to. Nothing: no wallpaper is asked for, or its mask is not there yet; Flat: nothing in
  // the picture stands out in front; Beside: nothing does where the clock is; Hides: too much of the time would go;
  // Crowded: shown, and little is left of the user's own words.
  enum class Answer : std::uint8_t { Nothing, Flat, Beside, Hides, Crowded, Shown };

  explicit ClockDepth(std::filesystem::path cacheDir);
  ~ClockDepth() override;

  // Runs when front() has something new to say.
  void setOnReady(std::function<void()> ready) { m_ready = std::move(ready); }
  // A mask that is not there yet is waited for on `files`, for an owner nothing else tells (the lock process).
  void setFileWatcher(FileWatcher* files);
  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& faces) override;
  [[nodiscard]] Answer answer() const;
  // A mask may have been made: the next front() looks again.
  void forget() { m_stale = true; }

private:
  struct Key {
    ClockBackdrop backdrop;
    DepthBox box;
    std::string place;
    bool operator==(const Key&) const = default;
  };
  // One answer for a wallpaper and a clock place, whatever the box of the minute or second.
  struct Verdict {
    ClockBackdrop backdrop;
    std::string place;
    bool readable = false;
    bool crowded = false;
  };
  struct Loaded;

  [[nodiscard]] bool judged() const;
  void load(const ClockFaces& faces);
  void onLoaded(std::uint64_t generation, Loaded loaded);
  void awaitMask(const std::filesystem::path& maskFile);
  void stopAwaiting();

  const std::filesystem::path m_cacheDir;
  std::function<void()> m_ready;
  FileWatcher* m_files = nullptr;
  std::optional<FileWatcher::WatchId> m_watch;
  std::optional<Key> m_key;
  // The cut for m_key; nullopt until the first load of it ends.
  std::optional<std::vector<std::uint8_t>> m_cut;
  std::optional<Verdict> m_verdict;
  // Of the mask that m_cut was cut from: that there is one, and that nothing is in front anywhere in it.
  bool m_found = false;
  bool m_flat = false;
  std::uint64_t m_generation = 0;
  bool m_stale = false;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};

// Why nothing stands in front of a clock, as the key of a text; empty when something does or there is nothing to say.
// `status`: of the wallpaper's mask; none = there is nothing that could make one.
[[nodiscard]] std::string_view depthNoteFor(std::optional<WallpaperDepth::Status> status, ClockDepth::Answer answer);
