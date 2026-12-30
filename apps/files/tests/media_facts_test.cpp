#include "media_facts.h"
#include "tests/test_main.h"

#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <string>
#include <string_view>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {
  int g_failures = 0;
  constexpr std::int64_t kSecondNs = 1'000'000'000;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "media_facts_test: {}", what);
      ++g_failures;
    }
  }

  // The wall time of an epoch second here, as "2024-05-12 10:11:12".
  std::string wall(std::int64_t seconds) {
    const auto t = static_cast<std::time_t>(seconds);
    std::tm tm{};
    ::localtime_r(&t, &tm);
    char out[32];
    std::strftime(out, sizeof out, "%F %T", &tm);
    return out;
  }

  std::string big(std::uint64_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }
  std::string box(std::string_view type, const std::string& body) { return big(body.size() + 8, 4) + std::string(type) + body; }

  // Big-endian TIFF: IFD0 with DateTime only.
  std::string tiff(std::string_view date) {
    return std::string("MM\0*", 4) + big(8, 4) + big(1, 2) + big(0x0132, 2) + big(2, 2) + big(20, 4) + big(26, 4) + big(0, 4) +
           std::string(date) + '\0';
  }
  std::string jpeg(std::string_view date) {
    const std::string exif = std::string("Exif\0\0", 6) + tiff(date);
    return "\xff\xd8\xff\xe1" + big(exif.size() + 2, 2) + exif + "\xff\xd9";
  }
  // An item list whose second item is the Exif block, as phones write it.
  std::string heif(std::string_view date) {
    const std::string exif = big(6, 4) + std::string("Exif\0\0", 6) + tiff(date);
    const auto infe = [](int id, std::string_view kind) {
      return box("infe", big(0x02000000, 4) + big(static_cast<std::uint64_t>(id), 2) + big(0, 2) + std::string(kind) + '\0');
    };
    const std::string iinf = box("iinf", big(0, 4) + big(2, 2) + infe(1, "hvc1") + infe(2, "Exif"));
    const auto meta = [&](std::uint64_t at) {
      const std::string iloc = box("iloc", big(0x01000000, 4) + big(0x4400, 2) + big(2, 2) +
                                               big(1, 2) + big(0, 2) + big(0, 2) + big(1, 2) + big(at, 4) + big(1, 4) +
                                               big(2, 2) + big(0, 2) + big(0, 2) + big(1, 2) + big(at, 4) + big(exif.size(), 4));
      return box("ftyp", "heic") + box("meta", big(0, 4) + iinf + iloc);
    };
    return meta(meta(0).size() + 8) + box("mdat", exif);
  }
  std::string movie(std::uint64_t created) {
    return box("ftyp", "isom") + box("mdat", std::string(5000, 'x')) +
           box("moov", box("mvhd", big(0, 4) + big(created, 4) + big(created, 4)));
  }

  void put(const fs::path& file, const std::string& bytes) { std::ofstream(file, std::ios::binary) << bytes; }
} // namespace

TEST_MAIN(media_facts) {
  ::setenv("TZ", "Asia/Kathmandu", 1);
  ::tzset();
  const auto named = [](std::string_view name) {
    const auto at = dateInName(name);
    return at ? wall(*at) : std::string("none");
  };
  expect(named("IMG-20240512-WA0003.jpg") == "2024-05-12 00:00:00", "a WhatsApp name: " + named("IMG-20240512-WA0003.jpg"));
  expect(named("PXL_20240512_101112345.jpg") == "2024-05-12 10:11:12", "a Pixel name: " + named("PXL_20240512_101112345.jpg"));
  expect(named("20240512_101112.mp4") == "2024-05-12 10:11:12", "a Samsung name");
  expect(named("Screenshot From 2026-01-02 13-45-10.png") == "2026-01-02 13:45:10", "a screenshot name");
  expect(named("photo_2024-05-12_10-11-12.jpg") == "2024-05-12 10:11:12", "a Telegram name");
  expect(named("DSC_20240231.jpg") == "none", "the 31st of February is no day");
  expect(named("IMG_0412.jpg") == "none", "a counter is no date");
  expect(named("1715500000000.jpg") == "none", "a long number is no date");
  expect(named("scan 20991231.jpg") == "none", "a day to come is no date");
  expect(named("invoice-19700101.png") == "none", "before digital photos");

  const fs::path dir = fs::temp_directory_path() / std::format("media-date-{}", ::getpid());
  fs::create_directories(dir / "Camera");
  fs::create_directories(dir / "WhatsApp");
  put(dir / "Camera" / "IMG_0001.jpg", jpeg("2021:03:04 05:06:07"));
  put(dir / "Camera" / "IMG_0002.HEIC", heif("2023:03:04 05:06:07"));
  put(dir / "Camera" / "IMG_0003.MOV", movie(2'082'844'800ULL + 1'650'000'000ULL));
  put(dir / "WhatsApp" / "IMG-20240512-WA0003.jpg", "\xff\xd8\xff\xd9");
  const auto taken = [&](const char* name, const char* type) { return readMediaFacts(dir / name, type, 7 * kSecondNs).taken; };
  expect(wall(taken("Camera/IMG_0001.jpg", "image/jpeg")) == "2021-03-04 05:06:07", "a JPEG's own date");
  expect(wall(taken("Camera/IMG_0002.HEIC", "image/heif")) == "2023-03-04 05:06:07", "a HEIC's own date");
  expect(taken("Camera/IMG_0003.MOV", "video/quicktime") == 1'650'000'000, "a video's own date");
  put(dir / "zero.mp4", movie(0));
  expect(readMediaFacts(dir / "zero.mp4", "video/mp4", 7 * kSecondNs).taken == 7, "a video without a clock falls back to the file's time");
  expect(readMediaFacts(dir / "gone.jpg", "image/jpeg", 7 * kSecondNs).taken == 7, "a file that is gone falls back too");

  // Cut anywhere, and with any byte changed, the files give a date or none, and no read past the end (run under ASan).
  for (const std::string& whole : {heif("2023:03:04 05:06:07"), movie(4'000'000'000ULL)}) {
    const bool video = whole.contains("moov");
    for (std::size_t i = 0; i < whole.size(); i += video ? 97 : 1) {
      put(dir / "cut", whole.substr(0, i));
      (void)readMediaFacts(dir / "cut", video ? "video/mp4" : "image/heif", 0);
      std::string bent = whole;
      bent[i] = static_cast<char>(0xff);
      put(dir / "cut", bent);
      (void)readMediaFacts(dir / "cut", video ? "video/mp4" : "image/heif", 0);
    }
  }
  fs::remove(dir / "cut");
  fs::remove(dir / "zero.mp4");

  // Sizes are upright, whatever way the file stores the picture.
  const auto size = [&](const char* name, const std::string& bytes, const char* type) {
    put(dir / name, bytes);
    const MediaFacts facts = readMediaFacts(dir / name, type, 0);
    return std::format("{}x{} {}", facts.width, facts.height, facts.seconds);
  };
  const std::string frame = "\xff\xc0" + big(17, 2) + big(8, 1) + big(3000, 2) + big(4000, 2) + std::string(10, '\1');
  const auto turned = [](int orientation) {
    const std::string tiff = std::string("MM\0*", 4) + big(8, 4) + big(1, 2) + big(0x0112, 2) + big(3, 2) + big(1, 4) +
                             big(static_cast<std::uint64_t>(orientation), 2) + big(0, 2) + big(0, 4);
    const std::string exif = std::string("Exif\0\0", 6) + tiff;
    return "\xff\xd8\xff\xe1" + big(exif.size() + 2, 2) + exif;
  };
  // The frame header after more notes than are read at first.
  const std::string notes = "\xff\xe2" + big(60'002, 2) + std::string(60'000, 'n');
  expect(size("a.jpg", "\xff\xd8" + notes + notes + notes + frame, "image/jpeg") == "4000x3000 -1", "a JPEG's size");
  expect(size("b.jpg", turned(1) + frame, "image/jpeg") == "4000x3000 -1", "a JPEG that lies as it is");
  expect(size("c.jpg", turned(6) + frame, "image/jpeg") == "3000x4000 -1", "a JPEG on its side");
  expect(size("d.png", "\x89PNG\r\n\x1a\n" + big(13, 4) + "IHDR" + big(640, 4) + big(480, 4) + std::string(20, '\0'), "image/png") == "640x480 -1", "a PNG's size");
  const auto heic = [](int turn) {
    const auto ispe = [](std::uint64_t w, std::uint64_t h) { return box("ispe", big(0, 4) + big(w, 4) + big(h, 4)); };
    return box("ftyp", "heic") + box("meta", big(0, 4) + box("iprp", box("ipco", ispe(512, 512) + ispe(4032, 3024) + box("irot", big(static_cast<std::uint64_t>(turn), 1)))));
  };
  expect(size("e.heic", heic(0), "image/heif") == "4032x3024 -1", "a HEIC's size, not its tiles'");
  expect(size("f.heic", heic(3), "image/heif") == "3024x4032 -1", "a HEIC on its side");
  const auto clip = [](bool onSide) {
    const auto track = [&](std::uint64_t w, std::uint64_t h) {
      const std::string matrix = onSide ? big(0, 4) + big(0x10000, 4) + big(0, 4) + big(0xffff0000, 4) + big(0, 4) + std::string(12, '\0') + big(0x40000000, 4)
                                        : big(0x10000, 4) + big(0, 4) + big(0, 4) + big(0, 4) + big(0x10000, 4) + std::string(12, '\0') + big(0x40000000, 4);
      return box("trak", box("tkhd", std::string(40, '\0') + matrix + big(w << 16, 4) + big(h << 16, 4)));
    };
    return box("ftyp", "isom") + box("moov", box("mvhd", big(0, 4) + big(0, 4) + big(0, 4) + big(1000, 4) + big(12'400, 4)) + track(0, 0) + track(1920, 1080));
  };
  expect(size("g.mp4", clip(false), "video/mp4") == "1920x1080 12", "a video's size and length");
  expect(size("h.mp4", clip(true), "video/mp4") == "1080x1920 12", "a video held upright");

  // Who took a video and where, as Android and as iPhones write it.
  const auto told = [&](const std::string& bytes) {
    put(dir / "tags.mp4", bytes);
    const MediaFacts facts = readMediaFacts(dir / "tags.mp4", "video/mp4", 0);
    return facts.camera + (facts.gps ? std::format(" {:.4f} {:.4f}", facts.gps->first, facts.gps->second) : "");
  };
  const std::string start = box("mvhd", big(0, 4) + big(0, 4) + big(0, 4) + big(1000, 4) + big(12'400, 4));
  const auto old = [](std::string_view type, std::string_view value) { return box(type, big(value.size(), 2) + big(0x15c7, 2) + std::string(value)); };
  const auto android = [&](std::string_view where) { return box("ftyp", "isom") + box("moov", start + box("udta", old("\xa9mod", "Pixel 9") + old("\xa9xyz", where))); };
  expect(told(android("+27.7172+085.3240/")) == "Pixel 9 27.7172 85.3240", "Android: " + told(android("+27.7172+085.3240/")));
  expect(told(android("-33.8568-070.6000/")) == "Pixel 9 -33.8568 -70.6000", "south and west");
  expect(told(android("+00.0000+000.0000/")) == "Pixel 9" && told(android("+99+1/")) == "Pixel 9" && told(android("+27.7")) == "Pixel 9", "no place");
  const auto iphone = [&](bool versioned, bool inside = false) {
    const auto name = [](std::string_view key) { return big(key.size() + 8, 4) + "mdta" + std::string(key); };
    const auto item = [](int number, std::string_view value) {
      return box(big(static_cast<std::uint64_t>(number), 4), box("data", big(1, 4) + big(0, 4) + std::string(value)));
    };
    const std::string meta = box("meta", (versioned ? big(0, 4) : std::string()) + box("hdlr", std::string(24, '\0')) +
                                             box("keys", big(0, 4) + big(4, 4) + name("com.apple.quicktime.location.ISO6709") + name("com.apple.quicktime.make") +
                                                             name("com.apple.quicktime.software") + name("com.apple.quicktime.model")) +
                                             box("ilst", item(1, "+27.7172+085.3240+1400.000/") + item(2, "Apple") + item(3, "17.4") + item(4, "iPhone 15\n")));
    return box("ftyp", "qt  ") + box("moov", start + (inside ? box("udta", meta) : meta));
  };
  expect(told(iphone(false)) == "Apple iPhone 15 27.7172 85.3240", "an iPhone: " + told(iphone(false)));
  expect(told(iphone(true)) == "Apple iPhone 15 27.7172 85.3240", "the same tags in an MP4");
  expect(told(iphone(true, true)) == "Apple iPhone 15 27.7172 85.3240", "and as ffmpeg writes them");
  for (const std::string& whole : {iphone(false), iphone(true), iphone(true, true), android("+27.7172+085.3240/")}) {
    const std::string was = told(whole);
    expect(blankMoviePlace(dir / "tags.mp4"), "the place of a film can be taken out");
    const MediaFacts facts = readMediaFacts(dir / "tags.mp4", "video/mp4", 0);
    expect(!facts.gps && was.starts_with(facts.camera) && !facts.camera.empty() && fs::file_size(dir / "tags.mp4") == whole.size(), "only the place goes");
  }
  put(dir / "tags.mp4", box("ftyp", "isom") + box("moov", start + box("trak", "gpmd")));
  expect(!blankMoviePlace(dir / "tags.mp4"), "a film with a track of places is refused");
  put(dir / "tags.mp4", "no film");
  expect(!blankMoviePlace(dir / "tags.mp4"), "no film");
  for (const std::string& whole : {iphone(false), android("+27.7172+085.3240/")}) {
    for (std::size_t i = 0; i < whole.size(); ++i) {
      (void)told(whole.substr(0, i));
      std::string bent = whole;
      bent[i] = static_cast<char>(0xff);
      (void)told(bent);
    }
  }
  fs::remove_all(dir);
  if (g_failures == 0) {
    std::println("media_facts_test: ok");
  }
  return g_failures == 0 ? 0 : 1;
}
