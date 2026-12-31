#include "render/core/image_encoder.h"
#include "shell/auth/still_front.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

// The login screen's front: from the small picture beside the wallpaper, and nothing else.
namespace {

  // 320x180, `covered` from row `top` down.
  void writeSmall(const std::filesystem::path& file, int top) {
    constexpr int kW = 320;
    constexpr int kH = 180;
    std::vector<std::uint8_t> pixels;
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        pixels.insert(pixels.end(), {90, 120, 160, static_cast<std::uint8_t>(y >= top ? 255 : 0)});
      }
    }
    const auto png = encodePng(pixels.data(), kW, kH);
    TEST_CHECK(!png.empty());
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  }

  // Two digits as bars, 400x200 at 400, 300 on a 1920x1080 screen.
  GlassCoverage digits() {
    GlassCoverage mask{.pixelWidth = 400, .pixelHeight = 200, .x = 400, .y = 300, .width = 400, .height = 200};
    mask.alpha.assign(std::size_t{400} * 200, 0);
    for (int y = 20; y < 180; ++y) {
      for (int x = 0; x < 400; ++x) {
        if ((x > 40 && x < 100) || (x > 240 && x < 300)) {
          mask.alpha[static_cast<std::size_t>(y) * 400 + static_cast<std::size_t>(x)] = 255;
        }
      }
    }
    return mask;
  }

} // namespace

TEST_MAIN(still_front) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("still-front-" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);
  const std::filesystem::path wallpaper = dir / "wallpaper.jpg";
  TEST_CHECK(StillFront::fileFor(wallpaper) == dir / "wallpaper.front.png");

  const GlassCoverage mask = digits();
  int judged = 0;
  const auto faces = [&](std::string place) {
    return ClockFaces{.place = std::move(place), .draw = [&] {
                        ++judged;
                        return [&] { return std::vector<GlassCoverage>(10, mask); };
                      }};
  };
  const ClockBackdrop backdrop{.wallpaper = wallpaper.string(), .view = {.screenWidth = 1920, .screenHeight = 1080}};

  StillFront front;
  TEST_CHECK(!front.load(wallpaper) && front.mask() == nullptr);
  TEST_CHECK(front.front(backdrop, mask, faces("a")).value().empty());

  // Nothing in front in it: the clock's place is still found by it.
  writeSmall(StillFront::fileFor(wallpaper), 180);
  TEST_CHECK(front.load(wallpaper) && front.mask() != nullptr);
  TEST_CHECK(front.front(backdrop, mask, faces("a")).value().empty() && judged == 0);

  // From 456 down on the screen, 156 into the digits: a little of them is covered.
  writeSmall(StillFront::fileFor(wallpaper), 76);
  TEST_CHECK(front.load(wallpaper));
  const auto cut = front.front(backdrop, mask, faces("a")).value();
  TEST_CHECK(cut.size() == mask.alpha.size());
  TEST_CHECK(cut[std::size_t{100} * 400 + 70] == 0 && cut[std::size_t{170} * 400 + 70] > 200);
  // The answer holds at every minute, and is judged again at another place.
  TEST_CHECK(front.front(backdrop, mask, faces("a")).value() == cut && judged == 1);
  (void)front.front(backdrop, mask, faces("b"));
  TEST_CHECK(judged == 2);

  // Too much of the digits covered: they stand in front whole.
  writeSmall(StillFront::fileFor(wallpaper), 60);
  TEST_CHECK(front.load(wallpaper));
  TEST_CHECK(front.front(backdrop, mask, faces("a")).value().empty());

  std::filesystem::remove_all(dir);
  return 0;
}
