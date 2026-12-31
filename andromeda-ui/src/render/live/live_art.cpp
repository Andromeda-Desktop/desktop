#include "render/live/live_art.h"

#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "render/live/sakura.h"
#include "render/live/turning_galaxy.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <limits>
#include <stb/stb_image_resize2.h>
#include <utility>

namespace live {

  namespace {
    constexpr Logger kLog("live-art");

    std::uint64_t nextId() {
      static std::atomic<std::uint64_t> last{0};
      return ++last;
    }

    // To `width`, when it is wider.
    bool shrink(Pixels& image, int width) {
      if (width >= image.width) {
        return true;
      }
      const int height =
          std::max(static_cast<int>(std::lround(static_cast<double>(image.height) * width / image.width)), 1);
      std::vector<std::uint8_t> resized(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
      if (stbir_resize_uint8_linear(
              image.rgba.data(), image.width, image.height, 0, resized.data(), width, height, 0, STBIR_RGBA_PM
          )
          == nullptr) {
        return false;
      }
      image = {.width = width, .height = height, .rgba = std::move(resized)};
      return true;
    }
  } // namespace

  Art::Art(Kind kind) : m_kind(kind), m_id(nextId()) {}

  bool readPixels(const std::filesystem::path& file, int width, Pixels& out) {
    auto image = loadImageFile(file.string());
    if (!image.has_value()) {
      kLog.warn("{}: {}", file.string(), image.error());
      return false;
    }
    out = {.width = image->width, .height = image->height, .rgba = std::move(image->rgba)};
    return shrink(out, width);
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

  std::optional<Depth> readDepth(const std::string& still, int width) {
    const std::filesystem::path path(still);
    if (path.parent_path().filename() != "sakura") {
      return std::nullopt;
    }
    Depth depth{.sway = Sakura::kSway};
    Pixels& picture = depth.picture;
    if (!readPixels(path, std::numeric_limits<int>::max(), picture)) {
      return std::nullopt;
    }
    depth.stillWidth = picture.width;
    depth.stillHeight = picture.height;
    if (!shrink(picture, width)) {
      return std::nullopt;
    }
    const std::shared_ptr<Sakura> art = Sakura::readFront(path, picture.width);
    std::vector<std::uint8_t> front;
    if (art == nullptr
        || !art->front(
            static_cast<float>(picture.width) / static_cast<float>(picture.height),
            {.across = picture.width, .down = picture.height}, front
        )) {
      return std::nullopt;
    }
    for (std::size_t at = 0; at < front.size(); ++at) {
      picture.rgba[at * 4 + 3] = front[at];
    }
    return depth;
  }

} // namespace live
