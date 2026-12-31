#include "render/core/image_encoder.h"
#include "render/core/thumbnail_pipeline.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <print>
#include <string>
#include <unistd.h>
#include <utime.h>
#include <vector>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::println(stderr, "thumbnail_pipeline_test: {}", what);
      ++g_failures;
    }
  }

  std::uint32_t crc32(const std::string& bytes) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char ch : bytes) {
      crc ^= static_cast<unsigned char>(ch);
      for (int bit = 0; bit < 8; ++bit) {
        crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
      }
    }
    return ~crc;
  }

  std::string be32(std::uint32_t n) {
    return {char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
  }

  // A real PNG with the Thumb::URI and Thumb::MTime text chunks after IHDR.
  void writeThumb(const fs::path& png, const std::string& uri, long long mtime, int size) {
    const std::vector<std::uint8_t> rgba(static_cast<std::size_t>(size) * size * 4, 200);
    const auto encoded = encodePng(rgba.data(), size, size);
    std::string bytes(encoded.begin(), encoded.end());
    std::string text;
    for (const auto& [key, value] : std::array<std::pair<std::string, std::string>, 2>{
             {{"Thumb::URI", uri}, {"Thumb::MTime", std::to_string(mtime)}}}) {
      const std::string body = "tEXt" + key + '\0' + value;
      text += be32(static_cast<std::uint32_t>(body.size() - 4)) + body + be32(crc32(body));
    }
    constexpr std::size_t kAfterIhdr = 8 + 4 + 4 + 13 + 4;
    bytes.insert(kAfterIhdr, text);
    fs::create_directories(png.parent_path());
    std::ofstream(png, std::ios::binary) << bytes;
  }

  // A pure red 4000x3200 baseline JPEG that keeps its last colour (Cr) in a scan of its own.
  std::string redJpegInTwoScans() {
    constexpr int kWidth = 4000;
    constexpr int kHeight = 3200;
    const auto be16 = [](int n) { return std::string{char(n >> 8), char(n)}; };
    const auto segment = [&](int marker, const std::string& body) {
      return std::string{char(0xFF), char(marker)} + be16(static_cast<int>(body.size()) + 2) + body;
    };
    // Each block is one bit "no change of the mean" and one bit "nothing else"; a scan's first block sets the mean.
    const auto scan = [&](const std::string& header, const std::vector<std::string>& firstBlocks) {
      std::string bits;
      for (const std::string& block : firstBlocks) {
        bits += block + "0";
      }
      bits.append(static_cast<std::size_t>((kWidth / 8 * (kHeight / 8)) - 1) * firstBlocks.size() * 2, '0');
      bits.append((8 - (bits.size() % 8)) % 8, '1');
      std::string coded;
      for (std::size_t at = 0; at < bits.size(); at += 8) {
        coded += static_cast<char>(std::stoi(bits.substr(at, 8), nullptr, 2));
        if (coded.back() == char(0xFF)) {
          coded += '\0';
        }
      }
      return segment(0xDA, header) + coded;
    };
    std::string jpeg{char(0xFF), char(0xD8)};
    jpeg += segment(0xDB, std::string(1, '\0') + std::string(64, char(8)));
    jpeg += segment(0xC0, char(8) + be16(kHeight) + be16(kWidth) + std::string("\3\1\x11\0\2\x11\0\3\x11\0", 10));
    // Sizes of the mean's change: 0 is "0", 6 bits "10", 7 bits "110". The other values: only "nothing else".
    jpeg += segment(0xC4, std::string("\0\1\1\1", 4) + std::string(13, '\0') + std::string("\0\6\7", 3));
    jpeg += segment(0xC4, std::string("\x10\1", 2) + std::string(15, '\0') + std::string(1, '\0'));
    jpeg += scan(std::string("\2\1\0\2\0\0\x3F\0", 8), {"10001011", "10010100"}); // Y 76, Cb 85
    jpeg += scan(std::string("\1\3\0\0\x3F\0", 6), {"1101111111"});               // Cr 255
    return jpeg + char(0xFF) + char(0xD9);
  }
} // namespace

TEST_MAIN(thumbnail_pipeline) {
  const fs::path root = fs::temp_directory_path() / ("thumb-pipeline-" + std::to_string(getpid()));
  fs::create_directories(root);
  // Before the first g_get_user_cache_dir(): glib reads it once.
  setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);

  const fs::path file = root / "report.pdf";
  std::ofstream(file) << "%PDF";
  utimbuf times{1700000000, 1700000000};
  utime(file.c_str(), &times);
  char* uri = g_filename_to_uri(file.c_str(), nullptr, nullptr);
  char* md5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, uri, -1);

  int generated = 0;
  const thumbnail_pipeline::Generator counting = [&](const std::string&, int) {
    ++generated;
    return std::optional<thumbnail_pipeline::Pixels>{};
  };

  auto missing = thumbnail_pipeline::resolve(file.string(), 128, counting);
  expect(!missing && generated == 1, "a cache miss runs the generator");

  writeThumb(root / "cache" / "thumbnails" / "large" / (std::string(md5) + ".png"), uri, 1700000000, 256);
  generated = 0;
  auto cached = thumbnail_pipeline::resolve(file.string(), 128, counting);
  expect(generated == 0, "a fresh cached thumbnail runs no generator");
  expect(cached && cached->width == 128 && cached->height == 128, "the large entry is fitted to 128 px");
  expect(cached && cached->rgba.size() == 128U * 128U * 4U, "the pixels are RGBA");

  times = {1700000500, 1700000500};
  utime(file.c_str(), &times);
  generated = 0;
  (void)thumbnail_pipeline::resolve(file.string(), 128, counting);
  expect(generated == 1, "a thumbnail of an older version of the file is not used");

  // HEIF bytes would reach libheif if decoded in process; they must go to the sandboxed thumbnailer.
  const fs::path heif = root / "photo.heif";
  std::ofstream(heif, std::ios::binary) << std::string("\0\0\0\x18" "ftypheic", 12);
  utime(heif.c_str(), &times);
  int thumbnailerRuns = 0;
  const thumbnail_pipeline::Thumbnailer fakeThumbnailer = [&](const std::string& path, int) {
    ++thumbnailerRuns;
    char* heifUri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    char* heifMd5 = g_compute_checksum_for_string(G_CHECKSUM_MD5, heifUri, -1);
    writeThumb(root / "cache" / "thumbnails" / "normal" / (std::string(heifMd5) + ".png"), heifUri, 1700000500, 96);
    g_free(heifMd5);
    g_free(heifUri);
    return freedesktop_thumbnails::Answer::Ready;
  };
  auto made = thumbnail_pipeline::generateWith(heif.string(), 128, fakeThumbnailer);
  expect(thumbnailerRuns == 1, "a HEIF request goes to the thumbnailer");
  expect(made && made->width == 96, "the HEIF thumbnail comes from the thumbnailer's cache entry");
  expect(!thumbnail_pipeline::generateHere(heif.string(), 128), "a HEIF is not decoded in this process");

  // A WebP that the sandboxed decoder failed on is not decoded here; without any thumbnailer it is.
  const std::vector<std::uint8_t> grey(32U * 16U * 4U, 90);
  const fs::path webp = root / "wall.webp";
  thumbnail_pipeline::writeCopy(webp, grey, 32, 16);
  utime(webp.c_str(), &times);
  using freedesktop_thumbnails::Answer;
  bool none = true;
  const auto refused =
      thumbnail_pipeline::generateWith(webp.string(), 128, [](const std::string&, int) { return Answer::Failed; }, &none);
  expect(!refused && !none, "a WebP the thumbnailer failed on is left alone");
  const auto own =
      thumbnail_pipeline::generateWith(webp.string(), 128, [](const std::string&, int) { return Answer::None; }, &none);
  expect(own && own->width == 32 && none, "without a thumbnailer a WebP decodes in process");

  const fs::path png = root / "shot.png";
  const std::vector<std::uint8_t> rgba(64U * 32U * 4U, 90);
  const auto pngBytes = encodePng(rgba.data(), 64, 32);
  std::ofstream(png, std::ios::binary).write(reinterpret_cast<const char*>(pngBytes.data()),
                                             static_cast<std::streamsize>(pngBytes.size()));
  thumbnailerRuns = 0;
  const auto here = thumbnail_pipeline::generateHere(png.string(), 48);
  expect(here && here->width == 48, "a PNG is decoded in this process");
  auto decoded = thumbnail_pipeline::generateWith(png.string(), 128, fakeThumbnailer);
  expect(thumbnailerRuns == 0 && decoded && decoded->width == 64, "a PNG decodes in process");

  // A photo stored on its side: red on the left as stored, so on top once it is upright.
  std::vector<std::uint8_t> sideways(400U * 200U * 4U, 255);
  for (std::size_t i = 0; i < sideways.size(); i += 4) {
    const bool left = i / 4 % 400 < 200;
    sideways[i] = left ? 255 : 0;
    sideways[i + 1] = 0;
    sideways[i + 2] = left ? 0 : 255;
  }
  const auto sidewaysPng = encodePng(sideways.data(), 400, 200);
  std::string turned(sidewaysPng.begin(), sidewaysPng.end());
  const std::string exif("eXIfII\x2A\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0\x06\0\0\0\0\0\0\0", 30);
  turned.insert(8 + 4 + 4 + 13 + 4, be32(static_cast<std::uint32_t>(exif.size() - 4)) + exif + be32(crc32(exif)));
  const fs::path photo = root / "photo.png";
  std::ofstream(photo, std::ios::binary) << turned;
  const auto upright = thumbnail_pipeline::generateHere(photo.string(), 100);
  expect(upright && upright->width == 50 && upright->height == 100, "a turned photo gets an upright thumbnail");
  expect(
      upright && upright->rgba.size() == 50U * 100U * 4U && upright->rgba[0] > 200 && upright->rgba[2] < 50
          && upright->rgba[50U * 99U * 4U] < 50 && upright->rgba[50U * 99U * 4U + 2] > 200,
      "a turned photo's thumbnail is turned the right way"
  );

  // A photo over 12 megapixels is averaged down while it decodes: colours and places stay, to the last row.
  constexpr int kLargeWidth = 5003;
  constexpr int kLargeHeight = 3001;
  std::vector<std::uint8_t> large(static_cast<std::size_t>(kLargeWidth) * kLargeHeight * 4, 255);
  for (std::size_t i = 0; i < large.size(); i += 4) {
    const std::size_t x = i / 4 % kLargeWidth;
    const std::size_t y = i / 4 / kLargeWidth;
    large[i] = x < kLargeWidth / 2 ? 220 : 30;
    large[i + 1] = y < kLargeHeight / 2 ? 200 : 40;
    large[i + 2] = y >= kLargeHeight - 100 ? 240 : 20;
  }
  const fs::path jpeg = root / "large.jpg";
  const auto jpegBytes = encodeJpeg(large.data(), kLargeWidth, kLargeHeight, 90);
  std::ofstream(jpeg, std::ios::binary).write(reinterpret_cast<const char*>(jpegBytes.data()),
                                              static_cast<std::streamsize>(jpegBytes.size()));
  const auto shrunk = thumbnail_pipeline::generateHere(jpeg.string(), 256);
  expect(shrunk && shrunk->width == 256 && shrunk->height == 154, "a large photo keeps its shape");
  const auto near = [&shrunk](int x, int y, std::array<int, 3> rgb) {
    const std::size_t at = static_cast<std::size_t>((y * 256) + x) * 4;
    return shrunk && shrunk->rgba.size() == 256U * 154U * 4U && std::abs(shrunk->rgba[at] - rgb[0]) <= 8
        && std::abs(shrunk->rgba[at + 1] - rgb[1]) <= 8 && std::abs(shrunk->rgba[at + 2] - rgb[2]) <= 8;
  };
  expect(near(20, 20, {220, 200, 20}) && near(230, 20, {30, 200, 20}), "the top of a large photo is right");
  expect(near(20, 120, {220, 40, 20}) && near(230, 152, {30, 40, 240}), "the bottom of a large photo is right");

  const fs::path twoScans = root / "scans.jpg";
  std::ofstream(twoScans, std::ios::binary) << redJpegInTwoScans();
  const auto red = thumbnail_pipeline::generateHere(twoScans.string(), 128);
  expect(
      red && red->width == 128 && red->rgba[0] > 245 && red->rgba[1] < 10 && red->rgba[2] < 10,
      "a large photo with a colour in a later scan keeps that colour"
  );

  // The small copy of a large picture: kept until the file changes, close to the original, alpha included.
  std::vector<std::uint8_t> small(512U * 288U * 4U);
  for (std::size_t i = 0; i < small.size(); i += 4) {
    small[i] = static_cast<std::uint8_t>((i / 4 % 512) / 2);
    small[i + 1] = 120;
    small[i + 2] = 40;
    small[i + 3] = i < small.size() / 2 ? 255 : 128;
  }
  const auto kept = thumbnail_pipeline::copyPath(png.string(), 512);
  expect(kept && !thumbnail_pipeline::readCopy(*kept), "no copy before one is written");
  thumbnail_pipeline::writeCopy(*kept, small, 512, 288);
  const auto copy = thumbnail_pipeline::readCopy(*kept);
  expect(copy && copy->width == 512 && copy->height == 288, "the copy keeps its size");
  expect(
      copy && std::ranges::equal(copy->rgba, small, [](int a, int b) { return std::abs(a - b) <= 12; }),
      "the copy looks like the picture"
  );
  expect(thumbnail_pipeline::copyPath(png.string(), 1024) != kept, "another size is another copy");
  utime(png.c_str(), &times);
  expect(thumbnail_pipeline::copyPath(png.string(), 512) != kept, "a changed file has another copy");
  expect(!thumbnail_pipeline::copyPath((root / "none.png").string(), 512), "a missing file has none");

  g_free(md5);
  g_free(uri);
  fs::remove_all(root);
  return g_failures == 0 ? 0 : 1;
}
