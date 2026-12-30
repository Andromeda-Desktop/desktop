// What an edited photo keeps of the original's data: words and numbers about it, never a picture of it.
#include "photo_meta.h"
#include "tests/test_main.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace std::string_literals;
using namespace std::string_view_literals;

namespace {
  int failures = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                                             \
      ++failures;                                                                                                      \
    }                                                                                                                  \
  } while (false)

  constexpr photo_edit::Size kNew{.width = 30, .height = 20};
  constexpr std::string_view kSecret = "\xFF\xD8\xFF-THE-WHOLE-PICTURE-\xFF\xD9"sv;
  constexpr std::string_view kShown = "THE-WHOLE-PICTURE"sv;

  std::string big(std::size_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }
  std::string little(std::size_t v, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; ++i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }

  struct Tag {
    std::size_t tag;
    std::size_t type;
    std::string bytes;
  };
  // A directory at `at`, its values after it, then `next`.
  std::string directory(std::size_t at, const std::vector<Tag>& tags, bool ii, std::size_t next = 0) {
    const auto n = [ii](std::size_t v, int bytes) { return ii ? little(v, bytes) : big(v, bytes); };
    std::string out = n(tags.size(), 2);
    std::string values;
    const std::size_t after = at + 2 + (tags.size() * 12) + 4;
    for (const Tag& t : tags) {
      const std::size_t each = t.type == 3 ? 2 : t.type == 4 ? 4 : t.type == 5 ? 8 : 1;
      out += n(t.tag, 2) + n(t.type, 2) + n(t.bytes.size() / each, 4);
      if (t.bytes.size() <= 4) {
        out += t.bytes + std::string(4 - t.bytes.size(), '\0');
      } else {
        out += n(after + values.size(), 4);
        values += t.bytes;
      }
    }
    return out + n(next, 4) + values;
  }

  // A camera's block: words, a place, its own note with a preview, a preview in a second directory, and bytes no tag points to.
  std::string camera(bool ii) {
    const auto n = [ii](std::size_t v, int bytes) { return ii ? little(v, bytes) : big(v, bytes); };
    const std::size_t exifAt = 1000;
    const std::size_t gpsAt = 2000;
    const std::size_t smallAt = 3000;
    std::string out = (ii ? "II" : "MM") + n(42, 2) + n(8, 4);
    const auto put = [&out](std::size_t at, const std::string& bytes) {
      out.resize(at, '\0');
      out += bytes;
    };
    put(8, directory(8, {{0x0100, 4, n(400, 4)}, {0x010f, 2, "Camera Maker\0"s}, {0x0112, 3, n(6, 2)}, {0x014a, 4, n(smallAt, 4)},
                         {0x02bc, 1, std::string(kSecret)}, {0x8649, 7, std::string(kSecret)}, {0x8769, 4, n(exifAt, 4)}, {0x8825, 4, n(gpsAt, 4)},
                         {0xc4a5, 7, std::string(kSecret)}}, ii, smallAt));
    put(exifAt, directory(exifAt, {{0x829a, 5, n(1, 4) + n(250, 4)}, {0x9003, 2, "2024:05:06 07:08:09\0"s}, {0x927c, 7, "Maker\0"s + std::string(kSecret)},
                                   {0x9286, 7, "ASCII\0\0\0"s + std::string(kSecret)}, {0xa002, 4, n(400, 4)}}, ii));
    put(gpsAt, directory(gpsAt, {{1, 2, "N\0"s}, {2, 5, n(27, 4) + n(1, 4) + n(42, 4) + n(1, 4) + n(0, 4) + n(1, 4)}}, ii));
    put(smallAt, directory(smallAt, {{0x0103, 3, n(6, 2)}, {0x0201, 4, n(smallAt + 200, 4)}, {0x0202, 4, n(kSecret.size(), 4)}}, ii));
    put(smallAt + 200, std::string(kSecret));
    return out;
  }

  std::string segment(char marker, std::string_view body) { return "\xFF"s + marker + big(body.size() + 2, 2) + std::string(body); }
  std::string jpeg(std::string_view segments) { return "\xFF\xD8"s + std::string(segments) + "\xFF\xDA\x00\x02 the pixels \xFF\xD9"s; }
  std::string chunk(std::string_view type, std::string_view body) { return big(body.size(), 4) + std::string(type) + std::string(body) + "crc."; }
  std::string png(std::string_view chunks) {
    return "\x89PNG\r\n\x1a\n"s + chunk("IHDR", "\0\0\0\x1e\0\0\0\x14\x08\x06\0\0\0"sv) + std::string(chunks) + chunk("IDAT", "the pixels") + chunk("IEND", "");
  }

  // Follows the block's tags as any other program would.
  std::map<std::size_t, std::string> tagsOf(std::string_view block, std::size_t at) {
    std::map<std::size_t, std::string> out;
    const bool ii = block.starts_with('I');
    const auto read = [&](std::size_t from, std::size_t bytes) {
      std::size_t v = 0;
      for (std::size_t i = 0; i < bytes && from + i < block.size(); ++i) {
        const auto b = static_cast<std::uint8_t>(block[from + i]);
        v = ii ? v | (std::size_t{b} << (8 * i)) : (v << 8) | b;
      }
      return v;
    };
    std::size_t last = 0;
    for (std::size_t i = 0; i < read(at, 2); ++i) {
      const std::size_t entry = at + 2 + (i * 12);
      const std::size_t type = read(entry + 2, 2);
      const std::size_t bytes = read(entry + 4, 4) * (type == 3 ? 2 : type == 4 ? 4 : type == 5 ? 8 : 1);
      const std::size_t tag = read(entry, 2);
      CHECK(i == 0 || tag > last);
      last = tag;
      const std::size_t from = bytes > 4 ? read(entry + 8, 4) : entry + 8;
      CHECK(from + bytes <= block.size());
      out[tag] = type == 4 || type == 3 ? std::to_string(read(from, bytes)) : std::string(block.substr(from, bytes));
    }
    CHECK(read(at + 2 + (read(at, 2) * 12), 4) == 0); // and no directory after it
    return out;
  }

  void wordsStay(const std::string& block) {
    CHECK(!block.empty() && !block.contains(kShown));
    const auto image = tagsOf(block, 8);
    CHECK(image.size() == 5 && image.at(0x0100) == "30" && image.at(0x010f) == "Camera Maker\0"s && image.at(0x0112) == "1");
    const auto exif = tagsOf(block, std::stoul(image.at(0x8769)));
    CHECK(exif.size() == 3 && exif.at(0x829a).size() == 8 && exif.at(0x9003) == "2024:05:06 07:08:09\0"s && exif.at(0xa002) == "30");
    const auto gps = tagsOf(block, std::stoul(image.at(0x8825)));
    CHECK(gps.size() == 2 && gps.at(1) == "N\0"s && gps.at(2).size() == 24);
  }

  void cameraData() {
    for (const bool ii : {true, false}) {
      const std::string block = camera(ii);
      CHECK(block.contains(kShown));
      const std::string old = jpeg(segment('\xe1', "Exif\0\0"s + block));
      wordsStay(photo_meta::exifOf(photo_meta::carriedOver(old, jpeg(""), kNew)));
      wordsStay(photo_meta::exifOf(photo_meta::jpegWithExif(jpeg(""), block, kNew))); // from a HEIC
      wordsStay(photo_meta::exifOf(photo_meta::carriedOver(png(chunk("eXIf", block)), png(""), kNew)));
      const auto webp = [](std::string_view chunks) {
        const std::string body = "WEBP" + std::string(chunks);
        return "RIFF" + little(body.size(), 4) + body;
      };
      const auto part = [](std::string_view type, std::string_view body) {
        return std::string(type) + little(body.size(), 4) + std::string(body) + std::string(body.size() & 1, '\0');
      };
      wordsStay(photo_meta::exifOf(photo_meta::carriedOver(webp(part("VP8 ", "pixels") + part("EXIF", block)), webp(part("VP8 ", "pixels")), kNew)));
      // Cut short anywhere, it is read without harm and still gives nothing away.
      for (std::size_t n = 0; n < block.size(); n += 7) {
        CHECK(!photo_meta::jpegWithExif(jpeg(""), block.substr(0, n), kNew).contains(kShown));
      }
    }
    // Turned only: the camera's block stays as it is, nothing was cropped.
    const auto turned = photo_meta::turnedJpeg(photo_meta::carriedOver(jpeg(segment('\xe1', "Exif\0\0"s + camera(true))), jpeg(""), kNew), 1, false);
    CHECK(turned && photo_meta::orientationOf(*turned).turns == 1);
  }

  void otherJpegData() {
    const std::string coded(4000, 'Q');
    const std::string xmp = "http://ns.adobe.com/xap/1.0/\0<x:xmpmeta><dc:title>Lake</dc:title><GImage:Data>"s + coded + "</GImage:Data></x:xmpmeta>";
    const auto resource = [](std::size_t id, std::string_view body) {
      return "8BIM" + big(id, 2) + "\0\0"s + big(body.size(), 4) + std::string(body) + std::string(body.size() & 1, '\0');
    };
    const std::string captions = "\x1c\x02\x78"s + big(4, 2) + "Boat" + "\x1c\x02\xca"s + big(kSecret.size(), 2) + std::string(kSecret);
    const std::string shop = "Photoshop 3.0\0"s + resource(1028, captions) + resource(1036, kSecret) + resource(1058, camera(true)) + resource(1035, "https://example.org");
    const std::string out = photo_meta::carriedOver(jpeg(segment('\xe1', xmp) + segment('\xed', shop) + segment('\xfe', "A comment") + segment('\xfe', kSecret)), jpeg(""), kNew);
    CHECK(!out.contains(kShown) && !out.contains("QQQQ"));
    CHECK(out.contains("<dc:title>Lake</dc:title>") && out.contains("Boat") && out.contains("https://example.org") && out.contains("A comment"));
    CHECK(out.ends_with(" the pixels \xFF\xD9"));
  }

  void pngText() {
    const std::string old = png(chunk("tEXt", "Title\0Lake"sv) + chunk("tEXt", "Raw profile type exif\0"s + std::string(kSecret)) +
                                chunk("zTXt", "mkBS\0\0"s + std::string(kSecret)) + chunk("iTXt", "Description\0\0\0\0\0Morning"sv) +
                                chunk("iTXt", "thumbnail\0\0\0\0\0"s + std::string(kSecret)) + chunk("iTXt", "XML:com.adobe.xmp\0\1\0\0\0"s + std::string(kSecret)) +
                                chunk("iTXt", "XML:com.adobe.xmp\0\0\0\0\0<dc:title>Lake</dc:title>"s + std::string(4000, 'Q')) + chunk("prVW", kSecret));
    const std::string out = photo_meta::carriedOver(old, png(""), kNew);
    CHECK(!out.contains(kShown) && !out.contains("QQQQ"));
    CHECK(out.contains("Title\0Lake"sv) && out.contains("Morning") && out.contains("<dc:title>Lake</dc:title>"));
    CHECK(out.contains("the pixels"));
  }

  void withoutPlace() {
    for (const bool ii : {true, false}) {
      const std::string block = camera(ii);
      const std::string out = photo_meta::exifWithoutPlace(block);
      const auto tags = tagsOf(out, 8);
      CHECK(!tags.contains(0x8825) && tags.contains(0x010f) && tags.contains(0x8769) && out.contains("2024:05:06 07:08:09") && !out.contains(kShown));
      const std::string xmp = "http://ns.adobe.com/xap/1.0/\0<exif:GPSLatitude>27,43N</exif:GPSLatitude>"s;
      const std::string clean = photo_meta::jpegWithoutPlace(jpeg(segment('\xe0', "JFIF\0"s) + segment('\xe1', "Exif\0\0"s + block) + segment('\xe1', xmp) +
                                                                  segment('\xed', "Photoshop 3.0\0Kathmandu"s) + segment('\xe2', "ICC_PROFILE\0colours"s)) +
                                                             "a short film, 27.7")
                                    .value_or("");
      CHECK(clean.ends_with(" the pixels \xFF\xD9") && clean.contains("colours") && clean.contains("2024:05:06"));
      CHECK(!clean.contains("GPS") && !clean.contains("Kathmandu") && !clean.contains("27.7") && !tagsOf(photo_meta::exifOf(clean), 8).contains(0x8825));
      CHECK(photo_meta::orientationOf(clean).turns == 1); // stored as it was, so it needs its turn
      // Cut short or bent, it is refused or holds no place.
      const std::string whole = jpeg(segment('\xe1', "Exif\0\0"s + block));
      for (std::size_t n = 0; n < whole.size(); n += 5) {
        const auto part = photo_meta::jpegWithoutPlace(std::string_view(whole).substr(0, n));
        CHECK(!part || photo_meta::exifOf(*part).empty() || !tagsOf(photo_meta::exifOf(*part), 8).contains(0x8825));
      }
    }
    CHECK(!photo_meta::jpegWithoutPlace("hello") && !photo_meta::jpegWithoutPlace(png("")));
  }
} // namespace

TEST_MAIN(photo_meta) {
  withoutPlace();
  cameraData();
  otherJpegData();
  pngText();
  if (failures == 0) {
    std::puts("photo_meta: ok");
  }
  return failures == 0 ? 0 : 1;
}
