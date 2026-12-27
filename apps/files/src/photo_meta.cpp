#include "photo_meta.h"

#include "exif_date.h"
#include "render/core/raw_preview.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace photo_meta {

  namespace {
    using namespace std::string_literals;
    using namespace std::string_view_literals;

    constexpr std::string_view kPngHead = "\x89PNG\r\n\x1a\n"sv;
    constexpr std::string_view kExifHead = "Exif\0\0"sv;
    constexpr std::string_view kXmpHead = "http://ns.adobe.com/xap/1.0/\0"sv;
    constexpr std::string_view kIccHead = "ICC_PROFILE\0"sv;
    constexpr std::string_view kPhotoshopHead = "Photoshop 3.0\0"sv;
    constexpr std::size_t kMaxSegment = 65533; // a JPEG segment's length field counts itself
    constexpr std::uint32_t kMaxEntries = 512;

    std::uint8_t u8(std::string_view s, std::size_t at) { return static_cast<std::uint8_t>(s[at]); }
    std::uint32_t be16(std::string_view s, std::size_t at) { return (std::uint32_t{u8(s, at)} << 8) | u8(s, at + 1); }
    std::uint32_t be32(std::string_view s, std::size_t at) { return (be16(s, at) << 16) | be16(s, at + 2); }
    std::uint32_t le32(std::string_view s, std::size_t at) {
      return u8(s, at) | (std::uint32_t{u8(s, at + 1)} << 8) | (std::uint32_t{u8(s, at + 2)} << 16) | (std::uint32_t{u8(s, at + 3)} << 24);
    }
    void putBe16(std::string& s, std::size_t v) {
      s += static_cast<char>((v >> 8) & 0xff);
      s += static_cast<char>(v & 0xff);
    }
    void putBe32(std::string& s, std::size_t v) {
      putBe16(s, (v >> 16) & 0xffff);
      putBe16(s, v & 0xffff);
    }
    void putLe32(std::string& s, std::size_t v) {
      for (int i = 0; i < 4; ++i) {
        s += static_cast<char>((v >> (8 * i)) & 0xff);
      }
    }

    // A TIFF block; reads outside it are none.
    struct Tiff {
      std::string_view data;
      bool little = true;

      [[nodiscard]] std::optional<std::uint32_t> read(std::size_t at, std::size_t bytes) const {
        if (at > data.size() || bytes > data.size() - at) {
          return std::nullopt;
        }
        std::uint32_t v = 0;
        for (std::size_t i = 0; i < bytes; ++i) {
          v = (v << 8) | static_cast<std::uint8_t>(data[at + (little ? bytes - 1 - i : i)]);
        }
        return v;
      }
      struct Entry {
        std::size_t at = 0; // of the entry
        std::uint32_t type = 0;
        std::uint32_t count = 0;
      };
      [[nodiscard]] std::optional<Entry> find(std::size_t ifd, std::uint32_t tag) const {
        const auto entries = read(ifd, 2);
        if (!entries || *entries > kMaxEntries) {
          return std::nullopt;
        }
        for (std::size_t i = 0; i < *entries; ++i) {
          const std::size_t at = ifd + 2 + (i * 12);
          if (read(at, 2) == tag) {
            const auto type = read(at + 2, 2);
            const auto count = read(at + 4, 4);
            return type && count ? std::optional(Entry{.at = at, .type = *type, .count = *count}) : std::nullopt;
          }
        }
        return std::nullopt;
      }
      // One SHORT or LONG.
      [[nodiscard]] std::optional<std::uint32_t> number(std::size_t ifd, std::uint32_t tag) const {
        const auto e = find(ifd, tag);
        return e && e->count == 1 && (e->type == 3 || e->type == 4) ? read(e->at + 8, e->type == 3 ? 2 : 4) : std::nullopt;
      }
    };

    std::optional<Tiff> openTiff(std::string_view block) {
      if (block.size() < 8 || !(block.starts_with("II*\0"sv) || block.starts_with("MM\0*"sv))) {
        return std::nullopt;
      }
      return Tiff{.data = block, .little = block[0] == 'I'};
    }

    bool holdsJpeg(std::string_view value) { return value.contains("\xff\xd8\xff"sv); }

    // One directory of an EXIF block: its tags in order, each with its value's bytes.
    struct Value {
      std::uint32_t type = 0;
      std::uint32_t count = 0;
      std::string bytes;
    };
    using Directory = std::map<std::uint32_t, Value>;
    constexpr std::uint32_t kExifIfd = 0x8769;
    constexpr std::uint32_t kGpsIfd = 0x8825;
    constexpr std::uint32_t kInteropIfd = 0xa005;
    constexpr std::size_t kLongestValue = 8192; // of a tag or a text: enough for a caption, too short for most pictures

    // The tags the EXIF standard describes in words and numbers, and the ones people's captions and stars are kept in.
    // Everything else may hold a picture: the camera's own note (0x927c), previews, whole blocks of other formats.
    bool knownTag(std::uint32_t directory, std::uint32_t tag) {
      if (directory == kGpsIfd) {
        return tag <= 0x1f;
      }
      if (directory == kInteropIfd) {
        return tag == 1 || tag == 2;
      }
      if (directory == kExifIfd) {
        constexpr std::array kPhoto{0x829aU, 0x829dU, 0x8822U, 0x8824U, 0x8827U, 0x8828U, 0x9000U, 0x9003U, 0x9004U, 0x9101U, 0x9102U,
                                    0x9214U, 0x9286U, 0xa20bU, 0xa20cU, 0xa214U, 0xa215U, 0xa217U, 0xa40aU, 0xa40cU, 0xa420U, 0xa500U};
        constexpr std::array kRows{std::pair{0x8830U, 0x8835U}, std::pair{0x9010U, 0x9012U}, std::pair{0x9201U, 0x920aU}, std::pair{0x9290U, 0x9292U},
                                   std::pair{0x9400U, 0x9405U}, std::pair{0xa000U, 0xa003U}, std::pair{0xa20eU, 0xa210U}, std::pair{0xa300U, 0xa302U},
                                   std::pair{0xa401U, 0xa408U}, std::pair{0xa430U, 0xa43cU}, std::pair{0xa460U, 0xa462U}};
        return std::ranges::contains(kPhoto, tag) || std::ranges::any_of(kRows, [&](const auto& row) { return tag >= row.first && tag <= row.second; });
      }
      constexpr std::array kImage{0x0100U, 0x0101U, 0x010eU, 0x010fU, 0x0110U, 0x011aU, 0x011bU, 0x0128U, 0x0131U, 0x0132U, 0x013bU, 0x013cU,
                                  0x013eU, 0x013fU, 0x0211U, 0x0213U, 0x0214U, 0x4746U, 0x4749U, 0x8298U, 0x9c9bU, 0x9c9cU, 0x9c9dU, 0x9c9eU, 0x9c9fU};
      return std::ranges::contains(kImage, tag);
    }

    Directory directoryOf(const Tiff& tiff, std::uint32_t directory, std::size_t at) {
      constexpr std::array<std::size_t, 14> kBytes{0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 0};
      Directory out;
      const auto entries = tiff.read(at, 2);
      if (!entries || *entries > kMaxEntries) {
        return out;
      }
      for (std::size_t i = 0; i < *entries; ++i) {
        const std::size_t entry = at + 2 + (i * 12);
        const auto tag = tiff.read(entry, 2);
        const auto type = tiff.read(entry + 2, 2);
        const auto count = tiff.read(entry + 4, 4);
        const auto value = tiff.read(entry + 8, 4);
        if (!tag || !type || !count || !value || !knownTag(directory, *tag)) {
          continue;
        }
        const std::size_t each = *type < kBytes.size() ? kBytes[*type] : *type == 129 ? 1 : 0; // 129: text in UTF-8
        const std::size_t bytes = each * *count;
        const std::size_t from = bytes <= 4 ? entry + 8 : *value;
        if (bytes == 0 || bytes > kLongestValue || from > tiff.data.size() || bytes > tiff.data.size() - from) {
          continue;
        }
        const std::string_view data = tiff.data.substr(from, bytes);
        if (!holdsJpeg(data)) {
          out.try_emplace(*tag, Value{.type = *type, .count = *count, .bytes = std::string(data)});
        }
      }
      return out;
    }

    // The block written anew with what is known to be about the photo and not a picture of it: see carriedOver. Bytes that no
    // kept tag points to are gone with the old block.
    // `size` none: the pixels are the same ones, so their size and turn stay.
    void cleanExif(std::string& block, std::optional<photo_edit::Size> size, bool withPlace = true) {
      const auto tiff = openTiff(block);
      const auto ifd0 = tiff ? tiff->read(4, 4) : std::nullopt;
      if (!ifd0) {
        block.clear();
        return;
      }
      const auto number = [&](std::size_t bytes, std::uint32_t v) {
        std::string out;
        for (std::size_t i = 0; i < bytes; ++i) {
          out += static_cast<char>((v >> (8 * (tiff->little ? i : bytes - 1 - i))) & 0xff);
        }
        return out;
      };
      const auto set = [&](Directory& in, std::uint32_t tag, int v) {
        if (const auto it = in.find(tag); it != in.end()) {
          it->second = {.type = 4, .count = 1, .bytes = number(4, static_cast<std::uint32_t>(v))};
        }
      };
      Directory image = directoryOf(*tiff, 0, *ifd0);
      if (size) {
        set(image, 0x0100, size->width);
        set(image, 0x0101, size->height);
        image[0x0112] = {.type = 3, .count = 1, .bytes = number(2, 1)}; // Orientation
      } else if (const auto turn = tiff->number(*ifd0, 0x0112)) {
        image[0x0112] = {.type = 3, .count = 1, .bytes = number(2, *turn)};
      }
      Directory exif;
      Directory interop;
      if (const auto at = tiff->number(*ifd0, kExifIfd)) {
        exif = directoryOf(*tiff, kExifIfd, *at);
        if (size) {
          set(exif, 0xa002, size->width);
          set(exif, 0xa003, size->height);
        }
        if (const auto inner = tiff->number(*at, kInteropIfd)) {
          interop = directoryOf(*tiff, kInteropIfd, *inner);
        }
      }
      Directory gps;
      if (const auto at = withPlace ? tiff->number(*ifd0, kGpsIfd) : std::nullopt) {
        gps = directoryOf(*tiff, kGpsIfd, *at);
      }
      // Each directory's size is known before the first is written, so the ones it points to can follow it.
      const auto sizeOf = [](const Directory& d) {
        std::size_t out = 2 + (d.size() * 12) + 4;
        for (const auto& [tag, value] : d) {
          out += value.bytes.size() > 4 ? value.bytes.size() + (value.bytes.size() & 1) : 0;
        }
        return out;
      };
      const auto pointer = [&](Directory& in, std::uint32_t tag, const Directory& to) {
        if (!to.empty()) {
          in[tag] = {.type = 4, .count = 1, .bytes = number(4, 0)};
        }
      };
      pointer(exif, kInteropIfd, interop);
      pointer(image, kExifIfd, exif);
      pointer(image, kGpsIfd, gps);
      std::size_t at = 8 + sizeOf(image);
      const auto place = [&](Directory& in, std::uint32_t tag, const Directory& to) {
        if (!to.empty()) {
          in[tag].bytes = number(4, static_cast<std::uint32_t>(at));
          at += sizeOf(to);
        }
      };
      place(image, kExifIfd, exif);
      place(exif, kInteropIfd, interop);
      place(image, kGpsIfd, gps);
      std::string out = (tiff->little ? "II" : "MM") + number(2, 42) + number(4, 8);
      for (const Directory* d : {&image, &exif, &interop, &gps}) {
        if (d->empty()) {
          continue;
        }
        std::size_t values = out.size() + 2 + (d->size() * 12) + 4;
        std::string tail;
        out += number(2, static_cast<std::uint32_t>(d->size()));
        for (const auto& [tag, value] : *d) {
          out += number(2, tag) + number(2, value.type) + number(4, value.count);
          if (value.bytes.size() <= 4) {
            out += value.bytes + std::string(4 - value.bytes.size(), '\0');
            continue;
          }
          out += number(4, static_cast<std::uint32_t>(values + tail.size()));
          tail += value.bytes;
          if ((tail.size() & 1) != 0) {
            tail += '\0';
          }
        }
        out += number(4, 0); // no directory after it: that is where the small preview hangs
        out += tail;
      }
      block = std::move(out);
    }

    void replaceAll(std::string& text, std::string_view from, std::string_view to) {
      for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
      }
    }

    // XMP says some things twice: the turn, that a video follows the photo (an edit drops it), and a preview.
    void cleanXmp(std::string& xmp) {
      if (constexpr std::size_t kLongest = 1U << 20U; xmp.size() > kLongest) {
        xmp.clear();
        return;
      }
      for (const std::string_view key : {"MotionPhoto"sv, "MicroVideo"sv}) {
        replaceAll(xmp, std::string(key) + "=\"1\"", std::string(key) + "=\"0\"");
        replaceAll(xmp, std::string(key) + ">1<", std::string(key) + ">0<");
      }
      for (const char turn : "2345678"sv) {
        replaceAll(xmp, std::string("tiff:Orientation=\"") + turn + '"', "tiff:Orientation=\"1\"");
        replaceAll(xmp, std::string("<tiff:Orientation>") + turn + '<', "<tiff:Orientation>1<");
      }
      constexpr std::string_view kOpen = "<xmpGImg:image>";
      constexpr std::string_view kClose = "</xmpGImg:image>";
      for (std::size_t at = xmp.find(kOpen); at != std::string::npos; at = xmp.find(kOpen, at + kOpen.size())) {
        const std::size_t end = xmp.find(kClose, at);
        if (end == std::string::npos) {
          break;
        }
        xmp.erase(at + kOpen.size(), end - at - kOpen.size());
      }
      constexpr std::string_view kAttribute = "xmpGImg:image=\"";
      for (std::size_t at = xmp.find(kAttribute); at != std::string::npos; at = xmp.find(kAttribute, at + kAttribute.size())) {
        const std::size_t end = xmp.find('"', at + kAttribute.size());
        if (end == std::string::npos) {
          break;
        }
        xmp.erase(at + kAttribute.size(), end - at - kAttribute.size());
      }
      // Any other picture is a long run of Base64: no words, spaces or tags in it.
      const auto coded = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("+/=-_\r\n&#;").contains(c);
      };
      constexpr std::ptrdiff_t kLongestWord = 512;
      std::string out;
      for (auto from = xmp.cbegin(); from != xmp.cend();) {
        const auto word = std::find_if(from, xmp.cend(), coded);
        const auto to = std::find_if_not(word, xmp.cend(), coded);
        out.append(from, to - word > kLongestWord ? word : to);
        from = to;
      }
      xmp = std::move(out);
    }

    // The captions (IIM records 1 and 2) without the preview they can hold; what follows a set that cannot be read goes.
    std::string cleanCaptions(std::string_view iptc) {
      std::string out;
      for (std::size_t at = 0; at + 5 <= iptc.size() && u8(iptc, at) == 0x1c;) {
        const std::uint8_t record = u8(iptc, at + 1);
        const std::uint8_t set = u8(iptc, at + 2);
        const std::size_t length = be16(iptc, at + 3);
        if (length > 0x7fff || length > iptc.size() - at - 5) {
          break;
        }
        const std::string_view whole = iptc.substr(at, 5 + length);
        if (record == 1 || (record == 2 && set < 200 && set != 125 && !holdsJpeg(whole))) { // 125: the caption as a picture
          out += whole;
        }
        at += whole.size();
      }
      return out;
    }

    // Photoshop's block holds the captions among much else, previews and a second copy of the EXIF data too.
    std::string cleanPhotoshop(std::string_view block) {
      std::string out(block.substr(0, kPhotoshopHead.size()));
      std::size_t at = kPhotoshopHead.size();
      while (at + 12 <= block.size() && block.substr(at, 4) == "8BIM") {
        const std::uint32_t id = be16(block, at + 4);
        const std::size_t name = (std::size_t{u8(block, at + 6)} + 2) & ~std::size_t{1}; // its length byte, padded to even
        const std::size_t length = at + 6 + name;
        if (length + 4 > block.size()) {
          break;
        }
        const std::size_t end = length + 4 + ((std::size_t{be32(block, length)} + 1) & ~std::size_t{1});
        if (end > block.size()) {
          break;
        }
        constexpr std::uint32_t kCaptions = 1028;
        if (id == kCaptions) {
          const std::string captions = cleanCaptions(block.substr(length + 4, be32(block, length)));
          if (!captions.empty()) {
            out += block.substr(at, length - at);
            putBe32(out, captions.size());
            out += captions;
            out.append(captions.size() & 1, '\0');
          }
        } else if (id == 1005 || id == 1034 || id == 1035) { // resolution, copyright and its address
          out += block.substr(at, end - at);
        }
        at = end;
      }
      return out.size() > kPhotoshopHead.size() ? out : std::string();
    }

    struct Segment {
      std::uint8_t marker = 0;
      std::size_t at = 0;    // of its 0xff
      std::string_view body; // after the length
    };
    // The segments before the image data; `rest` is where they end.
    std::vector<Segment> segmentsOf(std::string_view jpeg, std::size_t& rest) {
      std::vector<Segment> out;
      std::size_t at = 2;
      while (at + 4 <= jpeg.size() && u8(jpeg, at) == 0xff) {
        const std::uint8_t marker = u8(jpeg, at + 1);
        if (marker == 0xff) { // padding
          ++at;
          continue;
        }
        const std::size_t length = be16(jpeg, at + 2);
        if (marker == 0xda || marker == 0xd9 || length < 2 || at + 2 + length > jpeg.size()) {
          break;
        }
        out.push_back({.marker = marker, .at = at, .body = jpeg.substr(at + 4, length - 2)});
        at += 2 + length;
      }
      rest = at;
      return out;
    }

    void putSegment(std::string& out, std::uint8_t marker, std::string_view body) {
      if (body.empty() || body.size() > kMaxSegment) {
        return;
      }
      out += '\xff';
      out += static_cast<char>(marker);
      putBe16(out, body.size() + 2);
      out += body;
    }

    // The JPEG with these segments right after its start (a JFIF header stays first).
    std::string withSegments(std::string_view jpeg, std::string_view segments) {
      std::size_t rest = 0;
      const auto own = segmentsOf(jpeg, rest);
      std::size_t cut = 2;
      if (!own.empty() && own.front().marker == 0xe0) {
        cut = own.front().at + 4 + own.front().body.size();
      }
      std::string out(jpeg.substr(0, cut));
      out += segments;
      out += jpeg.substr(cut);
      return out;
    }

    bool rgbProfile(std::string_view icc) { return icc.size() >= 20 && icc.substr(16, 4) == "RGB "; }

    std::string jpegCarried(std::string_view original, std::string_view encoded, photo_edit::Size size) {
      std::size_t rest = 0;
      const auto segments = segmentsOf(original, rest);
      // The pixels are RGB now, whatever the file held: a grey or CMYK profile would read them wrong.
      const auto first = std::ranges::find_if(segments, [](const Segment& s) {
        return s.marker == 0xe2 && s.body.starts_with(kIccHead) && s.body.size() > kIccHead.size() + 2 && u8(s.body, kIccHead.size()) == 1;
      });
      const bool profile = first != segments.end() && rgbProfile(first->body.substr(kIccHead.size() + 2));
      std::string kept;
      for (const Segment& s : segments) {
        if (s.marker == 0xe1 && s.body.starts_with(kExifHead)) {
          std::string block(s.body.substr(kExifHead.size()));
          cleanExif(block, size);
          if (!block.empty()) {
            putSegment(kept, s.marker, std::string(kExifHead) + block);
          }
        } else if (s.marker == 0xe1 && s.body.starts_with(kXmpHead)) {
          std::string xmp(s.body.substr(kXmpHead.size()));
          cleanXmp(xmp);
          if (!xmp.empty()) {
            putSegment(kept, s.marker, std::string(kXmpHead) + xmp);
          }
        } else if (s.marker == 0xe2 && s.body.starts_with(kIccHead) && profile) {
          putSegment(kept, s.marker, s.body);
        } else if (s.marker == 0xed && s.body.starts_with(kPhotoshopHead)) {
          putSegment(kept, s.marker, cleanPhotoshop(s.body));
        } else if (s.marker == 0xfe && s.body.size() <= kLongestValue && !holdsJpeg(s.body)) {
          putSegment(kept, s.marker, s.body); // a comment
        }
        // The rest describes the old pixels: extra pictures (MPF), extended XMP, content signatures, Adobe's colour
        // transform.
      }
      return withSegments(encoded, kept);
    }

    std::uint32_t crc32(std::string_view bytes) {
      static constexpr auto kTable = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
          std::uint32_t c = i;
          for (int k = 0; k < 8; ++k) {
            c = (c & 1) != 0 ? 0xedb88320U ^ (c >> 1) : c >> 1;
          }
          t[i] = c;
        }
        return t;
      }();
      std::uint32_t c = 0xffffffffU;
      for (const char b : bytes) {
        c = kTable[(c ^ static_cast<std::uint8_t>(b)) & 0xff] ^ (c >> 8);
      }
      return ~c;
    }

    struct Chunk {
      std::string_view type;
      std::string_view body;
    };
    std::vector<Chunk> pngChunks(std::string_view png) {
      std::vector<Chunk> out;
      for (std::size_t at = kPngHead.size(); at + 12 <= png.size();) {
        const std::size_t length = be32(png, at);
        if (length > png.size() - at - 12) {
          break;
        }
        out.push_back({.type = png.substr(at + 4, 4), .body = png.substr(at + 8, length)});
        at += 12 + length;
      }
      return out;
    }

    // A PNG's text: the names the standard gives, and ones that say a date. Others hold whatever a program likes, and some
    // hold the picture: "Raw profile type exif", a painting program's own file.
    bool keptText(const auto& chunk) {
      const std::string_view name = chunk.body.substr(0, chunk.body.find('\0'));
      constexpr std::array kNames{"Title"sv, "Author"sv, "Description"sv, "Copyright"sv, "Creation Time"sv, "Software"sv,
                                  "Disclaimer"sv, "Warning"sv, "Source"sv, "Comment"sv, "date:create"sv, "date:modify"sv, "date:timestamp"sv};
      return std::ranges::contains(kNames, name) && chunk.body.size() <= kLongestValue;
    }

    std::string pngCarried(std::string_view original, std::string_view encoded, photo_edit::Size size) {
      const auto chunks = pngChunks(original);
      if (chunks.empty() || chunks.front().type != "IHDR" || chunks.front().body.size() != 13 || encoded.size() < 33) {
        return std::string(encoded);
      }
      const std::uint8_t colour = u8(chunks.front().body, 9);
      const bool grey = colour == 0 || colour == 4;
      std::string kept;
      const auto put = [&kept](std::string_view type, std::string_view body) {
        putBe32(kept, body.size());
        const std::size_t at = kept.size();
        kept += type;
        kept += body;
        putBe32(kept, crc32(std::string_view(kept).substr(at)));
      };
      constexpr std::array kSame{"sRGB"sv, "gAMA"sv, "cHRM"sv, "cICP"sv, "pHYs"sv, "tIME"sv};
      for (const Chunk& c : chunks) {
        if (std::ranges::contains(kSame, c.type) || (c.type == "iCCP" && !grey)) {
          put(c.type, c.body);
        } else if (c.type == "eXIf") {
          std::string block(c.body);
          cleanExif(block, size);
          if (!block.empty()) {
            put(c.type, block);
          }
        } else if (c.type == "iTXt") {
          // XMP: its name, "not compressed", no language and no translated name, then the text.
          constexpr std::string_view kXmpText = "XML:com.adobe.xmp\0\0\0\0\0"sv;
          if (c.body.starts_with(kXmpText)) {
            std::string xmp(c.body.substr(kXmpText.size()));
            cleanXmp(xmp);
            if (!xmp.empty()) {
              put(c.type, std::string(kXmpText) + xmp);
            }
          } else if (keptText(c)) {
            put(c.type, c.body);
          }
        } else if ((c.type == "tEXt" || c.type == "zTXt") && keptText(c)) {
          put(c.type, c.body);
        }
      }
      constexpr std::size_t kHeadEnd = 8 + 25; // the signature and IHDR
      std::string out(encoded.substr(0, kHeadEnd));
      out += kept;
      out += encoded.substr(kHeadEnd);
      return out;
    }

    std::vector<Chunk> webpChunks(std::string_view webp) {
      std::vector<Chunk> out;
      for (std::size_t at = 12; at + 8 <= webp.size();) {
        const std::size_t length = le32(webp, at + 4);
        if (length > webp.size() - at - 8) {
          break;
        }
        out.push_back({.type = webp.substr(at, 4), .body = webp.substr(at + 8, length)});
        at += 8 + length + (length & 1);
      }
      return out;
    }

    std::string_view webpChunk(const std::vector<Chunk>& chunks, std::string_view type) {
      const auto it = std::ranges::find(chunks, type, &Chunk::type);
      return it == chunks.end() ? std::string_view() : it->body;
    }

    std::string webpCarried(std::string_view original, std::string_view encoded, photo_edit::Size size) {
      const auto from = webpChunks(original);
      const auto own = webpChunks(encoded);
      std::string exif(webpChunk(from, "EXIF"));
      if (exif.starts_with(kExifHead)) { // some writers keep the JPEG prefix
        exif.erase(0, kExifHead.size());
      }
      cleanExif(exif, size);
      std::string xmp(webpChunk(from, "XMP "));
      cleanXmp(xmp);
      std::string_view icc = webpChunk(from, "ICCP");
      if (!rgbProfile(icc)) {
        icc = {};
      }
      if (exif.empty() && xmp.empty() && icc.empty()) {
        return std::string(encoded);
      }
      const std::string_view old = webpChunk(own, "VP8X");
      const std::string_view lossless = webpChunk(own, "VP8L");
      const bool alpha = (!old.empty() && (u8(old, 0) & 0x10) != 0) || (lossless.size() >= 5 && (le32(lossless, 1) >> 28 & 1) != 0);
      std::string body = "WEBP";
      const auto put = [&body](std::string_view type, std::string_view data) {
        body += type;
        putLe32(body, data.size());
        body += data;
        if ((data.size() & 1) != 0) {
          body += '\0';
        }
      };
      std::string head;
      putLe32(head, (icc.empty() ? 0U : 0x20U) | (alpha ? 0x10U : 0U) | (exif.empty() ? 0U : 0x08U) | (xmp.empty() ? 0U : 0x04U));
      for (const int side : {size.width, size.height}) {
        std::string v;
        putLe32(v, static_cast<std::size_t>(side - 1));
        head += v.substr(0, 3);
      }
      put("VP8X", head);
      if (!icc.empty()) {
        put("ICCP", icc);
      }
      for (const Chunk& c : own) {
        if (c.type == "ALPH" || c.type == "VP8 " || c.type == "VP8L") {
          put(c.type, c.body);
        }
      }
      if (!exif.empty()) {
        put("EXIF", exif);
      }
      if (!xmp.empty()) {
        put("XMP ", xmp);
      }
      std::string out = "RIFF";
      putLe32(out, body.size());
      return out + body;
    }

    struct Box {
      std::string_view type;
      std::string_view body;
    };
    std::vector<Box> boxesOf(std::string_view data) {
      std::vector<Box> out;
      for (std::size_t at = 0; at + 8 <= data.size();) {
        std::uint64_t length = be32(data, at);
        std::size_t head = 8;
        if (length == 1 && at + 16 <= data.size()) {
          length = (std::uint64_t{be32(data, at + 8)} << 32) | be32(data, at + 12);
          head = 16;
        } else if (length == 0) {
          length = data.size() - at;
        }
        if (length < head || length > data.size() - at) {
          break;
        }
        out.push_back({.type = data.substr(at + 4, 4), .body = data.substr(at + head, static_cast<std::size_t>(length) - head)});
        at += static_cast<std::size_t>(length);
      }
      return out;
    }
    std::string_view boxBody(const std::vector<Box>& boxes, std::string_view type) {
      const auto it = std::ranges::find(boxes, type, &Box::type);
      return it == boxes.end() ? std::string_view() : it->body;
    }

    // An Exif item or box starts with how far its TIFF header is.
    std::string afterOffset(std::string_view item) {
      if (item.size() < 4) {
        return {};
      }
      const std::size_t skip = be32(item, 0);
      return skip <= item.size() - 4 ? std::string(item.substr(4 + skip)) : std::string();
    }

    // Reads the numbers of a box one after another; a read past the end gives 0 and `ok` false.
    struct Reader {
      std::string_view data;
      std::size_t at = 0;
      bool ok = true;
      std::uint64_t next(std::size_t bytes) {
        if (!ok || bytes > data.size() - at) {
          ok = false;
          return 0;
        }
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < bytes; ++i) {
          v = (v << 8) | u8(data, at++);
        }
        return v;
      }
    };

    // HEIF and AVIF: the item of type Exif (iinf) and where its bytes lie (iloc), ISO/IEC 14496-12 8.11.
    std::string heifExif(std::string_view file) {
      const std::string_view meta = boxBody(boxesOf(file), "meta");
      if (meta.size() < 4) {
        return {};
      }
      const auto boxes = boxesOf(meta.substr(4));
      std::optional<std::uint64_t> wanted;
      Reader info{.data = boxBody(boxes, "iinf")};
      const std::uint64_t infoVersion = info.next(4) >> 24;
      (void)info.next(infoVersion == 0 ? 2 : 4);
      if (!info.ok) {
        return {};
      }
      for (const Box& entry : boxesOf(info.data.substr(info.at))) {
        Reader e{.data = entry.body};
        const std::uint64_t version = e.next(4) >> 24;
        const std::uint64_t id = e.next(version == 3 ? 4 : 2);
        (void)e.next(2);
        const std::uint64_t type = e.next(4);
        if (entry.type == "infe" && version >= 2 && e.ok && type == 0x45786966) { // "Exif"
          wanted = id;
          break;
        }
      }
      Reader loc{.data = boxBody(boxes, "iloc")};
      const std::uint64_t version = loc.next(4) >> 24;
      const std::uint64_t sizes = loc.next(2);
      const std::size_t offsetSize = (sizes >> 12) & 15;
      const std::size_t lengthSize = (sizes >> 8) & 15;
      const std::size_t baseSize = (sizes >> 4) & 15;
      const std::size_t indexSize = version == 0 ? 0 : sizes & 15;
      const std::uint64_t items = loc.next(version < 2 ? 2 : 4);
      if (!wanted || !loc.ok || std::max({offsetSize, lengthSize, baseSize, indexSize}) > 8) {
        return {};
      }
      const std::string_view inside = boxBody(boxes, "idat");
      for (std::uint64_t i = 0; i < items && loc.ok; ++i) {
        const std::uint64_t id = loc.next(version < 2 ? 2 : 4);
        const std::uint64_t method = version == 0 ? 0 : loc.next(2) & 15;
        (void)loc.next(2);
        const std::uint64_t base = loc.next(baseSize);
        const std::uint64_t extents = loc.next(2);
        std::string item;
        for (std::uint64_t k = 0; k < extents && loc.ok; ++k) {
          (void)loc.next(indexSize);
          const std::uint64_t offset = base + loc.next(offsetSize);
          const std::uint64_t length = loc.next(lengthSize);
          const std::string_view source = method == 1 ? inside : file;
          if (id == *wanted && method <= 1 && offset <= source.size() && length <= source.size() - offset && item.size() + length <= kMaxSegment * 4) {
            item += source.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
          }
        }
        if (id == *wanted) {
          return afterOffset(item);
        }
      }
      return {};
    }

    // Orientation 1 to 8 as quarter turns clockwise, then a mirror (EXIF 2.32, 4.6.4).
    constexpr std::array<Turn, 9> kTurns{Turn{}, Turn{0, false}, Turn{0, true}, Turn{2, false}, Turn{2, true},
                                         Turn{1, true}, Turn{1, false}, Turn{3, true}, Turn{3, false}};

    std::uint8_t orientationFor(Turn t) {
      for (std::uint8_t i = 1; i < kTurns.size(); ++i) {
        if (kTurns[i].turns == t.turns && kTurns[i].mirror == t.mirror) {
          return i;
        }
      }
      return 1;
    }

    // An EXIF block that says only which way is up.
    std::string orientationBlock(std::uint8_t orientation) {
      std::string t = "II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0"s;
      t += static_cast<char>(orientation);
      t += "\0\0\0\0\0\0\0"s;
      return t;
    }

    bool littleExif(std::string_view jpeg) { return exifOf(jpeg).starts_with('I'); }
  } // namespace

  Format formatOf(std::string_view file) {
    if (file.starts_with("\xff\xd8\xff"sv)) {
      return Format::Jpeg;
    }
    if (file.starts_with(kPngHead)) {
      return Format::Png;
    }
    if (file.size() >= 12 && file.starts_with("RIFF") && file.substr(8, 4) == "WEBP") {
      return Format::Webp;
    }
    return Format::Other;
  }

  bool animated(std::string_view file) {
    switch (formatOf(file)) {
    case Format::Png:
      return std::ranges::contains(pngChunks(file), "acTL"sv, &Chunk::type);
    case Format::Webp:
      return std::ranges::contains(webpChunks(file), "ANIM"sv, &Chunk::type);
    default:
      return file.starts_with("GIF8");
    }
  }

  bool losslessWebp(std::string_view file) {
    return formatOf(file) == Format::Webp && std::ranges::contains(webpChunks(file), "VP8L"sv, &Chunk::type);
  }

  std::string carriedOver(std::string_view original, std::string_view encoded, photo_edit::Size size) {
    const Format format = formatOf(original);
    if (format != formatOf(encoded)) {
      return std::string(encoded);
    }
    switch (format) {
    case Format::Jpeg:
      return jpegCarried(original, encoded, size);
    case Format::Png:
      return pngCarried(original, encoded, size);
    case Format::Webp:
      return webpCarried(original, encoded, size);
    case Format::Other:
      break;
    }
    return std::string(encoded);
  }

  std::string exifOf(std::string_view file) {
    switch (formatOf(file)) {
    case Format::Jpeg: {
      std::size_t rest = 0;
      for (const Segment& s : segmentsOf(file, rest)) {
        if (s.marker == 0xe1 && s.body.starts_with(kExifHead)) {
          return std::string(s.body.substr(kExifHead.size()));
        }
      }
      return {};
    }
    case Format::Png: {
      const auto chunks = pngChunks(file);
      const auto it = std::ranges::find(chunks, "eXIf"sv, &Chunk::type);
      return it == chunks.end() ? std::string() : std::string(it->body);
    }
    case Format::Webp: {
      std::string exif(webpChunk(webpChunks(file), "EXIF"));
      return exif.starts_with(kExifHead) ? exif.substr(kExifHead.size()) : exif;
    }
    case Format::Other:
      break;
    }
    if (file.size() >= 12 && file.substr(4, 4) == "JXL ") {
      return afterOffset(boxBody(boxesOf(file), "Exif"));
    }
    if (file.size() >= 12 && file.substr(4, 4) == "ftyp") {
      if (std::string exif = heifExif(file); !exif.empty()) {
        return exif;
      }
    }
    return raw_preview::exif({reinterpret_cast<const std::uint8_t*>(file.data()), file.size()});
  }

  std::string jpegWithExif(std::string_view jpeg, std::string exif, photo_edit::Size size) {
    cleanExif(exif, size);
    if (exif.empty() || exif.size() + kExifHead.size() > kMaxSegment) {
      return std::string(jpeg);
    }
    std::string segment;
    putSegment(segment, 0xe1, std::string(kExifHead) + exif);
    return withSegments(jpeg, segment);
  }

  Turn orientationOf(std::string_view jpeg) {
    const auto at = jpegOrientationOffset(jpeg);
    if (!at) {
      return {};
    }
    const std::uint8_t value = u8(jpeg, littleExif(jpeg) ? *at : *at + 1);
    return kTurns[value < kTurns.size() ? value : 1];
  }

  std::string exifWithoutPlace(std::string exif) {
    cleanExif(exif, std::nullopt, false);
    return exif;
  }

  std::optional<std::string> jpegWithoutPlace(std::string_view jpeg) {
    std::size_t rest = 0;
    const auto segments = formatOf(jpeg) == Format::Jpeg ? segmentsOf(jpeg, rest) : std::vector<Segment>{};
    if (segments.empty()) {
      return std::nullopt;
    }
    // Where the picture ends. In its data 0xff stands before a zero or a restart mark, anything else begins the next part.
    std::size_t at = rest;
    while (at + 2 <= jpeg.size() && !(u8(jpeg, at) == 0xff && u8(jpeg, at + 1) == 0xd9)) {
      if (u8(jpeg, at) != 0xff || u8(jpeg, at + 1) == 0xff || u8(jpeg, at + 1) == 0 || (u8(jpeg, at + 1) >= 0xd0 && u8(jpeg, at + 1) <= 0xd7)) {
        ++at;
      } else if (at + 4 > jpeg.size()) {
        return std::nullopt;
      } else {
        at += 2 + std::max<std::size_t>(2, be16(jpeg, at + 2));
      }
    }
    if (at + 2 > jpeg.size()) {
      return std::nullopt;
    }
    std::string out(jpeg.substr(0, 2));
    for (const Segment& s : segments) {
      if (s.marker == 0xe1 && s.body.starts_with(kExifHead)) {
        if (const std::string block = exifWithoutPlace(std::string(s.body.substr(kExifHead.size()))); !block.empty()) {
          putSegment(out, 0xe1, std::string(kExifHead) + block);
        }
      } else if (s.marker < 0xe1 || s.marker == 0xee || (s.marker == 0xe2 && s.body.starts_with(kIccHead))) {
        out += jpeg.substr(s.at, 4 + s.body.size()); // tables, sizes, the JFIF and Adobe heads, the colour profile
      }
    }
    out += jpeg.substr(rest, at + 2 - rest);
    return out;
  }

  std::optional<std::string> turnedJpeg(std::string_view jpeg, int turns, bool mirror) {
    if (formatOf(jpeg) != Format::Jpeg) {
      return std::nullopt;
    }
    const Turn old = orientationOf(jpeg);
    // Turning a mirrored picture first undoes the mirror: it turns the other way.
    const Turn now{.turns = (old.turns + (old.mirror ? 4 - turns : turns)) & 3, .mirror = old.mirror != mirror};
    const std::uint8_t value = orientationFor(now);
    if (const auto at = jpegOrientationOffset(jpeg)) {
      std::string out(jpeg);
      const bool little = littleExif(jpeg);
      out[*at] = static_cast<char>(little ? value : 0);
      out[*at + 1] = static_cast<char>(little ? 0 : value);
      return out;
    }
    if (!exifOf(jpeg).empty()) {
      return std::nullopt;
    }
    std::string segment;
    putSegment(segment, 0xe1, std::string(kExifHead) + orientationBlock(value));
    return withSegments(jpeg, segment);
  }

  std::string withoutOrientation(std::string_view file) {
    std::string out(file);
    if (const auto at = jpegOrientationOffset(file)) {
      out[*at] = '\0';
      out[*at + 1] = '\0';
    }
    return out;
  }

} // namespace photo_meta
