#pragma once

#include <cstdint>
#include <optional>
#include <sdbus-c++/Types.h>
#include <span>
#include <vector>

// How the shell and the mark-up window pass a picture: one call with the picture, whose reply is the finished one. The
// window writes no file and no clipboard, so the shell delivers what comes back as it delivers any screenshot.
namespace markup_wire {

  inline constexpr auto kApp = "dev.andromeda.Markup";
  // Only it may call; the reply can carry any picture of the Screenshots folder.
  inline constexpr auto kShell = "org.andromeda.Shell1";
  inline constexpr auto kPath = "/dev/andromeda/Markup";
  inline constexpr auto kInterface = "dev.andromeda.Markup1";
  // Edit(picture h, width u, height u, options a{sv}) -> (how u, picture h, width u, height u). The call lasts as long
  // as the window. Cancelled comes with an empty picture.
  inline constexpr auto kEdit = "Edit";

  // Options.
  inline constexpr auto kTitle = "title";   // s: what the picture shows, for the header
  inline constexpr auto kFolder = "folder"; // s: the Screenshots folder, for the earlier pictures

  enum class How : std::uint32_t { Cancelled = 0, Copy = 1, Done = 2 };

  // The longest side of a picture either end takes, and the most pixels.
  inline constexpr std::uint32_t kMaxSide = 32768;
  inline constexpr std::uint64_t kMaxPixels = 256ULL * 1024 * 1024;

  // Straight RGBA, 8 bits each, rows without gaps, in a sealed file in memory: the reader can map it without fear that
  // it shrinks or changes. Empty when the memory cannot be had.
  [[nodiscard]] std::optional<sdbus::UnixFd> seal(std::span<const std::uint8_t> rgba);
  // The bytes of a width x height picture. Nothing when the file is not sealed, is too small, or the size is not a
  // picture's.
  [[nodiscard]] std::optional<std::vector<std::uint8_t>>
  read(const sdbus::UnixFd& fd, std::uint32_t width, std::uint32_t height);

} // namespace markup_wire
