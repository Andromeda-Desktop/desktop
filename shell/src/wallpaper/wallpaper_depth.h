#pragma once

#include "core/process/process.h"
#include "core/signal.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Makes a foreground mask (255 = stands in front) for each shown wallpaper with andromeda-depth, cached as a gray PNG
// of the wallpaper's own size. Beside it lies the picture at the size the mask was made at, the mask in its alpha.
class WallpaperDepth {
public:
  enum class State : std::uint8_t { Unknown, Looking, Waiting, Running, Ready, Failed };
  // What there is to say of a wallpaper's mask to whoever turned the effect on. NotAllowed: `allowed` says no for now;
  // Moving: an animated picture never gets one.
  enum class Status : std::uint8_t { Making, NotAllowed, Moving, Unreadable, Ready };

  static constexpr std::size_t kCachedMasks = 8;

  // Where the masks are kept.
  [[nodiscard]] static std::filesystem::path defaultCacheDir();
  // The file that holds the mask of `wallpaperPath` as it is now, once one is made; nullopt when the wallpaper cannot
  // be read. Reads the disk. A process that only shows masks (the lock screen) needs no service.
  [[nodiscard]] static std::optional<std::filesystem::path>
  maskFileFor(const std::filesystem::path& cacheDir, const std::string& wallpaperPath);
  // The picture that belongs to `maskFile`; it is there before the mask is.
  [[nodiscard]] static std::filesystem::path pictureFileFor(const std::filesystem::path& maskFile);

  using StartHelper = std::function<
      bool(const std::vector<std::string>& args, process::RunCallbacks callbacks, process::RunOptions options)>;

  WallpaperDepth(
      std::string helperPath, std::string modelPath, std::filesystem::path cacheDir, StartHelper startHelper,
      std::function<bool()> allowed
  );
  ~WallpaperDepth();

  WallpaperDepth(const WallpaperDepth&) = delete;
  WallpaperDepth& operator=(const WallpaperDepth&) = delete;

  void setWanted(bool wanted);
  void setWallpapers(std::vector<std::string> paths);
  void allowedChanged();

  [[nodiscard]] std::optional<std::string> maskPath(const std::string& wallpaperPath) const;
  [[nodiscard]] std::optional<State> state(const std::string& wallpaperPath) const;
  [[nodiscard]] Status status(const std::string& wallpaperPath) const;
  // A shown wallpaper has its turn to come.
  [[nodiscard]] bool waiting() const;
  // A shown wallpaper got its mask or lost it, or gets none.
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }

private:
  enum class Event : std::uint8_t { Check, Cached, Missing, Start, Defer, Done, Broke, Forget };

  struct Entry {
    State state = State::Unknown;
    std::string key; // the file version being made
    std::optional<std::string> mask;
    std::optional<std::string> failedKey; // empty: the file could not be read
    bool animated = false;                // why it failed
    std::uint64_t lookup = 0;
  };

  struct Lookup;
  struct Decoded;
  struct Written;
  using Cancel = std::shared_ptr<std::atomic<bool>>;

  [[nodiscard]] static State transition(State from, Event event) noexcept;
  static void apply(Entry& entry, Event event) noexcept { entry.state = transition(entry.state, event); }

  [[nodiscard]] bool shown(const std::string& path) const;
  void check(const std::string& path, Entry& entry);
  void onLookup(const std::string& path, std::uint64_t lookup, const Lookup& result);
  void pump();
  void onDecoded(const std::string& path, const Cancel& cancel, Decoded decoded);
  void launch(const std::string& path, const Cancel& cancel, Decoded decoded);
  void write(const std::string& path, const Cancel& cancel, const Decoded& decoded, std::string mask);
  void onWritten(const std::string& path, const Cancel& cancel, const Written& written);
  void setMask(const std::string& path, Entry& entry, std::optional<std::string> mask);
  void fail(const std::string& path, Entry& entry, const std::string& key, const std::string& reason);
  void endJob(const std::string& path);
  void flush();

  const std::string m_helperPath;
  const std::string m_modelPath;
  const std::filesystem::path m_cacheDir;
  const StartHelper m_startHelper;
  const std::function<bool()> m_allowed;

  bool m_wanted = false;
  bool m_busy = false; // a decode, helper or write is in flight, cancelled or not
  bool m_dirty = false;
  std::uint64_t m_lookups = 0;
  Cancel m_cancel;
  std::vector<std::string> m_shown;
  std::unordered_map<std::string, Entry> m_entries;
  Signal<> m_changed;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};
