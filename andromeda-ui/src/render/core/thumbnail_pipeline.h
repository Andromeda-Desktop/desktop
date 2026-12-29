#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// The blocking part of ThumbnailService: call it from a worker thread.
namespace thumbnail_pipeline {

  struct Pixels {
    std::vector<std::uint8_t> rgba;
    int width = 0;
    int height = 0;
  };

  using Generator = std::function<std::optional<Pixels>(const std::string& path, int targetPx)>;

  // A fresh cached thumbnail (the freedesktop cache, then the in-process WebP cache) no larger than targetPx on its
  // long edge. `generate` runs only when no cache has one.
  [[nodiscard]] std::optional<Pixels> resolve(const std::string& path, int targetPx, const Generator& generate);

  // Asks an out-of-process thumbnailer to fill the freedesktop cache; true when it reports the file ready.
  using Thumbnailer = std::function<bool(const std::string& path, int targetPx)>;

  // PNG, JPEG, GIF, BMP and the picture inside a camera's raw file decode in process with wuffs and fill the WebP cache.
  // Every other file, and one of those that wuffs cannot decode, goes to `thumbnailer`.
  [[nodiscard]] std::optional<Pixels>
  generateWith(const std::string& path, int targetPx, const Thumbnailer& thumbnailer);

  // The part of generateWith this process does itself; nullopt: the file needs the thumbnailer.
  [[nodiscard]] std::optional<Pixels> generateHere(const std::string& path, int targetPx);

  // generateWith Thumbnailer1 (andromeda-thumbnailer, sandboxed), unless it failed on this version of the file.
  [[nodiscard]] std::optional<Pixels> generate(const std::string& path, int targetPx);

  // Where the in-process cache keeps a small copy of this version of an image file, near the original in quality
  // (TextureDecodeOptions::smallCopy). Take it before the file is read: a file rewritten meanwhile has another one.
  [[nodiscard]] std::optional<std::filesystem::path> copyPath(const std::string& path, int targetPx);
  [[nodiscard]] std::optional<Pixels> readCopy(const std::filesystem::path& copy);
  void writeCopy(const std::filesystem::path& copy, const std::vector<std::uint8_t>& rgba, int width, int height);

  // Keeps the in-process cache bounded: drops entries unused for 90 days, then the least recently used past 1 GiB
  // (down to 768 MiB). Blocking: run it off the UI thread.
  void pruneCache();

} // namespace thumbnail_pipeline
