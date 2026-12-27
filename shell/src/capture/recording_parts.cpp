#include "capture/recording_parts.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace {

  using Bytes = std::span<std::uint8_t>;

  constexpr std::size_t kHeader = 8;
  constexpr std::size_t kFullHeader = 12; // with version and flags

  // Flags of a track's part (tfhd): the fields that follow its number, in this order.
  constexpr std::uint32_t kBase = 0x1; // where the part's data begins, 8 bytes
  constexpr std::uint32_t kDescription = 0x2;
  constexpr std::uint32_t kAllLength = 0x8;
  constexpr std::uint32_t kAllSize = 0x10;
  constexpr std::uint32_t kAllFlags = 0x20;
  // The data is counted from the index itself instead of from kBase.
  constexpr std::uint32_t kBaseIsIndex = 0x20000;
  // Flags of a run of samples in it (trun): two fields for the run, then those of each sample.
  constexpr std::uint32_t kRunOffset = 0x1;
  constexpr std::uint32_t kRunFirstFlags = 0x4;
  constexpr std::uint32_t kEachLength = 0x100;
  constexpr std::uint32_t kEachSize = 0x200;
  constexpr std::uint32_t kEachFlags = 0x400;
  constexpr std::uint32_t kEachShift = 0x800;

  std::uint32_t get(Bytes bytes, std::size_t at) {
    if (at + 4 > bytes.size()) {
      return 0;
    }
    return (std::uint32_t{bytes[at]} << 24U)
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
  // Version and flags share four bytes.
  std::uint32_t flagsOf(Bytes box) { return get(box, kHeader) & 0xFFFFFFU; }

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

  struct Track {
    Bytes head; // tfhd
    std::vector<Bytes> runs;
    // What the head says for every sample, or what the first sample has: mp4mux leaves out what equals that.
    std::optional<std::uint32_t> length;
    std::optional<std::uint32_t> size;
    // A sample's length or size is written nowhere.
    bool incomplete = false;
  };

  std::size_t bytesPerSample(std::uint32_t flags) {
    std::size_t bytes = 0;
    for (const std::uint32_t field : {kEachLength, kEachSize, kEachFlags, kEachShift}) {
      bytes += (flags & field) != 0 ? 4 : 0;
    }
    return bytes;
  }
  std::size_t firstSample(std::uint32_t flags) {
    return kFullHeader + 4 + ((flags & kRunOffset) != 0 ? 4 : 0) + ((flags & kRunFirstFlags) != 0 ? 4 : 0);
  }

  Track read(Bytes traf) {
    Track track;
    boxes(traf.subspan(kHeader), [&](Bytes box) {
      if (is(box, "tfhd") && box.size() > kFullHeader) {
        track.head = box;
      } else if (is(box, "trun") && box.size() >= kFullHeader + 4) {
        track.runs.push_back(box);
      }
    });
    if (track.head.empty() || track.runs.empty()) {
      return track;
    }
    const std::uint32_t common = flagsOf(track.head);
    std::size_t at = kFullHeader + 4 + ((common & kBase) != 0 ? 8 : 0) + ((common & kDescription) != 0 ? 4 : 0);
    if ((common & kAllLength) != 0) {
      track.length = get(track.head, at);
      at += 4;
    }
    if ((common & kAllSize) != 0) {
      track.size = get(track.head, at);
    }
    for (const Bytes run : track.runs) {
      const std::uint32_t flags = flagsOf(run);
      track.incomplete = track.incomplete
          || (common & kAllLength) + (flags & kEachLength) == 0
          || (common & kAllSize) + (flags & kEachSize) == 0;
    }
    const std::uint32_t flags = flagsOf(track.runs.front());
    std::size_t field = firstSample(flags);
    if ((flags & kEachLength) != 0) {
      track.length = track.length.value_or(get(track.runs.front(), field));
      field += 4;
    }
    if ((flags & kEachSize) != 0) {
      track.size = track.size.value_or(get(track.runs.front(), field));
    }
    return track;
  }

  // Where the last sample's data ends, counted from the base.
  std::optional<std::int64_t> endOf(const Track& track) {
    std::int64_t end = 0;
    for (const Bytes run : track.runs) {
      const std::uint32_t flags = flagsOf(run);
      const std::size_t samples = get(run, kFullHeader);
      const std::size_t step = bytesPerSample(flags);
      if ((flags & kRunOffset) == 0 || firstSample(flags) + samples * step != run.size()) {
        return std::nullopt;
      }
      std::int64_t at = static_cast<std::int32_t>(get(run, kFullHeader + 4));
      if ((flags & kEachSize) == 0) {
        at += static_cast<std::int64_t>(samples) * track.size.value_or(0);
      } else {
        const std::size_t size = firstSample(flags) + ((flags & kEachLength) != 0 ? 4 : 0);
        for (std::size_t i = 0; i < samples; ++i) {
          at += get(run, size + i * step);
        }
      }
      end = std::max(end, at);
    }
    return end;
  }

  // The base takes 8 bytes. Counted from the index instead, they are free for the length and the size of all samples.
  void complete(const Track& track, std::int64_t fromIndex) {
    const std::uint32_t before = flagsOf(track.head);
    auto kept = [&, at = kFullHeader + 4 + 8](std::uint32_t field) mutable {
      std::optional<std::uint32_t> value;
      if ((before & field) != 0) {
        value = get(track.head, at);
        at += 4;
      }
      return value;
    };
    std::optional<std::uint32_t> description = kept(kDescription);
    const bool hadLength = kept(kAllLength).has_value();
    const bool hadSize = kept(kAllSize).has_value();
    const std::optional<std::uint32_t> sampleFlags = kept(kAllFlags);
    if ((hadLength || hadSize) && !description.has_value()) {
      description = 1; // the only one mp4mux writes; it fills the place
    }

    std::uint32_t flags = kBaseIsIndex;
    std::size_t at = kFullHeader + 4;
    const auto write = [&](std::uint32_t field, std::optional<std::uint32_t> value) {
      if (value.has_value()) {
        flags |= field;
        put(track.head, at, *value);
        at += 4;
      }
    };
    write(kDescription, description);
    write(kAllLength, track.length);
    write(kAllSize, track.size);
    write(kAllFlags, sampleFlags);
    put(track.head, kHeader, (get(track.head, kHeader) & 0xFF000000U) | flags);
    for (const Bytes run : track.runs) {
      const auto offset = static_cast<std::int32_t>(get(run, kFullHeader + 4));
      put(run, kFullHeader + 4, static_cast<std::uint32_t>(static_cast<std::int32_t>(offset + fromIndex)));
    }
  }

  void completeIndex(Bytes moof) {
    std::vector<Track> tracks;
    boxes(moof.subspan(kHeader), [&](Bytes box) {
      if (is(box, "traf")) {
        tracks.push_back(read(box));
      }
    });
    if (std::ranges::none_of(tracks, &Track::incomplete)) {
      return;
    }
    // The index comes right after the data that it describes.
    std::int64_t end = 0;
    for (const Track& track : tracks) {
      const auto trackEnd = track.head.empty() ? std::nullopt : endOf(track);
      if (!trackEnd.has_value()
          || (flagsOf(track.head) & kBase) == 0
          || !std::ranges::equal(
              track.head.subspan(kFullHeader + 4, 8), tracks.front().head.subspan(kFullHeader + 4, 8)
          )) {
        return;
      }
      end = std::max(end, *trackEnd);
    }
    for (const Track& track : tracks) {
      if (track.incomplete && track.length.has_value() && track.size.has_value()) {
        complete(track, -end);
      }
    }
  }

} // namespace

void completeRecordingParts(std::span<std::uint8_t> written) {
  boxes(written, [](Bytes box) {
    if (is(box, "moof")) {
      completeIndex(box);
    }
  });
}
