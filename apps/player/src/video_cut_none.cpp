#include "video_cut.h"

// Where the app comes without encoders (macOS: its FFmpeg has none for H.264) nothing is cut.
namespace video_cut {

  Result write(const std::vector<Part>& /*parts*/, const std::filesystem::path& /*to*/, const std::function<void(double)>& /*progress*/,
               const std::atomic<bool>& /*stop*/) {
    return {.error = Error::NoEncoder};
  }

  std::string extensionFor(const std::filesystem::path& first) { return first.extension().string(); }
  double nearestPicture(const std::filesystem::path& /*file*/, double at) { return at; }
  double nextPicture(const std::filesystem::path& /*file*/, double at, bool /*forward*/) { return at; }
  Facts look(const std::filesystem::path& /*file*/) { return {}; }

  std::vector<Picture> pictures(const std::filesystem::path& /*file*/, const View& /*view*/, const std::vector<double>& times,
                                double /*slack*/, int /*width*/, int /*height*/, const std::atomic<bool>& /*stop*/) {
    return std::vector<Picture>(times.size());
  }

} // namespace video_cut
