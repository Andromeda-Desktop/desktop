// encodePng: the picture comes back pixel for pixel from the project's decoder, the same picture always gives the same
// bytes, and bad sizes and a failed allocation return an empty buffer with the reason.
#include "render/core/image_decoder.h"
#include "render/core/image_encoder.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <print>
#include <random>
#include <sched.h>
#include <string>
#include <sys/resource.h>
#include <unistd.h>
#include <vector>

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}", what);
    }
  }

  struct Picture {
    const char* name;
    int width;
    int height;
    std::vector<std::uint8_t> rgba;
  };

  Picture noise(const char* name, int width, int height) {
    Picture out{name, width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    std::mt19937 rng(static_cast<unsigned>(width * 31 + height));
    for (std::uint8_t& byte : out.rgba) {
      byte = static_cast<std::uint8_t>(rng());
    }
    return out;
  }

  Picture flat(const char* name, int width, int height) {
    Picture out{name, width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    for (std::size_t i = 0; i < out.rgba.size(); ++i) {
      out.rgba[i] = static_cast<std::uint8_t>(i % 4 == 3 ? 255 : 30 + (i % 4) * 7);
    }
    return out;
  }

  // A gradient behind flat windows with rows of short marks, like text.
  Picture screenLike(const char* name, int width, int height) {
    Picture out{name, width, height, std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4)};
    std::mt19937 rng(7);
    const auto fill = [&](int left, int top, int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
      for (int y = top; y < top + h && y < height; ++y) {
        for (int x = left; x < left + w && x < width; ++x) {
          std::uint8_t* px = &out.rgba[(static_cast<std::size_t>(y) * width + x) * 4];
          px[0] = r;
          px[1] = g;
          px[2] = b;
          px[3] = 255;
        }
      }
    };
    for (int y = 0; y < height; ++y) {
      fill(0, y, width, 1, static_cast<std::uint8_t>(40 + y * 120 / height), 60, 110);
    }
    for (int window = 0; window < 6; ++window) {
      const int left = static_cast<int>(rng() % (width / 2 + 1));
      const int top = static_cast<int>(rng() % (height / 2 + 1));
      const std::uint8_t shade = static_cast<std::uint8_t>(20 + window * 40);
      fill(left, top, width / 2, height / 2, shade, shade, shade);
      for (int line = top + 30; line + 12 < top + height / 2; line += 20) {
        for (int x = left + 16; x + 8 < left + width / 2; x += 9) {
          if (rng() % 5 != 0) {
            fill(x + static_cast<int>(rng() % 3), line + static_cast<int>(rng() % 4), 1 + static_cast<int>(rng() % 6),
                 2 + static_cast<int>(rng() % 9), 220, 220, static_cast<std::uint8_t>(180 + rng() % 70));
          }
        }
      }
    }
    return out;
  }

  std::vector<std::uint8_t> roundTrip(const Picture& picture) {
    std::string error;
    const auto png = encodePng(picture.rgba.data(), picture.width, picture.height, &error);
    const std::string name = picture.name;
    check(!png.empty() && error.empty(), name + ": " + error);
    if (png.empty()) {
      return png;
    }
    const auto decoded = decodePngImage(png.data(), png.size());
    if (!decoded) {
      check(false, name + ": " + decoded.error());
      return png;
    }
    check(decoded->width == picture.width && decoded->height == picture.height, name + ": wrong size");
    check(decoded->pixels == picture.rgba, name + ": pixels differ");
    return png;
  }

  void testRefused(const std::uint8_t* rgba, int width, int height, const char* what) {
    std::string error;
    check(encodePng(rgba, width, height, &error).empty() && !error.empty(), what);
    check(encodePng(rgba, width, height).empty(), what);
  }

  std::size_t addressSpace() {
    std::ifstream statm("/proc/self/statm");
    std::size_t pages = 0;
    statm >> pages;
    return pages * static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  }

  // Runs first: no freed memory is there to serve the encoder under the limit.
  void testFailedAllocation() {
    const Picture picture = noise("allocation", 4096, 4096);
    rlimit before{};
    check(getrlimit(RLIMIT_AS, &before) == 0, "getrlimit");
    rlimit tight = before;
    tight.rlim_cur = addressSpace() + (4U << 20);
    check(setrlimit(RLIMIT_AS, &tight) == 0, "setrlimit");
    std::string error;
    const auto png = encodePng(picture.rgba.data(), picture.width, picture.height, &error);
    check(setrlimit(RLIMIT_AS, &before) == 0, "setrlimit back");
    check(png.empty() && !error.empty(), "a failed allocation must give an empty buffer and the reason");
  }

} // namespace

int main() {
  testFailedAllocation();

  const std::vector<Picture> pictures = [] {
    std::vector<Picture> out;
    out.push_back(noise("noise", 1366, 768));
    out.push_back(flat("flat", 1920, 1080));
    out.push_back(screenLike("screen", 1920, 1080));
    out.push_back(noise("1x1", 1, 1));
    out.push_back(noise("one row", 5000, 1));
    out.push_back(noise("one column", 1, 5000));
    out.push_back(screenLike("odd height", 1283, 1009));
    out.push_back(noise("one column over many strips", 1, 500'000));
    out.push_back(noise("rows longer than a strip", 400'000, 3));
    return out;
  }();

  std::vector<std::vector<std::uint8_t>> encoded;
  for (const Picture& picture : pictures) {
    encoded.push_back(roundTrip(picture));
  }

  cpu_set_t all;
  check(sched_getaffinity(0, sizeof(all), &all) == 0, "sched_getaffinity");
  cpu_set_t one;
  CPU_ZERO(&one);
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
    if (CPU_ISSET(cpu, &all)) {
      CPU_SET(cpu, &one);
      break;
    }
  }
  check(sched_setaffinity(0, sizeof(one), &one) == 0, "sched_setaffinity");
  for (std::size_t i = 0; i < pictures.size(); ++i) {
    const Picture& p = pictures[i];
    check(encodePng(p.rgba.data(), p.width, p.height) == encoded[i], std::string(p.name) + ": other bytes on one CPU");
  }
  check(sched_setaffinity(0, sizeof(all), &all) == 0, "sched_setaffinity back");
  for (std::size_t i = 0; i < pictures.size(); ++i) {
    const Picture& p = pictures[i];
    check(encodePng(p.rgba.data(), p.width, p.height) == encoded[i], std::string(p.name) + ": other bytes again");
  }

  const std::uint8_t pixel[4] = {1, 2, 3, 4};
  testRefused(nullptr, 1, 1, "no pixels");
  testRefused(pixel, 0, 1, "zero width");
  testRefused(pixel, 1, 0, "zero height");
  testRefused(pixel, -1, 1, "negative width");
  testRefused(pixel, 1, -1, "negative height");
  testRefused(pixel, 1 << 30, 1 << 30, "size that overflows");
  testRefused(pixel, 1 << 30, 1, "row that overflows");
  testRefused(pixel, 46341, 46341, "size past 2 GiB");

  return g_failures == 0 ? 0 : 1;
}
