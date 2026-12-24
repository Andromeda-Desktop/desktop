#include "photo_meta.h"

#include "exif_date.h"

#include <algorithm>
#include <array>
#include <cstddef>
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

    // A TIFF block that can be changed in place; reads outside it are none, writes outside it do nothing.
    struct Tiff {
      std::string& data;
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
      void write(std::size_t at, std::size_t bytes, std::uint32_t v) {
        if (at > data.size() || bytes > data.size() - at) {
          return;
        }
        for (std::size_t i = 0; i < bytes; ++i) {
          data[at + (little ? i : bytes - 1 - i)] = static_cast<char>((v >> (8 * i)) & 0xff);
        }
      }
      void wipe(std::size_t at, std::size_t bytes) {
        if (at < data.size()) {
          std::fill_n(data.begin() + static_cast<std::ptrdiff_t>(at), std::min(bytes, data.size() - at), '\0');
        }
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
      void setNumber(std::size_t ifd, std::uint32_t tag, std::uint32_t v) {
        if (const auto e = find(ifd, tag); e && e->count == 1 && (e->type == 3 || e->type == 4)) {
          write(e->at + 8, e->type == 3 ? 2 : 4, v);
        }
      }
    };

    std::optional<Tiff> openTiff(std::string& block) {
      if (block.size() < 8 || !(block.starts_with("II*\0"sv) || block.starts_with("MM\0*"sv))) {
        return std::nullopt;
      }
      return Tiff{.data = block, .little = block[0] == 'I'};
    }

    // Data about the old pixels goes: see carriedOver.
    void cleanExif(std::string& block, photo_edit::Size size) {
      auto tiff = openTiff(block);
      if (!tiff) {
        block.clear();
        return;
      }
      const auto ifd0 = tiff->read(4, 4);
      if (!ifd0) {
        return;
      }
      tiff->setNumber(*ifd0, 0x0112, 1); // Orientation
      tiff->setNumber(*ifd0, 0x0100, static_cast<std::uint32_t>(size.width));
      tiff->setNumber(*ifd0, 0x0101, static_cast<std::uint32_t>(size.height));
      if (const auto exif = tiff->number(*ifd0, 0x8769)) {
        tiff->setNumber(*exif, 0xa002, static_cast<std::uint32_t>(size.width));
        tiff->setNumber(*exif, 0xa003, static_cast<std::uint32_t>(size.height));
      }
      // The small preview hangs off a second directory: its bytes and the way to it.
      const auto entries = tiff->read(*ifd0, 2);
      if (!entries || *entries > kMaxEntries) {
        return;
      }
      const std::size_t next = *ifd0 + 2 + (std::size_t{*entries} * 12);
      if (const auto ifd1 = tiff->read(next, 4); ifd1 && *ifd1 != 0) {
        for (const auto& [offset, length] : {std::pair{0x0201U, 0x0202U}, std::pair{0x0111U, 0x0117U}}) {
          const auto at = tiff->number(*ifd1, offset);
          const auto bytes = tiff->number(*ifd1, length);
          if (at && bytes) {
            tiff->wipe(*at, *bytes);
          }
        }
        tiff->write(next, 4, 0);
      }
    }

    void replaceAll(std::string& text, std::string_view from, std::string_view to) {
      for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
      }
    }

    // XMP says some things twice: the turn, that a video follows the photo (an edit drops it), and a preview.
    void cleanXmp(std::string& xmp) {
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
    }

    // Photoshop's block holds the captions and, as resources 1033 and 1036, a preview.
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
        if (id != 1033 && id != 1036) {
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
          putSegment(kept, s.marker, std::string(kXmpHead) + xmp);
        } else if (s.marker == 0xe2 && s.body.starts_with(kIccHead) && profile) {
          putSegment(kept, s.marker, s.body);
        } else if (s.marker == 0xed && s.body.starts_with(kPhotoshopHead)) {
          putSegment(kept, s.marker, cleanPhotoshop(s.body));
        } else if (s.marker == 0xfe) {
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
      constexpr std::array kSame{"sRGB"sv, "gAMA"sv, "cHRM"sv, "cICP"sv, "pHYs"sv, "tEXt"sv, "zTXt"sv, "tIME"sv};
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
          std::string text(c.body);
          if (text.starts_with("XML:com.adobe.xmp")) {
            cleanXmp(text);
          }
          put(c.type, text);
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
      return heifExif(file);
    }
    return {};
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
