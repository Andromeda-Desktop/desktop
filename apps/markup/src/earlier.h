#pragma once

#include <chrono>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

// The pictures of the Screenshots folder that the sidebar offers.
namespace markup_app {

  struct EarlierPicture {
    std::filesystem::path path;
    std::chrono::system_clock::time_point taken;
    bool operator==(const EarlierPicture&) const = default;
  };

  // The newest first, at most `count`. Reads the folder, so not for the main thread.
  [[nodiscard]] std::vector<EarlierPicture> earlierPictures(const std::filesystem::path& folder, std::size_t count);

  // What names a time shown beside others: how long ago, as far as that says more than the date.
  enum class When : std::uint8_t { Now, Today, Yesterday, ThisWeek, Before };
  [[nodiscard]] When whenTaken(std::time_t taken, std::time_t now);

} // namespace markup_app
