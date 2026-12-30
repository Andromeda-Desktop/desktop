// The camera's own picture and what it wrote about the photo, found in made-up raw files of each kind of build.
#include "render/core/raw_preview.h"
#include "tests/test_main.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  std::string number(std::uint64_t v, std::size_t size, bool little) {
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i) {
      out[i] = static_cast<char>((v >> (8 * (little ? i : size - 1 - i))) & 0xFF);
    }
    return out;
  }

  // A TIFF block: tags with one number or a text. Texts follow it.
  struct Tag {
    std::uint16_t name;
    std::uint16_t type; // 2 text, 3 short, 4 long, 7 bytes
    std::uint64_t value = 0;
    std::string text = {};
  };
  std::string block(const std::vector<Tag>& tags, std::uint64_t at, std::uint64_t next, bool little = true) {
    std::string out = number(tags.size(), 2, little);
    std::string tail;
    const std::uint64_t after = at + 2 + (tags.size() * 12) + 4;
    for (const Tag& t : tags) {
      out += number(t.name, 2, little) + number(t.type, 2, little);
      if (t.type == 2 || t.type == 7) {
        out += number(t.text.size(), 4, little);
        out += t.text.size() <= 4 ? t.text + std::string(4 - t.text.size(), '\0') : number(after + tail.size(), 4, little);
        tail += t.text.size() <= 4 ? "" : t.text;
      } else {
        out += number(1, 4, little) + number(t.value, t.type == 3 ? 2 : 4, little) + (t.type == 3 ? std::string(2, '\0') : "");
      }
    }
    return out + number(next, 4, little) + tail;
  }
  std::string head(bool little = true) { return (little ? "II" : "MM") + number(42, 2, little) + number(8, 4, little); }

  // The outer form of a JPEG: its size, then `mark` to know it by. `kind` 0xC3 is one without loss, as raw data is kept.
  std::string jpeg(int width, int height, char mark, int kind = 0xC0, const std::string& exif = {}) {
    std::string out("\xFF\xD8", 2);
    if (!exif.empty()) {
      out += "\xFF\xE1" + number(exif.size() + 8, 2, false) + std::string("Exif\0\0", 6) + exif;
    }
    out += std::string("\xFF") + static_cast<char>(kind) + number(17, 2, false) + '\x08' + number(static_cast<std::uint64_t>(height), 2, false) +
        number(static_cast<std::uint64_t>(width), 2, false) + '\x03' + std::string(9, '\x11');
    return out + std::string(200, mark) + "\xFF\xD9";
  }

  std::span<const std::uint8_t> bytes(const std::string& s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }
  bool has(const std::optional<raw_preview::Found>& found, int width, int height, char mark) {
    return found && found->width == width && found->height == height && found->jpeg.size() > 100 && found->jpeg[found->jpeg.size() - 50] == static_cast<std::uint8_t>(mark);
  }
  std::string box(const std::string& name, const std::string& body) { return number(body.size() + 8, 4, false) + name + body; }

  // Nikon, Sony, Canon CR2, DNG: blocks in a row and inside each other, each with a picture.
  std::string nikon(bool little) {
    const std::string small = jpeg(160, 120, 's');
    const std::string large = jpeg(4928, 3280, 'l');
    const std::string raw = jpeg(5000, 3300, 'r', 0xC3);
    const auto first = [&](std::uint64_t inner, std::uint64_t exif) {
      return std::vector<Tag>{{0x010F, 2, 0, "NIKON CORPORATION"}, {0x0110, 2, 0, "NIKON D4"}, {0x0112, 3, 8}, {0x014A, 4, inner}, {0x8769, 4, exif}};
    };
    const std::uint64_t one = 8;
    const std::uint64_t two = one + block(first(0, 0), one, 0, little).size();
    const std::vector<Tag> exif{{0x9003, 2, 0, std::string("2015:02:28 20:51:22", 20)}};
    const std::uint64_t three = two + block(exif, two, 0, little).size();
    const auto pictures = [&](std::uint64_t at) {
      const std::uint64_t after = at + block({{0x0201, 4}, {0x0202, 4}}, at, 0).size();
      return std::pair{block({{0x0201, 4, after}, {0x0202, 4, large.size()}}, at, after + large.size(), little) + large, after + large.size()};
    };
    const auto [inner, four] = pictures(three);
    const std::uint64_t strip = four + block({{0x0111, 4}, {0x0117, 4}}, four, 0).size();
    const std::string last = block({{0x0111, 4, strip}, {0x0117, 4, raw.size()}}, four, strip + raw.size(), little) + raw;
    const std::uint64_t five = strip + raw.size();
    const std::uint64_t end = five + block({{0x0201, 4}, {0x0202, 4}}, five, 0).size();
    return head(little) + block(first(three, two), one, 0, little) + block(exif, two, 0, little) + inner + last +
        block({{0x0201, 4, end}, {0x0202, 4, small.size()}}, five, 8, little) + small; // it leads back to the first: no way round
  }
} // namespace

TEST_MAIN(raw_preview) {
  check(raw_preview::isRaw("/a/Aurora.NEF") && raw_preview::isRaw("x.cr3") && raw_preview::isRaw("DNG"), "a raw file by its ending");
  check(!raw_preview::isRaw("/a.nef/Aurora.jpg") && !raw_preview::isRaw("nef.txt") && !raw_preview::isRaw(""), "and no other");

  for (const bool little : {true, false}) {
    const std::string file = nikon(little);
    const auto found = raw_preview::find(bytes(file));
    check(has(found, 4928, 3280, 'l'), "the largest picture, not the raw data");
    check(found && found->orientation == ImageOrientation::Rotate270, "the file says which way is up");
    const std::string exif = raw_preview::exif(bytes(file));
    check(exif.contains("NIKON D4") && exif.contains("2015:02:28 20:51:22"), "when and with what");
    // Any file may lie or end early.
    for (std::size_t size = 0; size < file.size(); size += 7) {
      (void)raw_preview::find(bytes(file).first(size));
      (void)raw_preview::exif(bytes(file).first(size));
    }
    for (std::size_t i = 0; i < file.size(); ++i) {
      std::string wrong = file;
      wrong[i] = static_cast<char>(0xFF);
      (void)raw_preview::find(bytes(wrong));
      (void)raw_preview::exif(bytes(wrong));
    }
  }
  // Notes that end with the camera's name.
  for (const std::string& name : {std::string("OLYMPUS\0", 8), std::string("OM SYSTEM\0", 10)}) {
    const std::string file = head() + block({{0x927C, 7, 0, name}}, 8, 0);
    (void)raw_preview::find(bytes(file));
    (void)raw_preview::exif(bytes(file));
  }
  {
    // Read from the disk in pieces, the same picture.
    std::string name = (std::filesystem::temp_directory_path() / "raw-preview-XXXXXX").string();
    const int fd = ::mkstemp(name.data());
    check(fd >= 0, "a file for the test");
    const std::string file = nikon(true);
    std::ofstream(name, std::ios::binary) << file;
    const auto taken = raw_preview::read(name);
    const auto found = raw_preview::find(bytes(file));
    check(taken && found && std::ranges::equal(taken->jpeg, found->jpeg) && taken->width == 4928 && taken->orientation == found->orientation, "from the disk");
    std::filesystem::remove(name);
    check(!raw_preview::read(name), "none in a file that is gone");
  }
  {
    // Fujifilm: a head of its own, then a JPEG that knows which way is up.
    const std::string own = head() + block({{0x0110, 2, 0, "X-T5 body"}, {0x0112, 3, 6}}, 8, 0);
    const std::string picture = jpeg(7728, 5152, 'f', 0xC0, own);
    std::string file = "FUJIFILMCCD-RAW 0201";
    file.resize(160, '\0');
    file.replace(84, 8, number(160, 4, false) + number(picture.size(), 4, false));
    file += picture + std::string(500, 'x');
    const auto found = raw_preview::find(bytes(file));
    check(has(found, 7728, 5152, 'f') && found->orientation == ImageOrientation::Normal, "Fujifilm's picture, turned by itself");
    check(raw_preview::exif(bytes(file)) == own, "and what it says of it");
  }
  {
    // Canon CR3: boxes; the large picture is a track of the film, what is known of the photo in blocks of three.
    const std::string picture = jpeg(6000, 4000, 'c');
    const std::string date("2024:05:12 10:10:10", 20);
    const std::string about = head() + block({{0x0110, 2, 0, "Canon EOS R5"}, {0x0112, 3, 6}}, 8, 0);
    const std::string taken = head() + block({{0x9003, 2, 0, date}}, 8, 0);
    const std::string place = head() + block({{0x0001, 2, 0, std::string("N\0", 2)}, {0x001D, 2, 0, std::string("2024:05:12", 11)}}, 8, 0);
    const auto film = [&](std::uint64_t at) {
      const std::string track = box("trak", box("mdia", box("minf", box("stbl", box("stsz", number(0, 4, false) + number(picture.size(), 4, false) + number(1, 4, false)) +
                                                                             box("co64", number(0, 4, false) + number(1, 4, false) + number(at, 8, false))))));
      return box("ftyp", "crx " + number(1, 4, false)) +
          box("moov", box("uuid", std::string(16, 'u') + box("CMT1", about) + box("CMT2", taken) + box("CMT4", place)) + track);
    };
    const std::string file = film(film(0).size() + 8) + box("mdat", picture);
    const auto found = raw_preview::find(bytes(file));
    check(has(found, 6000, 4000, 'c') && found->orientation == ImageOrientation::Rotate90, "Canon's picture");
    const std::string exif = raw_preview::exif(bytes(file));
    check(exif.contains("Canon EOS R5") && exif.contains("2024:05:12 10:10:10"), "the three blocks in one");
    for (std::size_t i = 0; i < file.size(); ++i) {
      std::string wrong = file;
      wrong[i] = static_cast<char>(0x7F);
      (void)raw_preview::find(bytes(wrong));
      (void)raw_preview::exif(bytes(wrong));
    }
  }
  check(!raw_preview::find(bytes(std::string(4000, 'x'))) && raw_preview::exif(bytes(std::string(4000, 'x'))).empty(), "nothing in anything else");
  if (failures == 0) {
    std::puts("raw_preview: ok");
  }
  return failures == 0 ? 0 : 1;
}
