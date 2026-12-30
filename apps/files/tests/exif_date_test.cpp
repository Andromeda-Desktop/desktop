#include "exif_date.h"
#include "tests/test_main.h"

#include <sys/resource.h>
#include <csignal>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <print>
#include <string>
#include <sys/mman.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "exif_date_test: {}", what);
      ++g_failures;
    }
  }

  void put16(std::string& s, std::uint16_t v) {
    s += static_cast<char>(v & 0xff);
    s += static_cast<char>(v >> 8);
  }
  void put32(std::string& s, std::uint32_t v) {
    put16(s, static_cast<std::uint16_t>(v & 0xffff));
    put16(s, static_cast<std::uint16_t>(v >> 16));
  }

  // Little-endian TIFF: IFD0 with an Exif IFD pointer, the Exif IFD with DateTimeOriginal.
  std::string tiff(const char* date) {
    std::string t = "II*";
    t += '\0';
    put32(t, 8);   // IFD0 at 8
    put16(t, 1);   // one entry
    put16(t, 0x8769);
    put16(t, 4);   // LONG
    put32(t, 1);
    put32(t, 26);  // Exif IFD at 26
    put32(t, 0);   // no next IFD
    put16(t, 1);   // Exif IFD: one entry
    put16(t, 0x9003);
    put16(t, 2);   // ASCII
    put32(t, 20);
    put32(t, 44);  // the string at 44
    put32(t, 0);
    t += date;
    t += '\0';
    return t;
  }

  std::string jpeg(const std::string& tiffBytes) {
    std::string body = std::string("Exif\0\0", 6) + tiffBytes;
    std::string j = "\xff\xd8\xff\xe1";
    const std::size_t len = body.size() + 2;
    j += static_cast<char>(len >> 8);
    j += static_cast<char>(len & 0xff);
    j += body;
    j += "\xff\xda";
    return j;
  }

  // Parses `bytes` placed at the very end of a page followed by an unreadable page: reading past the buffer faults.
  std::optional<std::chrono::system_clock::time_point> guarded(const std::string& bytes) {
    const auto page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    const std::size_t pages = (bytes.size() + page - 1) / page + 1;
    auto* base = static_cast<char*>(::mmap(nullptr, (pages + 1) * page, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    ::mprotect(base + pages * page, page, PROT_NONE);
    char* start = base + pages * page - bytes.size();
    std::memcpy(start, bytes.data(), bytes.size());
    auto out = parseDateTaken(std::string_view(start, bytes.size()));
    ::munmap(base, (pages + 1) * page);
    return out;
  }

  // IFD0 -> GPS IFD at 26: S 27 42' 30", E 85 19' 12".
  std::string gpsTiff() {
    std::string t = "II*";
    t += '\0';
    put32(t, 8);
    put16(t, 1);
    put16(t, 0x8825);
    put16(t, 4);
    put32(t, 1);
    put32(t, 26);
    put32(t, 0);
    put16(t, 4); // GPS IFD: 4 entries, data from 80
    const auto ref = [&](std::uint16_t tag, char c) {
      put16(t, tag);
      put16(t, 2);
      put32(t, 2);
      t += c;
      t += std::string(3, '\0');
    };
    const auto rationals = [&](std::uint16_t tag, std::uint32_t at) {
      put16(t, tag);
      put16(t, 5);
      put32(t, 3);
      put32(t, at);
    };
    ref(1, 'S');
    rationals(2, 80);
    ref(3, 'E');
    rationals(4, 104);
    put32(t, 0);
    for (const std::uint32_t v : {27U, 1U, 42U, 1U, 30U, 1U, 85U, 1U, 19U, 1U, 12U, 1U}) {
      put32(t, v);
    }
    return t;
  }

  // IFD0 with Orientation = 1 (SHORT).
  std::string orientedTiff() {
    std::string t = "II*";
    t += '\0';
    put32(t, 8);
    put16(t, 1);
    put16(t, 0x0112);
    put16(t, 3);
    put32(t, 1);
    put16(t, 1);
    put16(t, 0);
    put32(t, 0);
    return t;
  }

  std::string ymd(std::chrono::system_clock::time_point t) {
    return std::format("{:%Y-%m-%d %H:%M:%S}", std::chrono::floor<std::chrono::seconds>(t));
  }
} // namespace

TEST_MAIN(exif_date) {
  const std::string good = jpeg(tiff("2026:10:02 08:15:00"));
  const auto taken = guarded(good);
  expect(taken.has_value() && ymd(*taken) == "2026-10-02 08:15:00", "a JPEG with DateTimeOriginal reads its date");
  expect(guarded(tiff("2026:10:02 08:15:00")).has_value(), "a bare TIFF reads its date");

  // Every truncation of a good file: never a read past the end, and no date once the string is cut.
  for (std::size_t n = 0; n < good.size() - 2; ++n) {
    const auto cut = guarded(good.substr(0, n));
    expect(!cut.has_value() || n >= good.size() - 3, std::format("truncated at {} gave a date", n));
  }

  // Malformed: offsets and counts that point outside the buffer, or nonsense values.
  std::string t = tiff("2026:10:02 08:15:00");
  std::string badIfd0 = t;
  badIfd0[4] = '\xff';
  badIfd0[5] = '\xff';
  expect(!guarded(jpeg(badIfd0)).has_value(), "an IFD0 offset past the end");
  std::string badExif = t;
  badExif[18] = '\xf0'; // Exif IFD offset low byte
  badExif[19] = '\xff';
  expect(!guarded(jpeg(badExif)).has_value(), "an Exif IFD offset past the end");
  std::string hugeCount = t;
  hugeCount[26] = '\xff'; // Exif IFD entry count 0xffff
  hugeCount[27] = '\xff';
  expect(!guarded(jpeg(hugeCount)).has_value(), "an entry count past the end");
  std::string badString = t;
  badString[36] = '\xfa'; // string offset 0xfffa
  badString[37] = '\xff';
  expect(!guarded(jpeg(badString)).has_value(), "a string offset past the end");
  expect(!guarded(jpeg(tiff("2026:13:40 99:99:99"))).has_value(), "an impossible date");
  expect(!guarded(jpeg(tiff("not a date at all!!"))).has_value(), "text that is no date");
  std::string longSegment = good;
  longSegment[4] = '\x7f'; // APP1 length larger than the file
  expect(!guarded(longSegment).has_value(), "a segment length past the end");
  expect(!guarded("\xff\xd8").has_value(), "a JPEG with only its start marker");
  expect(!guarded("").has_value(), "an empty file");
  const PhotoExif gps = parsePhotoExif(jpeg(gpsTiff()));
  expect(gps.gps.has_value() && std::abs(gps.gps->first + 27.708333) < 1e-4 && std::abs(gps.gps->second - 85.32) < 1e-4,
         "GPS degrees, minutes, seconds with S as negative");
  std::string cutGps = gpsTiff();
  cutGps.resize(110); // the longitude rationals run past the end
  expect(!parsePhotoExif(jpeg(cutGps)).gps.has_value(), "GPS rationals past the end give no position");

  // Rotate writes the Orientation tag in place, a quarter turn each time, and never touches a file without one.
  const std::filesystem::path photo = std::filesystem::temp_directory_path() / std::format("exif-rotate-{}.jpg", ::getpid());
  const auto writeFile = [&](const std::string& bytes) { std::ofstream(photo, std::ios::binary) << bytes; };
  const auto orientation = [&] {
    std::ifstream in(photo, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    const auto at = jpegOrientationOffset(bytes);
    return at ? static_cast<int>(static_cast<unsigned char>(bytes[*at])) : 0;
  };
  writeFile(jpeg(orientedTiff()));
  expect(rotateJpegClockwise(photo) && orientation() == 6, "one rotate: Orientation 1 -> 6");
  expect(rotateJpegClockwise(photo) && rotateJpegClockwise(photo) && rotateJpegClockwise(photo) && orientation() == 1,
         "four rotates come back to 1");
  writeFile(good);
  expect(!rotateJpegClockwise(photo), "a JPEG without an Orientation tag is not rotated");
  // No EXIF at all (a screenshot): rotate adds an APP1 with Orientation 6 after the JFIF APP0, image bytes unchanged.
  const std::string app0("\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 20);
  const std::string scan("\xff\xda\x00\x02pixels\xff\xd9", 12);
  writeFile(app0 + scan);
  ::setxattr(photo.c_str(), "user.xdg.tags", "Work", 4, 0);
  expect(rotateJpegClockwise(photo) && orientation() == 6, "a JPEG with no EXIF gains Orientation 6");
  expect(rotateJpegClockwise(photo) && orientation() == 3, "a second rotate turns the added tag to 3 (no second APP1)");
  std::array<char, 16> tag{};
  expect(::getxattr(photo.c_str(), "user.xdg.tags", tag.data(), tag.size()) == 4, "the file keeps its Files tags");
  {
    std::ifstream in(photo, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    expect(bytes.starts_with(app0) && bytes.ends_with(scan) && bytes.size() == app0.size() + 36 + scan.size(),
           "JFIF header and image data stay as they were, one APP1 added");
  }
  // A hard-linked photo is rewritten in place; when it cannot grow (a full disk, here a file size limit) the rotate
  // fails and both names keep the original bytes.
  const std::filesystem::path link = photo.string() + ".link";
  writeFile(app0 + scan);
  std::filesystem::remove(link);
  std::filesystem::create_hard_link(photo, link);
  {
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit old{};
    ::getrlimit(RLIMIT_FSIZE, &old);
    rlimit small = old;
    small.rlim_cur = app0.size() + scan.size() + 8;
    ::setrlimit(RLIMIT_FSIZE, &small);
    const bool rotated = rotateJpegClockwise(photo);
    ::setrlimit(RLIMIT_FSIZE, &old);
    std::ifstream in(link, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    expect(!rotated && bytes == app0 + scan, "a hard-linked photo that cannot grow keeps its bytes");
  }
  expect(rotateJpegClockwise(photo) && orientation() == 6, "a hard-linked photo gains Orientation 6");
  {
    std::ifstream in(link, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), {});
    expect(std::filesystem::hard_link_count(photo) == 2 && bytes.size() == app0.size() + 36 + scan.size(),
           "the rotate reaches the other hard link");
  }
  std::filesystem::remove(link);
  std::filesystem::remove(photo);
  return g_failures == 0 ? 0 : 1;
}
