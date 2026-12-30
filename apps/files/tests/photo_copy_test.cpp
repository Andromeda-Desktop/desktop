// Copies to send: smaller, without the place, never one that still tells it, and the photo itself stays as it is.
#include "photo_copy.h"

#include "exif_date.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace fs = std::filesystem;
using namespace std::string_literals;
using photo_copy::Want;
using photo_edit::Picture;
using photo_save::Problem;

namespace {
  int failures = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                             \
      ++failures;                                                                                                      \
    }                                                                                                                  \
  } while (false)

  std::string big(std::size_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }
  std::string segment(char marker, const std::string& body) { return "\xFF"s + marker + big(body.size() + 2, 2) + body; }
  std::string entry(int tag, int type, std::size_t count, const std::string& value) { return big(static_cast<std::size_t>(tag), 2) + big(static_cast<std::size_t>(type), 2) + big(count, 4) + value; }

  // A camera's name and 27 N 85 E.
  std::string exif() {
    const auto degrees = [](std::size_t v) { return big(v, 4) + big(1, 4) + big(0, 4) + big(1, 4) + big(0, 4) + big(1, 4); };
    std::string out = "MM\0\x2a"s + big(8, 4) + big(2, 2) + entry(0x0110, 2, 4, "Cam\0"s) + entry(0x8825, 4, 1, big(100, 4)) + big(0, 4);
    out.resize(100, '\0');
    out += big(4, 2) + entry(1, 2, 2, "N\0\0\0"s) + entry(2, 5, 3, big(200, 4)) + entry(3, 2, 2, "E\0\0\0"s) + entry(4, 5, 3, big(230, 4)) + big(0, 4);
    out.resize(200, '\0');
    out += degrees(27);
    out.resize(230, '\0');
    return out + degrees(85);
  }
  // The outer form of a JPEG, which says its size; what decodes it here reads no more.
  std::string jpeg(int w, int h, const std::string& segments, std::size_t pixels = 100) {
    return "\xFF\xD8"s + segments + "\xFF\xC0\x00\x11\x08"s + big(static_cast<std::size_t>(h), 2) + big(static_cast<std::size_t>(w), 2) +
        "\x03\x01\x11\x00\x02\x11\x01\x03\x11\x01\xFF\xDA\x00\x0C\x03\x01\x00\x02\x11\x03\x11\x00\x3F\x00"s + std::string(pixels, 'p') + "\xFF\xD9";
  }
  std::string placed() { return segment('\xe1', "Exif\0\0"s + exif()); }

  int decoded = 0;
  std::uint8_t alpha = 255;
  std::optional<Picture> decode(const fs::path&, std::string_view bytes) {
    ++decoded;
    const auto at = bytes.find("\xFF\xC0");
    const auto two = [&](std::size_t i) { return (static_cast<unsigned char>(bytes[at + i]) << 8) + static_cast<unsigned char>(bytes[at + i + 1]); };
    Picture p{.rgba = {}, .width = at == std::string_view::npos ? 3000 : two(7), .height = at == std::string_view::npos ? 2000 : two(5)};
    p.rgba.assign(static_cast<std::size_t>(p.width) * static_cast<std::size_t>(p.height) * 4, 255);
    p.rgba[3] = alpha;
    return p;
  }
  const photo_save::Codec kCodec{.decode = decode,
                                 .encode = [](const Picture& p, photo_meta::Format f, bool) { return f == photo_meta::Format::Png ? "\x89PNG\r\n\x1a\n"s : jpeg(p.width, p.height, ""); },
                                 .encodeSmall = [](const Picture& p) { return jpeg(p.width, p.height, segment('\xfe', "small")); }};

  std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  void write(const fs::path& file, const std::string& bytes) { std::ofstream(file, std::ios::binary) << bytes; }
  bool tells(const fs::path& file) { return parsePhotoExif(photo_meta::exifOf(read(file))).gps.has_value(); }
} // namespace

TEST_MAIN(photo_copy) {
  std::string base = fs::temp_directory_path() / "photo-copy-XXXXXX";
  if (::mkdtemp(base.data()) == nullptr) {
    return 1;
  }
  const fs::path home(base);
  const fs::path out = home / "out";
  fs::create_directories(out);
  const std::string large = jpeg(3000, 2000, placed());
  const std::string little = jpeg(800, 600, placed());
  write(home / "large.jpg", large);
  write(home / "little.jpg", little);
  const auto made = [&](const char* name, Want want) { return photo_copy::make(home / name, out, want, kCodec); };

  // Smaller: at most 2048 pixels, with the place only when it may stay. A small photo goes out as it is.
  auto copy = made("large.jpg", {.smaller = true, .place = true});
  CHECK(copy && *copy == out / "large.jpg" && read(*copy).contains("small") && read(*copy).contains(big(1365, 2) + big(2048, 2)) && tells(*copy));
  copy = made("large.jpg", {.smaller = true, .place = false});
  CHECK(copy && *copy == out / "large (2).jpg" && read(*copy).contains("small") && read(*copy).contains("Cam") && !tells(*copy));
  copy = made("little.jpg", {.smaller = true, .place = true});
  CHECK(copy && read(*copy) == little);
  CHECK(copy && fs::last_write_time(*copy) == fs::last_write_time(home / "little.jpg"));
  // Only the place: the pixels stay as they are stored.
  decoded = 0;
  copy = made("large.jpg", {.smaller = false, .place = false});
  CHECK(copy && read(*copy).ends_with(large.substr(large.find("\xFF\xC0"))) && read(*copy).contains("Cam") && !tells(*copy) && decoded == 0);
  CHECK(read(home / "large.jpg") == large && read(home / "little.jpg") == little);

  // A place in XMP alone.
  const std::string words = segment('\xe1', "http://ns.adobe.com/xap/1.0/\0<exif:GPSLatitude>27,43N</exif:GPSLatitude>"s);
  write(home / "words.jpg", jpeg(800, 600, words));
  copy = made("words.jpg", {.smaller = true, .place = false});
  CHECK(copy && !read(*copy).contains("GPS"));

  // A HEIC is a JPEG for whoever gets it, and one with clear parts a PNG.
  write(home / "phone.heic", "\0\0\0\x18" "ftypheic"s + std::string(200, 'x'));
  copy = made("phone.heic", {.smaller = true, .place = false});
  CHECK(copy && *copy == out / "phone.jpg");
  alpha = 9;
  copy = made("phone.heic", {.smaller = true, .place = false});
  CHECK(copy && *copy == out / "phone.png");
  alpha = 255;

  // Not a photo: copied. A film whose place cannot be found out is refused, and nothing of it is left.
  write(home / "drawing.svg", "<svg/>");
  copy = made("drawing.svg", {.smaller = true, .place = false});
  CHECK(copy && read(*copy) == "<svg/>");
  write(home / "film.mp4", "no film");
  CHECK(!made("film.mp4", {.smaller = true, .place = false}) && !fs::exists(out / "film.mp4"));
  copy = made("film.mp4", {.smaller = true, .place = true});
  CHECK(copy && read(*copy) == "no film");
  CHECK(!made("nothing.jpg", {.smaller = true, .place = false}));

  // Photos of one name from several folders at the same time: each gets a file of its own.
  std::vector<std::future<fs::path>> many;
  for (int i = 0; i < 8; ++i) {
    const fs::path folder = home / std::to_string(i);
    fs::create_directories(folder);
    write(folder / "same.jpg", jpeg(100, 100, segment('\xfe', "photo " + std::to_string(i))));
    many.push_back(std::async(std::launch::async, [&, folder] { return photo_copy::make(folder / "same.jpg", out, {.smaller = false, .place = false}, kCodec).value_or(""); }));
  }
  std::vector<std::string> seen;
  for (auto& one : many) {
    seen.push_back(read(one.get()));
  }
  std::ranges::sort(seen);
  CHECK(std::ranges::adjacent_find(seen) == seen.end() && !seen.front().empty());

  // A folder that is not there.
  CHECK(photo_copy::make(home / "little.jpg", home / "gone", {.smaller = false, .place = false}, kCodec).error_or(Problem::NoSpace) == Problem::Failed);
  fs::remove_all(home);
  if (failures == 0) {
    std::puts("photo_copy: ok");
  }
  return failures == 0 ? 0 : 1;
}
