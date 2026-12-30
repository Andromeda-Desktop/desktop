#include "render/live/live_art.h"

#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "render/live/sakura.h"
#include "render/live/turning_galaxy.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <stb/stb_image_resize2.h>
#include <utility>

namespace live {

  namespace {
    constexpr Logger kLog("live-art");

    std::uint64_t nextId() {
      static std::atomic<std::uint64_t> last{0};
      return ++last;
    }
  } // namespace

  Art::Art(Kind kind) : m_kind(kind), m_id(nextId()) {}

  bool readPixels(const std::filesystem::path& file, int width, Pixels& out) {
    auto image = loadImageFile(file.string());
    if (!image.has_value()) {
      kLog.warn("{}: {}", file.string(), image.error());
      return false;
    }
    if (width < image->width) {
      const int height =
          std::max(static_cast<int>(std::lround(static_cast<double>(image->height) * width / image->width)), 1);
      std::vector<std::uint8_t> resized(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
      if (stbir_resize_uint8_linear(
              image->rgba.data(), image->width, image->height, 0, resized.data(), width, height, 0, STBIR_RGBA_PM
          )
          == nullptr) {
        return false;
      }
      image->rgba = std::move(resized);
      image->width = width;
      image->height = height;
    }
    out = {.width = image->width, .height = image->height, .rgba = std::move(image->rgba)};
    return true;
  }

  std::shared_ptr<Art> readArt(const std::string& still, int width, int height) {
    const std::filesystem::path path(still);
    if (path.parent_path().filename() == "sakura") {
      return Sakura::read(path, width, height);
    }
    if (path.parent_path().filename() == "galaxy") {
      return TurningGalaxy::read(path, width, height);
    }
    return nullptr;
  }

} // namespace live
