// The code reader on drawn pictures: every kind, tilted, small, inverted, on a 4K picture, broken pictures and a stop.
#include "capture/code_reader.h"
#include "code_fixtures.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <optional>
#include <print>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace capture;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL {}", what);
    }
  }

  struct Ink {
    std::uint8_t dark = 0;
    std::uint8_t light = 255;
  };

  ScreencopyImage blank(int width, int height, std::uint8_t shade = 255) {
    ScreencopyImage image{.width = width, .height = height, .yInvert = false, .rgba = {}};
    image.rgba.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U, shade);
    for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
      image.rgba[i] = 255;
    }
    return image;
  }

  void put(ScreencopyImage& image, int x, int y, std::uint8_t shade) {
    if (x < 0 || y < 0 || x >= image.width || y >= image.height) {
      return;
    }
    const std::size_t at =
        ((static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width)) + static_cast<std::size_t>(x)) * 4U;
    image.rgba[at] = image.rgba[at + 1] = image.rgba[at + 2] = shade;
  }

  // An odd number of modules lies on whole pixels around a half one.
  struct Center {
    double x;
    double y;
  };

  // Draws the modules around `center`, turned by `degrees`, with a quiet zone of four modules (ten beside a bar code).
  // Returns the corners of the code itself.
  std::array<PicturePoint, 4> draw(
      ScreencopyImage& image, std::span<const std::string_view> rows, double module, Center center, double degrees,
      Ink ink = {}, double rowHeight = 1.0
  ) {
    const auto columns = static_cast<double>(rows.front().size());
    const double height = static_cast<double>(rows.size()) * rowHeight;
    const double quiet = rows.size() == 1 ? 10.0 : 4.0;
    const double angle = degrees * std::numbers::pi / 180.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double reach = (std::hypot(columns, height) / 2.0 + quiet) * module;
    constexpr int kSamples = 3;
    for (int y = static_cast<int>(center.y - reach); y <= static_cast<int>(center.y + reach); ++y) {
      for (int x = static_cast<int>(center.x - reach); x <= static_cast<int>(center.x + reach); ++x) {
        int inside = 0;
        int dark = 0;
        for (int i = 0; i < kSamples * kSamples; ++i) {
          const double px = x + (((i % kSamples) + 0.5) / kSamples) - center.x;
          const double py = y + (((i / kSamples) + 0.5) / kSamples) - center.y;
          const double u = ((px * c) + (py * s)) / module + (columns / 2.0);
          const double v = ((py * c) - (px * s)) / module + (height / 2.0);
          if (u < -quiet || v < -quiet || u >= columns + quiet || v >= height + quiet) {
            continue;
          }
          ++inside;
          if (u >= 0
              && v >= 0
              && u < columns
              && v < height
              && rows[static_cast<std::size_t>(v / rowHeight)][static_cast<std::size_t>(u)] == '#') {
            ++dark;
          }
        }
        if (inside > 0) {
          put(image, x, y, static_cast<std::uint8_t>(((ink.dark * dark) + (ink.light * (inside - dark))) / inside));
        }
      }
    }
    const auto corner = [&](double u, double v) {
      const double dx = (u - (columns / 2.0)) * module;
      const double dy = (v - (height / 2.0)) * module;
      return PicturePoint{
          .x = static_cast<int>(std::lround(center.x + (dx * c) - (dy * s))),
          .y = static_cast<int>(std::lround(center.y + (dx * s) + (dy * c))),
      };
    };
    return {corner(0, 0), corner(columns, 0), corner(columns, height), corner(0, height)};
  }

  double farthest(const std::array<PicturePoint, 4>& a, const std::array<PicturePoint, 4>& b) {
    double most = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
      most = std::max(most, std::hypot(a[i].x - b[i].x, a[i].y - b[i].y));
    }
    return most;
  }

  std::vector<ReadCode> read(const ScreencopyImage& image, std::optional<PictureArea> area = std::nullopt) {
    auto codes = readCodes(image, area);
    check(codes.has_value(), "the picture is read");
    return codes.value_or(std::vector<ReadCode>{});
  }

  void expectOne(
      const std::string& what, const ScreencopyImage& image, CodeKind kind, std::string_view text,
      std::optional<std::array<PicturePoint, 4>> corners = std::nullopt, double tolerance = 0.0
  ) {
    const auto codes = read(image);
    check(codes.size() == 1, std::format("{}: one code, found {}", what, codes.size()));
    if (codes.empty()) {
      return;
    }
    check(codes[0].kind == kind, what + ": the kind");
    check(codes[0].text == text, std::format("{}: the text, read '{}'", what, codes[0].text));
    if (corners.has_value()) {
      const double off = farthest(codes[0].corners, *corners);
      check(off <= tolerance, std::format("{}: a corner is {:.1f} px off", what, off));
    }
  }

  std::span<const std::string_view> one(const std::string_view& bars) { return {&bars, 1}; }

  constexpr std::string_view kAddress = "https://example.org/a?b=1";

  void testKinds() {
    struct Case {
      std::string name;
      std::span<const std::string_view> rows;
      double rowHeight;
      CodeKind kind;
      std::string_view text;
    };
    const std::array cases{
        Case{"QR", code_fixtures::kQrAddress, 1, CodeKind::Qr, kAddress},
        Case{"QR in Devanagari", code_fixtures::kQrNepali, 1, CodeKind::Qr, "नमस्ते"},
        Case{"Micro QR", code_fixtures::kMicroQr, 1, CodeKind::MicroQr, "ANDROMEDA"},
        Case{"Aztec", code_fixtures::kAztec, 1, CodeKind::Aztec, "Boarding 7A"},
        Case{"Data Matrix", code_fixtures::kDataMatrix, 1, CodeKind::DataMatrix, "PART-0042"},
        Case{"PDF417", code_fixtures::kPdf417, 4, CodeKind::Pdf417, "Andromeda licence"},
        Case{"EAN-13", one(code_fixtures::kEan13), 40, CodeKind::Ean13, "5901234123457"},
        Case{"EAN-8", one(code_fixtures::kEan8), 40, CodeKind::Ean8, "96385074"},
        Case{"Code 128", one(code_fixtures::kCode128), 40, CodeKind::Code128, "Andromeda-42"},
        Case{"Code 39", one(code_fixtures::kCode39), 40, CodeKind::Code39, "DESK42"},
        Case{"ITF", one(code_fixtures::kItf), 40, CodeKind::Itf, "12345678"},
    };
    for (const Case& c : cases) {
      for (const double degrees : {0.0, 90.0, 180.0}) {
        for (const Ink ink : {Ink{}, Ink{.dark = 235, .light = 30}}) {
          ScreencopyImage image = blank(700, 700, ink.light);
          draw(image, c.rows, 3, {350, 350}, degrees, ink, c.rowHeight);
          expectOne(
              std::format("{} at {} degrees{}", c.name, degrees, ink.dark > ink.light ? ", inverted" : ""), image,
              c.kind, c.text
          );
        }
      }
    }
  }

  void testTilted() {
    for (const double degrees : {0.0, 8.0, 20.0, 45.0, 73.0, 90.0, 135.0, 180.0, 260.0}) {
      ScreencopyImage image = blank(500, 500, 220);
      const auto corners = draw(image, code_fixtures::kQrAddress, 6, {240, 250}, degrees);
      expectOne(std::format("QR tilted {}", degrees), image, CodeKind::Qr, kAddress, corners, 9.0);
    }
    for (const double degrees : {5.0, 15.0, -12.0}) {
      ScreencopyImage image = blank(600, 400, 220);
      draw(image, one(code_fixtures::kEan13), 4, {300, 200}, degrees, {}, 45);
      expectOne(std::format("EAN-13 tilted {}", degrees), image, CodeKind::Ean13, "5901234123457");
    }
  }

  void testSmall() {
    for (const double module : {1.0, 1.5, 2.0, 2.5}) {
      ScreencopyImage image = blank(200, 160, 245);
      const auto corners = draw(image, code_fixtures::kQrAddress, module, {90.5, 80.5}, 0);
      expectOne(std::format("QR with modules of {} px", module), image, CodeKind::Qr, kAddress, corners, 3.0);
    }
  }

  // A 4K desktop: stripes, a gradient and grain, which is what a wallpaper with windows amounts to.
  ScreencopyImage desktop(int width, int height) {
    ScreencopyImage image = blank(width, height);
    std::mt19937 random(7);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const int shade =
            ((x * 90) / width) + ((y * 60) / height) + ((y / 37) % 3 * 20) + static_cast<int>(random() % 24U);
        put(image, x, y, static_cast<std::uint8_t>(shade));
      }
    }
    return image;
  }

  void testLargePicture() {
    ScreencopyImage image = desktop(3840, 2160);
    draw(image, code_fixtures::kQrAddress, 3, {200, 150}, 0);
    draw(image, code_fixtures::kQrAddress, 3, {3700, 2050}, 0);
    // On the seam of two tiles.
    const auto seam = draw(image, code_fixtures::kQrNepali, 5, {1280, 900}, 0);
    draw(image, code_fixtures::kQrAddress, 32, {2500, 1080}, 10);
    const auto start = std::chrono::steady_clock::now();
    const auto codes = read(image);
    const auto took = std::chrono::steady_clock::now() - start;
    std::println("4K picture: {} ms", std::chrono::duration_cast<std::chrono::milliseconds>(took).count());

    const auto count = [&](std::string_view text) { return std::ranges::count(codes, text, &ReadCode::text); };
    check(count(kAddress) == 3, "4K: the same address in three places, one of them 800 px wide, is three codes");
    check(count("नमस्ते") == 1, "4K: a code on a seam is one code");
    check(codes.size() == 4, std::format("4K: nothing else, found {}", codes.size()));
    check(
        std::ranges::is_sorted(
            codes, {}, [](const ReadCode& c) { return std::ranges::min(c.corners, {}, &PicturePoint::y).y; }
        ),
        "4K: top to bottom"
    );
    for (const ReadCode& code : codes) {
      if (code.text == "नमस्ते") {
        check(farthest(code.corners, seam) <= 8.0, "4K: the corners on a seam");
      }
    }
  }

  void testArea() {
    ScreencopyImage image = blank(900, 500, 230);
    draw(image, code_fixtures::kQrAddress, 4, {200, 250}, 0);
    const auto right = draw(image, code_fixtures::kQrNepali, 4, {650, 250}, 0);
    auto codes = read(image, PictureArea{.x = 450, .y = 100, .width = 400, .height = 300});
    check(codes.size() == 1 && codes[0].text == "नमस्ते", "an area leaves out the code beside it");
    check(!codes.empty() && farthest(codes[0].corners, right) <= 6.0, "corners count from the picture, not the area");
    codes = read(image, PictureArea{.x = 450, .y = -50, .width = std::numeric_limits<int>::max(), .height = 5000});
    check(codes.size() == 1, "an area past the edges is cut to the picture");

    // The same picture stored bottom row first.
    ScreencopyImage flipped = image;
    flipped.yInvert = true;
    const std::size_t stride = static_cast<std::size_t>(image.width) * 4U;
    for (int y = 0; y < image.height; ++y) {
      std::copy_n(
          image.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * stride), stride,
          flipped.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(image.height - 1 - y) * stride)
      );
    }
    codes = read(flipped, PictureArea{.x = 450, .y = 100, .width = 400, .height = 300});
    check(codes.size() == 1 && farthest(codes[0].corners, right) <= 6.0, "a picture stored upside down");

    // Dark modules on nothing: a window with a see-through background.
    ScreencopyImage clear = blank(300, 300);
    draw(clear, code_fixtures::kQrAddress, 6, {150, 150}, 0);
    for (std::size_t i = 0; i < clear.rgba.size(); i += 4) {
      clear.rgba[i + 3] = static_cast<std::uint8_t>(255 - clear.rgba[i]);
      clear.rgba[i] = clear.rgba[i + 1] = clear.rgba[i + 2] = 0;
    }
    expectOne("a see-through background", clear, CodeKind::Qr, kAddress);
  }

  void testBroken() {
    constexpr int kMax = std::numeric_limits<int>::max();
    const auto bad = [](const ScreencopyImage& image, std::optional<PictureArea> area, const std::string& what) {
      const auto result = readCodes(image, area);
      check(!result.has_value() && result.error() == CodeReadError::BadPicture, what);
    };
    bad({}, std::nullopt, "an empty picture");
    bad({.width = -4, .height = -4, .yInvert = false, .rgba = std::vector<std::uint8_t>(64)}, std::nullopt,
        "a negative size");
    bad({.width = 100, .height = 100, .yInvert = false, .rgba = std::vector<std::uint8_t>(39999)}, std::nullopt,
        "one byte short");
    bad({.width = kMax, .height = kMax, .yInvert = false, .rgba = std::vector<std::uint8_t>(400)}, std::nullopt,
        "a size far beyond the bytes");
    const ScreencopyImage fine = blank(64, 64);
    bad(fine, PictureArea{.x = 64, .y = 0, .width = 10, .height = 10}, "an area beside the picture");
    bad(fine, PictureArea{.x = 0, .y = 0, .width = 0, .height = 10}, "an area of nothing");
    bad(fine, PictureArea{.x = kMax, .y = kMax, .width = kMax, .height = kMax}, "an area at the end of the numbers");
    for (const auto& [width, height] : {std::pair{1, 1}, {1, 3000}, {3000, 1}, {2, 2}, {4000, 3}}) {
      check(read(blank(width, height)).empty(), std::format("{}x{} has no code", width, height));
    }
    // A code with a third of it torn off gives nothing or its true text, never another one.
    ScreencopyImage torn = blank(400, 400);
    draw(torn, code_fixtures::kQrAddress, 8, {200, 200}, 0);
    for (int y = 230; y < 400; ++y) {
      for (int x = 0; x < 400; ++x) {
        put(torn, x, y, 255);
      }
    }
    check(std::ranges::all_of(read(torn), [](const ReadCode& c) { return c.text == kAddress; }), "a torn code");
  }

  void testNothingToFind() {
    // Lines of blocks as wide and high as letters, at three text sizes, dark on light and light on dark.
    std::mt19937 random(11);
    for (const int size : {1, 2, 3}) {
      for (const Ink ink : {Ink{.dark = 30, .light = 250}, Ink{.dark = 230, .light = 20}}) {
        ScreencopyImage page = blank(1600, 1000, ink.light);
        for (int line = 20; line + (9 * size) < page.height; line += 16 * size) {
          for (int letter = 20; letter + (5 * size) < page.width; letter += 7 * size) {
            const unsigned stems = random() % 32U;
            const unsigned beams = random() % 512U;
            for (int y = 0; y < 9 * size; ++y) {
              for (int x = 0; x < 5 * size; ++x) {
                if (((stems >> (x / size)) & 1U) != 0U && ((beams >> (y / size)) & 1U) != 0U) {
                  put(page, letter + x, line + y, ink.dark);
                }
              }
            }
          }
        }
        const auto codes = read(page);
        check(codes.empty(), std::format("a page of text has no code, found {}", codes.empty() ? "" : codes[0].text));
      }
    }
  }

  void testStop() {
    std::stop_source stop;
    stop.request_stop();
    auto result = readCodes(blank(50, 50), std::nullopt, stop.get_token());
    check(!result.has_value() && result.error() == CodeReadError::Cancelled, "stopped before the start");

    const ScreencopyImage huge = desktop(7680, 4320);
    std::stop_source later;
    std::chrono::steady_clock::time_point asked;
    std::jthread asker([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      asked = std::chrono::steady_clock::now();
      later.request_stop();
    });
    result = readCodes(huge, std::nullopt, later.get_token());
    const auto end = std::chrono::steady_clock::now();
    asker.join();
    check(!result.has_value() && result.error() == CodeReadError::Cancelled, "stopped in the middle of an 8K picture");
    std::println(
        "8K picture: stopped {} ms after the request",
        std::chrono::duration_cast<std::chrono::milliseconds>(end - asked).count()
    );
  }

  void testAddress() {
    const auto host = [](std::string_view text) {
      const auto address = webAddress(text);
      check(!address.has_value() || address->full == text, "an address is shown and opened unchanged");
      return address.has_value() ? address->host : std::string("-");
    };
    check(host("https://example.org/a?b=1") == "example.org", "https");
    check(host("HTTP://Example.ORG:8080/x") == "example.org", "capitals and a port");
    check(host("https://[::1]:80/") == "[::1]", "an IPv6 host");
    check(host("https://example.org?@evil.test") == "example.org", "an @ after the host is part of the address");
    for (const std::string_view text :
         {"", "https://", "https:///a", "example.org", "javascript:alert(1)", "file:///etc/passwd", "WIFI:S:home;;",
          "https://example.org@evil.test/", "https://user:word@example.org", "https://exa mple.org",
          "https://example.org\nhttps://evil.test", "https://example.org\\@evil.test", "https://ex\xD0\xB0mple.org",
          "https://example.org/\xE2\x80\xAEgpj.exe", " https://example.org"}) {
      check(host(text) == "-", std::format("not an address to open: '{}'", text));
    }
  }

} // namespace

int main() {
  testKinds();
  testTilted();
  testSmall();
  testLargePicture();
  testArea();
  testBroken();
  testNothingToFind();
  testStop();
  testAddress();
  if (g_failures == 0) {
    std::println("code reader: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
