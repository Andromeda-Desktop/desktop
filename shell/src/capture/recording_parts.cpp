#include "capture/recording_parts.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>

namespace {

  using Bytes = std::span<std::uint8_t>;

  constexpr std::size_t kHeader = 8;
  constexpr std::size_t kFullHeader = 12; // with version and flags

  // Flags of a track's part (tfhd) and of a run of samples in it (trun).
  constexpr std::uint32_t kBaseOffset = 0x1;
  constexpr std::uint32_t kDescription = 0x2;
  constexpr std::uint32_t kAllLength = 0x8;
  constexpr std::uint32_t kAllSize = 0x10;
  constexpr std::uint32_t kAllFlags = 0x20;
  constexpr std::uint32_t kRunOffset = 0x1;
  constexpr std::uint32_t kRunFirstFlags = 0x4;
  constexpr std::uint32_t kEachLength = 0x100;
  constexpr std::uint32_t kEachSize = 0x200;
  constexpr std::uint32_t kEachFlags = 0x400;
  constexpr std::uint32_t kEachShift = 0x800;

  // Sample flags as mp4mux writes them.
  constexpr std::uint32_t kStandsAlone = 0xc0;
  constexpr std::uint32_t kNeedsOthers = 0x100c0;

  std::uint32_t get(Bytes bytes, std::size_t at) {
    return at + 4 > bytes.size() ? 0U
                                 : (std::uint32_t{bytes[at]} << 24U)
            | (std::uint32_t{bytes[at + 1]} << 16U)
            | (std::uint32_t{bytes[at + 2]} << 8U)
            | std::uint32_t{bytes[at + 3]};
  }
  void put(Bytes bytes, std::size_t at, std::uint32_t value) {
    if (at + 4 <= bytes.size()) {
      for (std::size_t i = 0; i < 4; ++i) {
        bytes[at + i] = static_cast<std::uint8_t>(value >> (24U - 8U * i));
      }
    }
  }
  // Version and flags share four bytes; the version is 0 or 1.
  std::uint32_t flagsOf(Bytes box) { return get(box, kHeader) & 0xFFFFFFU; }
  void setFlags(Bytes box, std::uint32_t flags) { put(box, kHeader, (get(box, kHeader) & 0xFF000000U) | flags); }

  bool is(Bytes box, std::string_view type) {
    return box.size() >= kHeader && std::ranges::equal(box.subspan(4, 4), type);
  }

  // Calls `each` with every box in `content`, its header included.
  template <class F> void boxes(Bytes content, F&& each) {
    while (content.size() >= kHeader) {
      const std::size_t size = get(content, 0);
      if (size < kHeader || size > content.size()) {
        return;
      }
      each(content.first(size));
      content = content.subspan(size);
    }
  }
  Bytes child(Bytes box, std::string_view type) {
    Bytes found;
    boxes(box.subspan(std::min(kHeader, box.size())), [&](Bytes inner) {
      if (found.empty() && is(inner, type)) {
        found = inner;
      }
    });
    return found;
  }

  // The length most samples of a track have.
  std::uint32_t usualLength(Bytes stts) {
    std::uint32_t most = 0;
    std::uint32_t length = 0;
    const std::size_t entries = std::min<std::size_t>(get(stts, kFullHeader), stts.size() / 8);
    for (std::size_t i = 0; i < entries; ++i) {
      const std::size_t at = kFullHeader + 4 + i * 8;
      if (get(stts, at) > most) {
        most = get(stts, at);
        length = get(stts, at + 4);
      }
    }
    return length;
  }

} // namespace

void RecordingParts::complete(std::span<std::uint8_t> written) {
  boxes(written, [this](Bytes box) {
    if (is(box, "moov")) {
      header(box);
    } else if (is(box, "moof")) {
      boxes(box.subspan(kHeader), [this](Bytes inner) {
        if (is(inner, "traf")) {
          part(inner);
        }
      });
    }
  });
}

// Writes down for each track what a sample is and how long it lasts when a part does not say.
void RecordingParts::header(Bytes moov) {
  m_tracks.clear();
  boxes(moov.subspan(kHeader), [&](Bytes trak) {
    if (!is(trak, "trak")) {
      return;
    }
    const Bytes tkhd = child(trak, "tkhd");
    const Bytes mdia = child(trak, "mdia");
    if (tkhd.size() <= kFullHeader || mdia.empty()) {
      return;
    }
    // Two dates come before the number, twice as long in version 1.
    const std::uint32_t id = get(tkhd, kFullHeader + (tkhd[kHeader] == 1 ? 16 : 8));
    const Bytes handler = child(mdia, "hdlr");
    const bool pictures = handler.size() >= kFullHeader + 8
        && std::ranges::equal(handler.subspan(kFullHeader + 4, 4), std::string_view("vide"));
    const std::uint32_t flags = pictures ? kNeedsOthers : kStandsAlone;
    const std::uint32_t length = usualLength(child(child(child(mdia, "minf"), "stbl"), "stts"));

    boxes(child(moov, "mvex").subspan(child(moov, "mvex").empty() ? 0 : kHeader), [&](Bytes trex) {
      if (is(trex, "trex") && get(trex, kFullHeader) == id) {
        put(trex, kFullHeader + 8, length);
        put(trex, kFullHeader + 16, flags);
        m_tracks.push_back({.id = id, .flags = flags});
      }
    });
  });
}

void RecordingParts::part(Bytes traf) const {
  const Bytes tfhd = child(traf, "tfhd");
  if (tfhd.empty() || (flagsOf(tfhd) & kAllSize) != 0) {
    return;
  }
  const std::uint32_t id = get(tfhd, kFullHeader);
  const auto track = std::ranges::find(m_tracks, id, &Track::id);
  if (track == m_tracks.end()) {
    return;
  }

  // What mp4mux left out is what the first sample of the part has.
  std::optional<std::uint32_t> size;
  bool first = true;
  boxes(traf.subspan(kHeader), [&](Bytes trun) {
    if (!is(trun, "trun")) {
      return;
    }
    const std::uint32_t flags = flagsOf(trun);
    const std::size_t sample = kFullHeader
        + 4
        + ((flags & kRunOffset) != 0 ? 4 : 0)
        + ((flags & kRunFirstFlags) != 0 ? 4 : 0)
        + ((flags & kEachLength) != 0 ? 4 : 0);
    if (std::exchange(first, false)) {
      if ((flags & kEachSize) != 0) {
        size = get(trun, sample);
      }
      return;
    }
    if (!size.has_value() || (flags & kEachSize) != 0) {
      return;
    }
    const std::uint32_t common = flagsOf(tfhd);
    if ((flags & kEachFlags) != 0 && get(trun, kFullHeader) == 1 && (flags & kEachShift) == 0) {
      // The place of the sample's flags takes its size; the flags are the usual ones.
      if (get(trun, sample) == track->flags) {
        setFlags(trun, (flags & ~kEachFlags) | kEachSize);
        put(trun, sample, *size);
      }
    } else if ((common & kAllFlags) != 0) {
      const std::size_t at = kFullHeader
          + 4
          + ((common & kBaseOffset) != 0 ? 8 : 0)
          + ((common & kDescription) != 0 ? 4 : 0)
          + ((common & kAllLength) != 0 ? 4 : 0);
      if (get(tfhd, at) == track->flags) {
        setFlags(tfhd, (common & ~kAllFlags) | kAllSize);
        put(tfhd, at, *size);
      }
    }
  });
}
