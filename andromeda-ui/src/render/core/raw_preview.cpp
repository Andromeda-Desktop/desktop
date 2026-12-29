#include "render/core/raw_preview.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
  using Bytes = std::span<const std::uint8_t>;

  constexpr std::array<std::string_view, 28> kEndings{"3fr", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "fff", "gpr", "iiq", "k25", "kdc", "mef",
                                                      "mos", "mrw", "nef", "nrw", "orf", "ori", "pef", "raf", "rw2", "rwl", "sr2", "srf", "srw", "x3f"};

  // A file read only where it is looked at: the picture is a small part of it.
  class Pieces {
  public:
    Pieces(int fd, std::size_t size) : m_fd(fd), m_size(size), m_have((size / kPiece) + 1) {
      void* at = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
      m_bytes = at == MAP_FAILED ? nullptr : static_cast<std::uint8_t*>(at);
    }
    ~Pieces() {
      if (m_bytes != nullptr) {
        ::munmap(m_bytes, m_size);
      }
    }
    Pieces(const Pieces&) = delete;
    Pieces& operator=(const Pieces&) = delete;
    [[nodiscard]] Bytes all() const { return m_bytes == nullptr ? Bytes{} : Bytes(m_bytes, m_size); }
    // What cannot be read stays zero, which is no picture.
    void read(Bytes wanted) {
      if (m_bytes == nullptr || wanted.empty() || wanted.data() < m_bytes || wanted.data() >= m_bytes + m_size) {
        return;
      }
      const auto first = static_cast<std::size_t>(wanted.data() - m_bytes) / kPiece;
      const auto last = (static_cast<std::size_t>(wanted.data() - m_bytes) + wanted.size() - 1) / kPiece;
      for (std::size_t i = first; i <= last; ++i) {
        const std::size_t from = i * kPiece;
        for (std::size_t have = m_have[i] ? kPiece : 0; have < std::min(kPiece, m_size - from);) {
          const ssize_t n = ::pread(m_fd, m_bytes + from + have, std::min(kPiece, m_size - from) - have, static_cast<off_t>(from + have));
          if (n <= 0) {
            break;
          }
          have += static_cast<std::size_t>(n);
        }
        m_have[i] = true;
      }
    }

  private:
    static constexpr std::size_t kPiece = 65536;
    int m_fd;
    std::size_t m_size;
    std::uint8_t* m_bytes = nullptr;
    std::vector<bool> m_have;
  };
  thread_local Pieces* t_pieces = nullptr; // of the file at hand; none when all of it is in memory

  Bytes within(Bytes b, std::uint64_t at, std::uint64_t size) { return at <= b.size() && size <= b.size() - at ? b.subspan(at, size) : Bytes{}; }
  // The same, there to be read.
  Bytes part(Bytes b, std::uint64_t at, std::uint64_t size) {
    const Bytes out = within(b, at, size);
    if (t_pieces != nullptr) {
      t_pieces->read(out);
    }
    return out;
  }
  bool begins(Bytes b, std::string_view with) { return b.size() >= with.size() && std::memcmp(b.data(), with.data(), with.size()) == 0; }

  std::uint64_t number(Bytes b, std::uint64_t at, std::size_t size, bool little) {
    const Bytes n = part(b, at, size);
    std::uint64_t out = 0;
    for (std::size_t i = 0; i < n.size(); ++i) {
      out = (out << 8) | n[little ? n.size() - 1 - i : i];
    }
    return out;
  }

  // The blocks of a TIFF file and the tags in them.
  struct Tiff {
    Bytes file;
    bool little = true;
    std::uint64_t base = 0; // what the offsets count from

    struct Tag {
      std::uint16_t name = 0;
      std::uint16_t type = 0;
      std::uint32_t count = 0;
      std::uint64_t at = 0; // of its first value
    };

    static std::optional<Tiff> of(Bytes b, std::uint64_t base = 0) {
      if (b.size() < 8 || (b[0] != 'I' && b[0] != 'M') || b[1] != b[0]) {
        return std::nullopt;
      }
      return Tiff{.file = b, .little = b[0] == 'I', .base = base};
    }
    [[nodiscard]] std::uint64_t u16(std::uint64_t at) const { return number(file, at, 2, little); }
    [[nodiscard]] std::uint64_t u32(std::uint64_t at) const { return number(file, at, 4, little); }
    [[nodiscard]] static std::uint64_t sizeOf(std::uint16_t type) {
      constexpr std::array<std::uint8_t, 14> kSizes{0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4};
      return type < kSizes.size() ? kSizes[type] : 0;
    }
    [[nodiscard]] std::uint64_t value(const Tag& tag, std::uint32_t i = 0) const {
      const auto size = sizeOf(tag.type);
      return i < tag.count && (size == 1 || size == 2 || size == 4) ? number(file, tag.at + (i * size), size, little) : 0;
    }
    [[nodiscard]] std::vector<Tag> tags(std::uint64_t block) const {
      std::vector<Tag> out;
      if (part(file, block, 2).empty()) {
        return out;
      }
      const auto count = std::min<std::uint64_t>(u16(block), 1000);
      for (std::uint64_t i = 0; i < count; ++i) {
        const std::uint64_t at = block + 2 + (i * 12);
        if (part(file, at, 12).empty()) {
          break;
        }
        Tag tag{.name = static_cast<std::uint16_t>(u16(at)), .type = static_cast<std::uint16_t>(u16(at + 2)),
                .count = static_cast<std::uint32_t>(u32(at + 4)), .at = at + 8};
        const std::uint64_t size = sizeOf(tag.type) * tag.count;
        if (size > 4) {
          tag.at = base + u32(at + 8);
        }
        if (size != 0 && !part(file, tag.at, size).empty()) {
          out.push_back(tag);
        }
      }
      return out;
    }
    [[nodiscard]] std::uint64_t next(std::uint64_t block) const { return u32(block + 2 + (u16(block) * 12)); }
  };

  const Tiff::Tag* named(const std::vector<Tiff::Tag>& tags, std::uint16_t name) {
    const auto it = std::ranges::find(tags, name, &Tiff::Tag::name);
    return it == tags.end() ? nullptr : &*it;
  }

  ImageOrientation orientationOf(std::uint64_t v) { return v >= 1 && v <= 8 ? static_cast<ImageOrientation>(v) : ImageOrientation::Normal; }

  struct Jpeg {
    int width = 0;
    int height = 0;
    bool turns = false; // it says itself which way is up
  };
  // A picture for a screen: raw data is often packed as a JPEG too, but without loss, in more bits or as one colour.
  std::optional<Jpeg> jpegOf(Bytes b) {
    if (b.size() < 4 || b[0] != 0xFF || b[1] != 0xD8) {
      return std::nullopt;
    }
    Jpeg out;
    for (std::size_t at = 2; at + 4 <= b.size() && b[at] == 0xFF;) {
      const std::uint8_t kind = b[at + 1];
      if (kind == 0xFF) {
        ++at;
        continue;
      }
      const Bytes body = part(b, at + 4, number(b, at + 2, 2, false) - 2);
      if (body.empty()) {
        return std::nullopt;
      }
      if (kind == 0xE1 && begins(body, std::string_view("Exif\0\0", 6))) {
        if (const auto tiff = Tiff::of(body.subspan(6))) {
          out.turns = out.turns || named(tiff->tags(tiff->u32(4)), 0x0112) != nullptr;
        }
      }
      if (kind >= 0xC0 && kind <= 0xCF && kind != 0xC4 && kind != 0xC8 && kind != 0xCC) {
        if (kind > 0xC2 || body.size() < 6 || body[0] != 8 || body[5] != 3) {
          return std::nullopt;
        }
        out.height = static_cast<int>(number(body, 1, 2, false));
        out.width = static_cast<int>(number(body, 3, 2, false));
        return out.width > 0 && out.height > 0 ? std::optional(out) : std::nullopt;
      }
      at += 4 + body.size();
    }
    return std::nullopt;
  }

  // Keeps the largest picture that was offered.
  struct Best {
    raw_preview::Found found;
    bool turns = false;

    void offer(Bytes jpeg) {
      if (const auto j = jpegOf(jpeg); j && static_cast<std::int64_t>(j->width) * j->height > static_cast<std::int64_t>(found.width) * found.height) {
        found.jpeg = jpeg;
        found.width = j->width;
        found.height = j->height;
        turns = j->turns;
      }
    }
  };

  // Olympus keeps the larger picture in a block of its own notes.
  void olympus(const Tiff& tiff, const Tiff::Tag& notes, Best& best) {
    const Bytes own = part(tiff.file, notes.at, notes.count);
    const std::uint64_t block = begins(own, std::string_view("OLYMPUS\0", 8)) ? 12 : begins(own, std::string_view("OM SYSTEM\0", 10)) ? 16 : 0;
    if (block == 0 || own.size() < block) {
      return;
    }
    // Its offsets count from the notes, and may lead past them.
    const Tiff inner{.file = tiff.file.subspan(notes.at), .little = own[block - 4] == 'I'};
    const auto tags = inner.tags(block);
    if (const auto* camera = named(tags, 0x2020)) {
      const auto settings = inner.tags(camera->type == 13 || camera->type == 4 ? inner.value(*camera) : camera->at);
      const auto* at = named(settings, 0x0101);
      const auto* size = named(settings, 0x0102);
      if (at != nullptr && size != nullptr) {
        best.offer(part(inner.file, inner.value(*at), inner.value(*size)));
      }
    }
  }

  // Every block of the file: in a row, and inside each other.
  std::optional<ImageOrientation> tiffPictures(Bytes file, Best& best) {
    const auto tiff = Tiff::of(file);
    if (!tiff) {
      return std::nullopt;
    }
    std::optional<ImageOrientation> up;
    std::vector<std::uint64_t> waiting{tiff->u32(4)};
    std::vector<std::uint64_t> seen;
    while (!waiting.empty() && seen.size() < 64) {
      const std::uint64_t block = waiting.back();
      waiting.pop_back();
      if (block < 8 || std::ranges::contains(seen, block)) {
        continue;
      }
      seen.push_back(block);
      const auto tags = tiff->tags(block);
      if (tags.empty()) {
        continue;
      }
      if (seen.size() == 1) {
        if (const auto* turn = named(tags, 0x0112)) {
          up = orientationOf(tiff->value(*turn));
        }
      }
      const auto pair = [&](std::uint16_t where, std::uint16_t howLong) {
        const auto* at = named(tags, where);
        const auto* size = named(tags, howLong);
        if (at != nullptr && size != nullptr && at->count == 1 && size->count == 1) {
          best.offer(part(file, tiff->value(*at), tiff->value(*size)));
        }
      };
      pair(0x0201, 0x0202);
      pair(0x0111, 0x0117); // one strip that is a JPEG: jpegOf tells
      if (const auto* whole = named(tags, 0x002E)) { // Panasonic
        best.offer(part(file, whole->at, whole->count));
      }
      if (const auto* notes = named(tags, 0x927C)) {
        olympus(*tiff, *notes, best);
      }
      for (const std::uint16_t name : std::array<std::uint16_t, 2>{0x014A, 0x8769}) {
        if (const auto* inner = named(tags, name)) {
          for (std::uint32_t i = 0; i < std::min(inner->count, 16U); ++i) {
            waiting.push_back(tiff->value(*inner, i));
          }
        }
      }
      waiting.push_back(tiff->next(block));
    }
    return up;
  }

  // Canon's CR3 is built like a film: boxes with a length and a name.
  void boxes(Bytes in, int depth, Best& best, std::optional<ImageOrientation>& up, Bytes file) {
    std::uint64_t first = 0; // of a track: where its only picture lies, and its length
    std::uint64_t length = 0;
    for (std::size_t at = 0; at + 8 <= in.size();) {
      (void)part(in, at, std::min<std::size_t>(64, in.size() - at));
      std::uint64_t size = number(in, at, 4, false);
      std::size_t head = 8;
      if (size == 1) {
        size = number(in, at + 8, 8, false);
        head = 16;
      } else if (size == 0) {
        size = in.size() - at;
      }
      const Bytes box = within(in, at, size);
      if (size < head || box.empty()) {
        return;
      }
      const Bytes name = in.subspan(at + 4, 4);
      Bytes body = box.subspan(head);
      const auto is = [&name](std::string_view what) { return begins(name, what); };
      if (is("uuid") && body.size() > 16) {
        constexpr std::array<std::uint8_t, 4> kPictures{0xEA, 0xF4, 0x2B, 0x5E};
        body = body.subspan(std::ranges::equal(body.first(4), kPictures) ? std::min<std::size_t>(24, body.size()) : 16);
      }
      if (is("CMT1")) {
        if (const auto tiff = Tiff::of(part(body, 0, body.size()))) {
          if (const auto tags = tiff->tags(tiff->u32(4)); const auto* turn = named(tags, 0x0112)) {
            up = orientationOf(tiff->value(*turn));
          }
        }
      } else if (is("PRVW") && body.size() > 16) {
        best.offer(part(body, 16, number(body, 12, 4, false)));
      } else if (is("stsz") && body.size() >= 12) {
        length = number(body, 4, 4, false);
        length = length == 0 ? number(body, 12, 4, false) : length;
      } else if (is("co64")) {
        first = number(body, 8, 8, false);
      } else if (is("stco")) {
        first = number(body, 8, 4, false);
      } else if (depth < 6 && (is("moov") || is("trak") || is("mdia") || is("minf") || is("stbl") || is("uuid"))) {
        boxes(body, depth + 1, best, up, file);
      }
      at += size;
    }
    if (first != 0 && length != 0) {
      best.offer(part(file, first, length));
    }
  }

  std::string text(Bytes b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }
  void put(std::string& out, std::uint64_t at, std::size_t size, std::uint64_t v, bool little) {
    for (std::size_t i = 0; i < size; ++i) {
      out[at + i] = static_cast<char>((v >> (8 * (little ? i : size - 1 - i))) & 0xFF);
    }
  }

  // CR3 has a small TIFF file for the photo, one for how it was taken and one for the place: made into one block.
  std::string joinedExif(Bytes image, Bytes taken, Bytes place) {
    const auto first = Tiff::of(image);
    if (!first) {
      return {};
    }
    std::string out = text(image);
    struct Entry {
      std::uint16_t name;
      std::string bytes;
    };
    std::vector<Entry> entries;
    const std::uint64_t block = first->u32(4);
    const std::uint64_t count = std::min<std::uint64_t>(first->u16(block), 200);
    for (std::uint64_t i = 0; i < count; ++i) {
      const Bytes entry = part(image, block + 2 + (i * 12), 12);
      if (entry.empty()) {
        return {};
      }
      entries.push_back({.name = static_cast<std::uint16_t>(number(entry, 0, 2, first->little)), .bytes = text(entry)});
    }
    for (const auto& [name, from] : {std::pair<std::uint16_t, Bytes>{0x8769, taken}, std::pair<std::uint16_t, Bytes>{0x8825, place}}) {
      const auto tiff = Tiff::of(from);
      if (!tiff || tiff->little != first->little || tiff->u32(4) < 8) {
        continue;
      }
      out.resize((out.size() + 1) / 2 * 2);
      const std::uint64_t base = out.size();
      std::string moved = text(from);
      const std::uint64_t own = tiff->u32(4);
      for (std::uint64_t i = 0; i < std::min<std::uint64_t>(tiff->u16(own), 200); ++i) {
        const std::uint64_t at = own + 2 + (i * 12);
        if (part(from, at, 12).empty()) {
          break;
        }
        if (Tiff::sizeOf(static_cast<std::uint16_t>(tiff->u16(at + 2))) * tiff->u32(at + 4) > 4) {
          put(moved, at + 8, 4, tiff->u32(at + 8) + base, first->little); // what it points to has moved with it
        }
      }
      out += moved;
      Entry pointer{.name = name, .bytes = std::string(12, '\0')};
      put(pointer.bytes, 0, 2, name, first->little);
      put(pointer.bytes, 2, 2, 4, first->little);
      put(pointer.bytes, 4, 4, 1, first->little);
      put(pointer.bytes, 8, 4, base + own, first->little);
      std::erase_if(entries, [name](const Entry& e) { return e.name == name; });
      entries.push_back(std::move(pointer));
    }
    std::ranges::sort(entries, {}, &Entry::name);
    out.resize((out.size() + 1) / 2 * 2);
    const std::uint64_t at = out.size();
    out.resize(at + 2);
    put(out, at, 2, entries.size(), first->little);
    for (const Entry& e : entries) {
      out += e.bytes;
    }
    out.append(4, '\0');
    put(out, 4, 4, at, first->little);
    return out;
  }

  // The box of this name inside moov/uuid.
  Bytes canonBox(Bytes in, std::string_view wanted, int depth) {
    for (std::size_t at = 0; at + 8 <= in.size();) {
      const std::uint64_t size = number(in, at, 4, false);
      const Bytes box = within(in, at, std::min<std::uint64_t>(size, in.size() - at));
      if (size < 8 || box.size() < 8) {
        return {};
      }
      const Bytes name = in.subspan(at + 4, 4);
      if (begins(name, wanted)) {
        return box.size() == size ? box.subspan(8) : Bytes{};
      }
      const std::size_t head = begins(name, "uuid") ? 24 : 8;
      if (depth < 2 && (begins(name, "moov") || begins(name, "uuid")) && box.size() > head) {
        if (const Bytes found = canonBox(box.subspan(head), wanted, depth + 1); !found.empty()) {
          return found;
        }
      }
      at += size;
    }
    return {};
  }

  // Sigma: a list of sections at the end of the file.
  void sigma(Bytes file, Best& best) {
    const std::uint64_t list = number(file, file.size() - 4, 4, true);
    if (!begins(part(file, list, 12), "SECd")) {
      return;
    }
    const auto count = std::min<std::uint64_t>(number(file, list + 8, 4, true), 100);
    for (std::uint64_t i = 0; i < count; ++i) {
      const std::uint64_t entry = list + 12 + (i * 12);
      const Bytes section = part(file, number(file, entry, 4, true), number(file, entry + 4, 4, true));
      if (begins(section, "SECi") && section.size() > 28) {
        best.offer(section.subspan(28));
      }
    }
  }
} // namespace

namespace raw_preview {

  bool isRaw(std::string_view path) {
    const auto dot = path.rfind('.');
    std::string ending(dot == std::string_view::npos ? path : path.substr(dot + 1));
    std::ranges::transform(ending, ending.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    return std::ranges::contains(kEndings, ending);
  }

  std::optional<Found> find(std::span<const std::uint8_t> file) {
    if (file.size() < 128) {
      return std::nullopt;
    }
    (void)part(file, 0, 128);
    Best best;
    std::optional<ImageOrientation> up;
    if (begins(file, "FUJIFILMCCD-RAW")) {
      best.offer(part(file, number(file, 84, 4, false), number(file, 88, 4, false)));
    } else if (begins(file, "FOVb")) {
      sigma(file, best);
    } else if (begins(file.subspan(4), "ftypcrx ")) {
      boxes(file, 0, best, up, file);
    } else {
      up = tiffPictures(file, best);
    }
    if (best.found.jpeg.empty()) {
      return std::nullopt;
    }
    best.found.orientation = best.turns ? ImageOrientation::Normal : up.value_or(ImageOrientation::Normal);
    return best.found;
  }

  std::optional<Taken> read(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
      return std::nullopt;
    }
    std::optional<Taken> out;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
      // Read, not mapped: a file cut short while it is mapped would end the app.
      Pieces pieces(fd, static_cast<std::size_t>(st.st_size));
      t_pieces = &pieces;
      if (const auto found = find(pieces.all())) {
        out = Taken{.jpeg = {found->jpeg.begin(), found->jpeg.end()}, .orientation = found->orientation, .width = found->width, .height = found->height};
      }
      t_pieces = nullptr;
    }
    ::close(fd);
    return out;
  }

  std::string exif(std::span<const std::uint8_t> file) {
    if (file.size() < 128) {
      return {};
    }
    if (begins(file, "FUJIFILMCCD-RAW")) {
      const Bytes jpeg = file.subspan(std::min<std::uint64_t>(number(file, 84, 4, false), file.size()));
      const Bytes head = part(jpeg, 0, 12);
      const Bytes block = begins(part(head, 6, 6), std::string_view("Exif\0\0", 6)) ? part(jpeg, 12, number(head, 4, 2, false) - 8) : Bytes{};
      return Tiff::of(block) ? text(block) : std::string();
    }
    if (begins(file.subspan(4), "ftypcrx ")) {
      return joinedExif(canonBox(file, "CMT1", 0), canonBox(file, "CMT2", 0), canonBox(file, "CMT4", 0));
    }
    // Olympus and Panasonic give TIFF a number of their own.
    if (!Tiff::of(file) || (begins(file, "MM") && file[3] != 0x2A && !begins(file.subspan(2), "OR"))) {
      return {};
    }
    std::string out = text(file);
    put(out, 2, 2, 42, out[0] == 'I');
    return out;
  }

} // namespace raw_preview
