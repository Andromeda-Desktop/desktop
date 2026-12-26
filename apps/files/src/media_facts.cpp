#include "media_facts.h"

#include "exif_date.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {
  constexpr std::int64_t kSecondNs = 1'000'000'000;
  constexpr std::size_t kHead = 16 * 1024;           // the dates of most JPEGs sit in here
  constexpr std::size_t kMaxMeta = 1024 * 1024;      // a HEIF index of a phone photo is a few KiB
  constexpr std::size_t kMaxExif = 256 * 1024;
  constexpr int kMaxBoxes = 256;
  constexpr std::int64_t kMacEpoch = 2'082'844'800;  // 1904-01-01 to 1970-01-01, in seconds

  class File {
  public:
    explicit File(const std::filesystem::path& path) : m_fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)) {}
    ~File() {
      if (m_fd >= 0) {
        ::close(m_fd);
      }
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    // Up to `size` bytes at `at`; shorter at the end of the file, empty on an error.
    [[nodiscard]] std::string read(std::uint64_t at, std::size_t size) const {
      std::string out(size, '\0');
      std::size_t got = 0;
      while (m_fd >= 0 && got < size) {
        const ssize_t n = ::pread(m_fd, out.data() + got, size - got, static_cast<off_t>(at + got));
        if (n <= 0) {
          break;
        }
        got += static_cast<std::size_t>(n);
      }
      out.resize(got);
      return out;
    }

  private:
    int m_fd = -1;
  };

  // `bytes` big-endian bytes at `at`; none past the end.
  std::optional<std::uint64_t> big(std::string_view data, std::size_t at, std::size_t bytes) {
    if (at > data.size() || bytes > data.size() - at) {
      return std::nullopt;
    }
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < bytes; ++i) {
      v = (v << 8) | static_cast<std::uint8_t>(data[at + i]);
    }
    return v;
  }

  struct Box {
    std::uint64_t body = 0; // where its content starts
    std::uint64_t size = 0; // of its content; to the end of the file: UINT64_MAX
  };

  // The first box of `type` at the top of the file or inside `in`, read box by box: the index of a video can sit
  // after gigabytes of frames.
  std::optional<Box> findBox(const File& file, std::string_view type, Box in = {.body = 0, .size = UINT64_MAX}) {
    std::uint64_t at = in.body;
    const std::uint64_t end = in.size == UINT64_MAX ? UINT64_MAX : in.body + in.size;
    for (int i = 0; i < kMaxBoxes && at < end; ++i) {
      const std::string head = file.read(at, 16);
      const auto small = big(head, 0, 4);
      if (!small || head.size() < 8) {
        return std::nullopt;
      }
      std::uint64_t size = *small;
      std::uint64_t header = 8;
      if (size == 1) {
        const auto large = big(head, 8, 8);
        if (!large) {
          return std::nullopt;
        }
        size = *large;
        header = 16;
      }
      const bool last = size == 0; // to the end of the file
      if (!last && (size < header || size > static_cast<std::uint64_t>(INT64_MAX) - at)) {
        return std::nullopt;
      }
      if (std::string_view(head).substr(4, 4) == type) {
        return Box{.body = at + header, .size = last ? UINT64_MAX : size - header};
      }
      if (last) {
        return std::nullopt;
      }
      at += size;
    }
    return std::nullopt;
  }

  // "+27.7172+085.3240+1400/" (ISO 6709 in degrees): latitude, then longitude, each with its sign.
  std::optional<std::pair<double, double>> position(std::string_view text) {
    std::array<double, 2> out{};
    for (double& value : out) {
      if (text.empty() || (text[0] != '+' && text[0] != '-')) {
        return std::nullopt;
      }
      const bool negative = text[0] == '-';
      text.remove_prefix(1);
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed);
      if (error != std::errc{}) {
        return std::nullopt;
      }
      value = negative ? -value : value;
      text.remove_prefix(static_cast<std::size_t>(end - text.data()));
    }
    return std::abs(out[0]) <= 90.0 && std::abs(out[1]) <= 180.0 ? std::optional(std::pair{out[0], out[1]}) : std::nullopt;
  }

  // The text of a tag, without control characters: it goes into a cache with one line per file.
  std::string tidy(std::string_view text) {
    std::string out;
    for (const char c : text.substr(0, 128)) {
      if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f) {
        out += c;
      }
    }
    return out;
  }

  // Who took a video, and where: the old QuickTime tags (udta: Android and most cameras) and the newer named ones
  // (meta: iPhones, newer Androids).
  void readMovieTags(const File& file, const Box& moov, MediaFacts& out) {
    std::string make;
    std::string model;
    std::string where;
    const auto udta = findBox(file, "udta", moov);
    if (udta) {
      const auto tag = [&](std::string_view type) -> std::string {
        const auto found = findBox(file, type, *udta);
        const std::string body = found ? file.read(found->body, static_cast<std::size_t>(std::min<std::uint64_t>(found->size, 256))) : std::string();
        return body.size() > 4 ? body.substr(4, big(body, 0, 2).value_or(0)) : std::string();
      };
      make = tag("\xa9mak");
      model = tag("\xa9mod");
      where = tag("\xa9xyz");
    }
    auto meta = findBox(file, "meta", moov);
    if (!meta && udta) {
      meta = findBox(file, "meta", *udta); // where ffmpeg puts them
    }
    if (meta && meta->size >= 8 && meta->size <= kMaxMeta) {
      if (file.read(meta->body + 4, 4) != "hdlr") { // MP4 has a version and flags first, QuickTime has not
        meta->body += 4;
        meta->size -= 4;
      }
      const auto names = findBox(file, "keys", *meta);
      const auto list = findBox(file, "ilst", *meta);
      if (names && list && names->size <= kMaxMeta) {
        const std::string keys = file.read(names->body, static_cast<std::size_t>(names->size));
        const std::uint64_t count = std::min<std::uint64_t>(big(keys, 4, 4).value_or(0), 256);
        std::size_t at = 8;
        for (std::uint64_t i = 1; i <= count; ++i) {
          const auto size = big(keys, at, 4);
          if (!size || *size < 8 || *size > keys.size() - at) {
            break;
          }
          const std::string_view name = std::string_view(keys).substr(at + 8, *size - 8);
          at += *size;
          std::string* to = name == "com.apple.quicktime.make" || name == "com.android.manufacturer"  ? &make
                            : name == "com.apple.quicktime.model" || name == "com.android.model"      ? &model
                            : name == "com.apple.quicktime.location.ISO6709"                          ? &where
                                                                                                      : nullptr;
          if (to == nullptr) {
            continue;
          }
          std::string index; // an item's type is the number of its name
          for (int shift = 24; shift >= 0; shift -= 8) {
            index += static_cast<char>((i >> shift) & 0xff);
          }
          const auto item = findBox(file, index, *list);
          const auto data = item ? findBox(file, "data", *item) : std::nullopt;
          if (data && data->size > 8 && data->size <= 256) {
            *to = file.read(data->body + 8, static_cast<std::size_t>(data->size - 8));
          }
        }
      }
    }
    make = tidy(make);
    model = tidy(model);
    out.camera = make.empty() || model.starts_with(make) ? model : model.empty() ? make : make + " " + model;
    if (const auto place = position(where); place && (std::abs(place->first) > 0.001 || std::abs(place->second) > 0.001)) {
      out.gps = place;
    }
  }

  // MP4 and MOV: the movie header (creation time in UTC, length) and the first track with a picture. Cameras without a
  // clock write 0 for the time.
  void readMovie(const File& file, MediaFacts& out, bool& dated) {
    const auto moov = findBox(file, "moov");
    const auto mvhd = moov ? findBox(file, "mvhd", *moov) : std::nullopt;
    if (!mvhd) {
      return;
    }
    const std::string body = file.read(mvhd->body, 32);
    const bool wide = big(body, 0, 1) == 1;
    const std::size_t word = wide ? 8 : 4;
    const auto created = big(body, 4, word);
    if (created && *created > static_cast<std::uint64_t>(kMacEpoch) && *created < static_cast<std::uint64_t>(kMacEpoch) * 4) {
      out.taken = static_cast<std::int64_t>(*created) - kMacEpoch;
      dated = true;
    }
    const auto units = big(body, 4 + 2 * word, 4);
    const auto length = big(body, 8 + 2 * word, word);
    if (units && length && *units > 0 && *length / *units < 1'000'000) {
      out.seconds = static_cast<int>((*length + *units / 2) / *units);
    }
    readMovieTags(file, *moov, out);
    // Tracks one after another; a sound track has no width.
    std::uint64_t at = moov->body;
    for (int i = 0; i < 16; ++i) {
      const auto trak = findBox(file, "trak", {.body = at, .size = moov->size == UINT64_MAX ? UINT64_MAX : moov->body + moov->size - at});
      if (!trak || trak->size == UINT64_MAX) {
        return;
      }
      at = trak->body + trak->size;
      const auto tkhd = findBox(file, "tkhd", *trak);
      if (!tkhd) {
        continue;
      }
      const std::string track = file.read(tkhd->body, 104);
      const std::size_t matrix = big(track, 0, 1) == 1 ? 52 : 40;
      const auto width = big(track, matrix + 36, 4);
      const auto height = big(track, matrix + 40, 4);
      if (width && height && *width >> 16 > 0 && *height >> 16 > 0) {
        out.width = static_cast<int>(*width >> 16);
        out.height = static_cast<int>(*height >> 16);
        if (big(track, matrix, 4) == 0U && big(track, matrix + 4, 4) != 0U) { // a quarter turn
          std::swap(out.width, out.height);
        }
        return;
      }
    }
  }

  // The number of the "Exif" item in a HEIF item list (iinf).
  std::optional<std::uint64_t> exifItem(std::string_view iinf) {
    const auto version = big(iinf, 0, 1);
    if (!version) {
      return std::nullopt;
    }
    std::size_t at = *version == 0 ? 6 : 8;
    while (at + 8 <= iinf.size()) {
      const auto size = big(iinf, at, 4);
      if (!size || *size < 12 || *size > iinf.size() - at) {
        return std::nullopt;
      }
      const std::string_view infe = iinf.substr(at + 8, *size - 8);
      const auto kind = big(infe, 0, 1);
      if (kind == 2 || kind == 3) {
        const std::size_t id = kind == 2 ? 2 : 4;
        if (infe.size() >= 4 + id + 6 && infe.substr(4 + id + 2, 4) == "Exif") {
          return big(infe, 4, id);
        }
      }
      at += *size;
    }
    return std::nullopt;
  }

  // Where that item's bytes are (iloc): its first extent, in the file.
  std::optional<Box> itemPlace(std::string_view iloc, std::uint64_t wanted) {
    const auto version = big(iloc, 0, 1);
    const auto sizes = big(iloc, 4, 2);
    if (!version || *version > 2 || !sizes) {
      return std::nullopt;
    }
    const std::size_t offsetSize = *sizes >> 12;
    const std::size_t lengthSize = (*sizes >> 8) & 15;
    const std::size_t baseSize = (*sizes >> 4) & 15;
    const std::size_t indexSize = *version > 0 ? *sizes & 15 : 0;
    const std::size_t idSize = *version == 2 ? 4 : 2;
    if (offsetSize > 8 || lengthSize > 8 || baseSize > 8 || indexSize > 8) {
      return std::nullopt;
    }
    const auto items = big(iloc, 6, idSize);
    std::size_t at = 6 + idSize;
    for (std::uint64_t i = 0; items && i < *items; ++i) {
      const auto id = big(iloc, at, idSize);
      at += idSize;
      const auto method = *version > 0 ? big(iloc, at, 2) : std::optional<std::uint64_t>(0);
      at += (*version > 0 ? 2 : 0) + 2;
      const auto base = big(iloc, at, baseSize);
      at += baseSize;
      const auto extents = big(iloc, at, 2);
      at += 2;
      if (!id || !method || !base || !extents) {
        return std::nullopt;
      }
      if (*id == wanted && *extents > 0 && (*method & 15) == 0) {
        const auto offset = big(iloc, at + indexSize, offsetSize);
        const auto length = big(iloc, at + indexSize + offsetSize, lengthSize);
        if (!offset || !length || *offset > static_cast<std::uint64_t>(INT64_MAX) - std::min<std::uint64_t>(*base, INT64_MAX)) {
          return std::nullopt;
        }
        return Box{.body = *base + *offset, .size = *length};
      }
      at += static_cast<std::size_t>(*extents) * (indexSize + offsetSize + lengthSize);
    }
    return std::nullopt;
  }

  // The largest picture described (the smaller ones are its tiles and its thumbnail), and whether it is turned.
  void readHeifSize(const File& file, const Box& meta, MediaFacts& out) {
    const auto iprp = findBox(file, "iprp", meta);
    const auto ipco = iprp ? findBox(file, "ipco", *iprp) : std::nullopt;
    if (!ipco || ipco->size > kMaxMeta) {
      return;
    }
    const std::string list = file.read(ipco->body, static_cast<std::size_t>(ipco->size));
    bool turned = false;
    for (std::size_t at = 0; at + 8 <= list.size();) {
      const auto size = big(list, at, 4);
      if (!size || *size < 8 || *size > list.size() - at) {
        break;
      }
      const std::string_view type = std::string_view(list).substr(at + 4, 4);
      if (type == "ispe") {
        const auto width = big(list, at + 12, 4);
        const auto height = big(list, at + 16, 4);
        if (width && height && *width < 100'000 && *height < 100'000 &&
            *width * *height > static_cast<std::uint64_t>(out.width) * static_cast<std::uint64_t>(out.height)) {
          out.width = static_cast<int>(*width);
          out.height = static_cast<int>(*height);
        }
      } else if (type == "irot") {
        turned = turned || (big(list, at + 8, 1).value_or(0) & 1) != 0;
      }
      at += *size;
    }
    if (turned) {
      std::swap(out.width, out.height);
    }
  }

  void take(const PhotoExif& exif, MediaFacts& out, bool& dated);

  // HEIF and AVIF: the sizes, and the TIFF block of the "Exif" item.
  void readHeif(const File& file, MediaFacts& out, bool& dated) {
    const auto meta = findBox(file, "meta");
    if (!meta || meta->size < 4 || meta->size > kMaxMeta) {
      return;
    }
    const Box inside{.body = meta->body + 4, .size = meta->size - 4}; // a version and flags come first
    readHeifSize(file, inside, out);
    const auto iinf = findBox(file, "iinf", inside);
    const auto iloc = findBox(file, "iloc", inside);
    if (!iinf || !iloc || iinf->size > kMaxMeta || iloc->size > kMaxMeta) {
      return;
    }
    const auto item = exifItem(file.read(iinf->body, static_cast<std::size_t>(iinf->size)));
    const auto place = item ? itemPlace(file.read(iloc->body, static_cast<std::size_t>(iloc->size)), *item) : std::nullopt;
    if (!place) {
      return;
    }
    // The item starts with how far on its TIFF header is.
    const std::string exif = file.read(place->body, static_cast<std::size_t>(std::min<std::uint64_t>(place->size, kMaxExif)));
    const auto skip = big(exif, 0, 4);
    if (skip && *skip <= exif.size() - 4) {
      take(parsePhotoExif(std::string_view(exif).substr(4 + static_cast<std::size_t>(*skip))), out, dated);
    }
  }

  // JPEG: the frame header after the notes, which can hold megabytes: each segment says how long it is.
  void readJpegSize(const File& file, std::string_view head, MediaFacts& out) {
    std::uint64_t at = 2;
    for (int i = 0; i < 200; ++i) {
      const std::string part = at + 9 <= head.size() ? std::string(head.substr(at, 9)) : file.read(at, 9);
      const auto marker = big(part, 1, 1);
      const auto length = big(part, 2, 2);
      if (big(part, 0, 1) != 0xffU || !marker || !length || *length < 2) {
        return;
      }
      if (*marker >= 0xc0 && *marker <= 0xcf && *marker != 0xc4 && *marker != 0xc8 && *marker != 0xcc) {
        out.height = static_cast<int>(big(part, 5, 2).value_or(0));
        out.width = static_cast<int>(big(part, 7, 2).value_or(0));
        return;
      }
      at += 2 + *length;
    }
  }

  std::uint32_t little(std::string_view data, std::size_t at, std::size_t bytes) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < bytes && at + i < data.size(); ++i) {
      v |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(data[at + i])) << (8 * i);
    }
    return v;
  }

  void readSize(const File& file, std::string_view head, MediaFacts& out) {
    if (head.starts_with("\xff\xd8")) {
      readJpegSize(file, head, out);
      if (const auto turn = jpegOrientationOffset(head)) { // 5 to 8 lie on their side
        const auto value = std::max(big(head, *turn, 1).value_or(0), big(head, *turn + 1, 1).value_or(0));
        if (value >= 5 && value <= 8) {
          std::swap(out.width, out.height);
        }
      }
    } else if (head.starts_with("\x89PNG")) {
      out.width = static_cast<int>(std::min<std::uint64_t>(big(head, 16, 4).value_or(0), 1'000'000));
      out.height = static_cast<int>(std::min<std::uint64_t>(big(head, 20, 4).value_or(0), 1'000'000));
    } else if (head.starts_with("GIF8")) {
      out.width = static_cast<int>(little(head, 6, 2));
      out.height = static_cast<int>(little(head, 8, 2));
    } else if (head.starts_with("RIFF") && head.size() >= 30 && head.substr(8, 4) == "WEBP") {
      const std::string_view kind = head.substr(12, 4);
      if (kind == "VP8X") {
        out.width = static_cast<int>(little(head, 24, 3) + 1);
        out.height = static_cast<int>(little(head, 27, 3) + 1);
      } else if (kind == "VP8L") {
        const std::uint32_t bits = little(head, 21, 4);
        out.width = static_cast<int>((bits & 0x3fff) + 1);
        out.height = static_cast<int>(((bits >> 14) & 0x3fff) + 1);
      } else {
        out.width = static_cast<int>(little(head, 26, 2) & 0x3fff);
        out.height = static_cast<int>(little(head, 28, 2) & 0x3fff);
      }
    }
  }

  // JPEG and the rest: a whole EXIF segment is at most 64 KiB, and most files need only the first few.
  void readStill(const File& file, MediaFacts& out, bool& dated) {
    std::string head = file.read(0, kHead);
    take(parsePhotoExif(head), out, dated);
    if (!dated && head.size() == kHead) {
      head += file.read(kHead, 128 * 1024 - kHead);
      take(parsePhotoExif(head), out, dated);
    }
    readSize(file, head, out);
  }

  // A wall time (kept as if in UTC, as EXIF dates are) in this computer's zone.
  std::int64_t localSeconds(std::time_t wall) {
    std::tm tm{};
    ::gmtime_r(&wall, &tm);
    tm.tm_isdst = -1;
    return ::mktime(&tm);
  }

  void take(const PhotoExif& exif, MediaFacts& out, bool& dated) {
    if (exif.taken) {
      out.taken = localSeconds(std::chrono::system_clock::to_time_t(*exif.taken));
      dated = true;
    }
    // 0, 0 is what a camera writes that has not found its place yet.
    if (exif.gps && (std::abs(exif.gps->first) > 0.001 || std::abs(exif.gps->second) > 0.001)) {
      out.gps = exif.gps;
    }
    out.camera = exif.camera;
  }

  bool digits(std::string_view text, std::size_t at, std::size_t count) {
    return at + count <= text.size() &&
           std::ranges::all_of(text.substr(at, count), [](unsigned char c) { return std::isdigit(c) != 0; });
  }
  int number(std::string_view text, std::size_t at, std::size_t count) {
    int v = 0;
    for (std::size_t i = 0; i < count; ++i) {
      v = v * 10 + (text[at + i] - '0');
    }
    return v;
  }
} // namespace

std::optional<std::int64_t> dateInName(std::string_view name) {
  const auto digit = [&](std::size_t at) { return at < name.size() && std::isdigit(static_cast<unsigned char>(name[at])) != 0; };
  for (std::size_t at = 0; at + 8 <= name.size(); ++at) {
    if ((at > 0 && digit(at - 1)) || !digits(name, at, 4)) {
      continue;
    }
    std::size_t next = at + 4;
    const char mark = name[next];
    const bool spaced = mark == '-' || mark == '_' || mark == '.';
    next += spaced ? 1 : 0;
    if (!digits(name, next, 2) || (spaced && (next + 2 >= name.size() || name[next + 2] != mark))) {
      continue;
    }
    const int year = number(name, at, 4);
    const int month = number(name, next, 2);
    next += spaced ? 3 : 2;
    if (!digits(name, next, 2)) {
      continue;
    }
    const int day = number(name, next, 2);
    next += 2;
    const std::chrono::year_month_day date{std::chrono::year(year), std::chrono::month(static_cast<unsigned>(month)),
                                           std::chrono::day(static_cast<unsigned>(day))};
    // 20260231 and 20991231 are numbers, not days a photo was taken.
    if (year < 1990 || !date.ok() ||
        std::chrono::sys_days(date) > std::chrono::system_clock::now() + std::chrono::days(1)) {
      continue;
    }
    std::array<int, 3> time{};
    // A few marks before the time ("2026-12-26 13-45-10", "20240512_101010", "2024-05-12 at 10.10.10"); other letters
    // mean that a counter follows ("20240512-WA0003").
    std::size_t clock = next;
    while (clock < name.size() && clock < next + 4 && std::string_view(" -_.atT").contains(name[clock])) {
      ++clock;
    }
    std::size_t parts = 0;
    for (; clock != next && parts < time.size() && digits(name, clock, 2); ++parts) {
      time[parts] = number(name, clock, 2);
      clock += 2;
      if (clock < name.size() && !digit(clock)) {
        ++clock;
      }
    }
    if (parts < 2 || time[0] > 23 || time[1] > 59 || time[2] > 59) {
      time = {};
    }
    const auto wall = std::chrono::sys_seconds(std::chrono::sys_days(date)) + std::chrono::hours(time[0]) +
                      std::chrono::minutes(time[1]) + std::chrono::seconds(time[2]);
    return localSeconds(static_cast<std::time_t>(wall.time_since_epoch().count()));
  }
  return std::nullopt;
}

MediaFacts readMediaFacts(const std::filesystem::path& file, std::string_view contentType, std::int64_t mtimeNs) {
  MediaFacts out;
  bool dated = false;
  const File in(file);
  if (contentType.starts_with("video/")) {
    readMovie(in, out, dated);
  } else if (contentType.starts_with("image/hei") || contentType == "image/avif") {
    readHeif(in, out, dated);
  } else {
    readStill(in, out, dated);
  }
  if (!dated) {
    out.taken = dateInName(file.filename().string()).value_or(mtimeNs / kSecondNs);
  }
  return out;
}

bool blankMoviePlace(const std::filesystem::path& file) {
  constexpr std::uint64_t kMostIndex = 256 * 1024 * 1024;
  std::optional<Box> moov;
  std::string index;
  {
    const File in(file);
    moov = findBox(in, "moov");
    if (!moov || moov->size > kMostIndex) {
      return false;
    }
    index = in.read(moov->body, static_cast<std::size_t>(moov->size));
  }
  // Cameras that note the way they went while they film, frame by frame, and XMP.
  if (index.size() != moov->size || index.contains("gpmd") || index.contains("camm") || index.contains("GPSLatitude")) {
    return false;
  }
  const std::string before = index;
  // "+27.7172+085.3240+1400/", wherever it stands.
  const auto digits = [&](std::size_t at) {
    std::size_t end = at;
    bool point = false;
    while (end < index.size() && (std::isdigit(static_cast<unsigned char>(index[end])) != 0 || (index[end] == '.' && !std::exchange(point, true)))) {
      ++end;
    }
    return point && end > at + 2 ? end : at;
  };
  for (std::size_t at = 0; at + 8 < index.size(); ++at) {
    if (index[at] != '+' && index[at] != '-') {
      continue;
    }
    std::size_t end = digits(at + 1);
    if (end == at + 1 || end >= index.size() || (index[end] != '+' && index[end] != '-')) {
      continue;
    }
    const std::size_t second = digits(end + 1);
    if (second == end + 1) {
      continue;
    }
    end = second;
    if (end < index.size() && (index[end] == '+' || index[end] == '-')) { // the height
      ++end;
      while (end < index.size() && (std::isdigit(static_cast<unsigned char>(index[end])) != 0 || index[end] == '.')) {
        ++end;
      }
    }
    std::fill(index.begin() + static_cast<std::ptrdiff_t>(at), index.begin() + static_cast<std::ptrdiff_t>(end), ' ');
    at = end;
  }
  // 3GP keeps it as numbers, with the name of the place.
  for (std::size_t at = index.find("loci"); at != std::string::npos; at = index.find("loci", at + 4)) {
    const auto size = at >= 4 ? big(index, at - 4, 4) : std::nullopt;
    if (size && *size >= 12 && *size <= 4096 && *size <= index.size() - (at - 4)) {
      index.replace(at, 4, "free");
      std::fill(index.begin() + static_cast<std::ptrdiff_t>(at + 4), index.begin() + static_cast<std::ptrdiff_t>(at - 4 + *size), '\0');
    }
  }
  if (index == before) {
    return true;
  }
  const int fd = ::open(file.c_str(), O_WRONLY | O_CLOEXEC);
  std::size_t put = 0;
  while (fd >= 0 && put < index.size()) {
    const ssize_t n = ::pwrite(fd, index.data() + put, index.size() - put, static_cast<off_t>(moov->body + put));
    if (n <= 0) {
      break;
    }
    put += static_cast<std::size_t>(n);
  }
  return fd >= 0 && ::close(fd) == 0 && put == index.size();
}
