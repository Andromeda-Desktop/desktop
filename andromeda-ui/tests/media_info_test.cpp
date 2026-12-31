#include "core/files/media_info.h"
#include "tests/test_main.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {
  using Bytes = std::vector<unsigned char>;
  int g_failures = 0;

  void be16(Bytes& b, std::uint32_t v) {
    b.push_back(static_cast<unsigned char>(v >> 8U));
    b.push_back(static_cast<unsigned char>(v));
  }
  void be32(Bytes& b, std::uint32_t v) {
    be16(b, v >> 16U);
    be16(b, v & 0xFFFFU);
  }
  void text(Bytes& b, const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }

  // A JPEG with an Exif segment carrying `orientation` (0: no Exif) and a SOF0 of width x height.
  Bytes jpeg(std::uint32_t orientation, std::uint32_t width, std::uint32_t height) {
    Bytes b{0xFF, 0xD8};
    if (orientation != 0) {
      Bytes exif;
      text(exif, std::string("Exif\0\0", 6));
      text(exif, "MM");
      be16(exif, 42);
      be32(exif, 8); // IFD0
      be16(exif, 1); // one entry
      be16(exif, 0x0112);
      be16(exif, 3);
      be32(exif, 1);
      be16(exif, orientation);
      be16(exif, 0);
      be32(exif, 0); // no next IFD
      b.push_back(0xFF);
      b.push_back(0xE1);
      be16(b, static_cast<std::uint32_t>(exif.size() + 2));
      b.insert(b.end(), exif.begin(), exif.end());
    }
    b.push_back(0xFF);
    b.push_back(0xC0);
    be16(b, 17);
    b.push_back(8);
    be16(b, height);
    be16(b, width);
    b.insert(b.end(), {3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
    return b;
  }

  void box(Bytes& out, const std::string& type, const Bytes& body) {
    be32(out, static_cast<std::uint32_t>(body.size() + 8));
    text(out, type);
    out.insert(out.end(), body.begin(), body.end());
  }

  // An MP4 whose only track is width x height, with the matrix of a quarter turn or none.
  Bytes mp4(std::uint32_t width, std::uint32_t height, bool quarterTurn) {
    Bytes tkhd;
    be32(tkhd, 0);                                       // version, flags
    for (int i = 0; i < 5; ++i) {                         // created, modified, track id, reserved, duration
      be32(tkhd, 0);
    }
    be32(tkhd, 0);                                       // reserved
    be32(tkhd, 0);
    be32(tkhd, 0);                                       // layer, alternate group
    be32(tkhd, 0);                                       // volume, reserved
    const std::array<std::uint32_t, 9> matrix = quarterTurn
        ? std::array<std::uint32_t, 9>{0, 0x10000, 0, 0xFFFF0000U, 0, 0, 0, 0, 0x40000000}
        : std::array<std::uint32_t, 9>{0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
    for (const std::uint32_t m : matrix) {
      be32(tkhd, m);
    }
    be32(tkhd, width << 16U);
    be32(tkhd, height << 16U);
    Bytes trak;
    box(trak, "tkhd", tkhd);
    Bytes moov;
    box(moov, "trak", trak);
    Bytes file;
    box(file, "ftyp", Bytes{'i', 's', 'o', 'm', 0, 0, 0, 0});
    box(file, "moov", moov);
    return file;
  }

  std::filesystem::path write(const std::filesystem::path& dir, const std::string& name, const Bytes& bytes) {
    const auto path = dir / name;
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                static_cast<std::streamsize>(bytes.size()));
    return path;
  }

  void expect(const char* what, std::optional<std::pair<std::uint32_t, std::uint32_t>> got, std::uint32_t w,
              std::uint32_t h) {
    if (!got || got->first != w || got->second != h) {
      std::fprintf(stderr, "FAIL %s: got %ux%u, want %ux%u\n", what, got ? got->first : 0, got ? got->second : 0, w, h);
      ++g_failures;
    }
  }
} // namespace

TEST_MAIN(media_info) {
  const auto dir = std::filesystem::temp_directory_path() / ("media_info_test_" + std::to_string(::getpid()));
  std::filesystem::create_directories(dir);

  expect("jpeg without exif", readImageSize(write(dir, "plain.jpg", jpeg(0, 400, 300))), 400, 300);
  expect("jpeg orientation 1", readImageSize(write(dir, "o1.jpg", jpeg(1, 400, 300))), 400, 300);
  expect("jpeg orientation 3", readImageSize(write(dir, "o3.jpg", jpeg(3, 400, 300))), 400, 300);
  for (const std::uint32_t o : {5U, 6U, 7U, 8U}) {
    const auto path = write(dir, "o" + std::to_string(o) + ".jpg", jpeg(o, 400, 300));
    expect("jpeg quarter turn", readImageSize(path), 300, 400);
    expect("jpeg quarter turn via media info", readMediaInfo(path).size, 300, 400);
  }
  expect("mp4 upright", readMediaInfo(write(dir, "up.mp4", mp4(1920, 1080, false))).size, 1920, 1080);
  expect("mp4 rotated", readMediaInfo(write(dir, "turned.mp4", mp4(1920, 1080, true))).size, 1080, 1920);

  // A WebP that ends where its height would be.
  std::string webp = std::string("RIFF\x16\0\0\0WEBPVP8X", 16);
  webp.resize(30, '\1');
  if (readImageSize(write(dir, "short.webp", Bytes(webp.begin(), webp.end())))) {
    std::fprintf(stderr, "FAIL a short webp has a size\n");
    ++g_failures;
  }
  webp += '\1';
  expect("webp", readImageSize(write(dir, "whole.webp", Bytes(webp.begin(), webp.end()))), 0x10102, 0x10102);

  std::filesystem::remove_all(dir);
  return g_failures == 0 ? 0 : 1;
}
