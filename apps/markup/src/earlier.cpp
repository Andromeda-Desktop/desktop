#include "earlier.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace markup_app {
  namespace {

    constexpr std::array<std::string_view, 6> kKinds{".png", ".jpg", ".jpeg", ".webp", ".jxl", ".avif"};
    constexpr std::time_t kNow = 60;

    bool isPicture(const std::filesystem::path& path) {
      std::string kind = path.extension().string();
      std::ranges::transform(kind, kind.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return std::ranges::contains(kKinds, kind);
    }

  } // namespace

  std::vector<EarlierPicture> earlierPictures(const std::filesystem::path& folder, std::size_t count) {
    std::vector<EarlierPicture> pictures;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code fileError;
      if (!isPicture(it->path()) || !it->is_regular_file(fileError)) {
        continue;
      }
      const auto written = it->last_write_time(fileError);
      if (fileError) {
        continue;
      }
      pictures.push_back({
          .path = it->path(),
          .taken = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
              std::chrono::file_clock::to_sys(written)
          ),
      });
    }
    const std::size_t kept = std::min(count, pictures.size());
    std::ranges::partial_sort(
        pictures, pictures.begin() + static_cast<std::ptrdiff_t>(kept), std::ranges::greater{}, &EarlierPicture::taken
    );
    pictures.resize(kept);
    return pictures;
  }

  When whenTaken(std::time_t taken, std::time_t now) {
    if (now - taken < kNow) {
      return When::Now;
    }
    // Days as the clock on the wall counts them.
    std::tm day{};
    localtime_r(&now, &day);
    day.tm_hour = day.tm_min = day.tm_sec = 0;
    const auto dayBefore = [&day](int days) {
      std::tm then = day;
      then.tm_mday -= days;
      then.tm_isdst = -1;
      return std::mktime(&then);
    };
    if (taken >= dayBefore(0)) {
      return When::Today;
    }
    if (taken >= dayBefore(1)) {
      return When::Yesterday;
    }
    return taken >= dayBefore(6) ? When::ThisWeek : When::Before;
  }

} // namespace markup_app
