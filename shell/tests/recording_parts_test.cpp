// Builds the index of a part as mp4mux of GStreamer 1.28 does, with random runs of samples, and reads it back by the
// rules of ISO 14496-12: after the repair every sample must have its place, size and length.
#include "capture/recording_parts.h"

#include <algorithm>
#include <cstdint>
#include <print>
#include <random>
#include <span>
#include <string_view>
#include <vector>

namespace {

  using Data = std::vector<std::uint8_t>;

  int g_failures = 0;

  void check(bool ok, std::string_view what) {
    if (!ok && ++g_failures < 20) {
      std::println(stderr, "FAIL: {}", what);
    }
  }

  void add(Data& out, std::initializer_list<std::uint32_t> values) {
    for (const std::uint32_t value : values) {
      for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift)));
      }
    }
  }
  Data box(std::string_view type, const std::vector<Data>& content) {
    Data out(4);
    out.insert(out.end(), type.begin(), type.end());
    for (const Data& part : content) {
      out.insert(out.end(), part.begin(), part.end());
    }
    Data size;
    add(size, {static_cast<std::uint32_t>(out.size())});
    std::ranges::copy(size, out.begin());
    return out;
  }

  struct Sample {
    std::uint64_t at = 0; // in the file
    std::uint32_t size = 0;
    std::uint32_t length = 0;
    std::uint32_t flags = 0;
    bool operator==(const Sample&) const = default;
  };

  // atom_traf_add_samples() of gst-plugins-good 1.28.2, atoms.c.
  struct Track {
    struct Run {
      std::uint32_t flags = 1;
      std::uint32_t offset = 0;
      std::uint32_t firstFlags = 0;
      std::vector<Sample> samples;
    };
    std::uint32_t flags = 0;
    Sample common;
    std::vector<Run> runs;

    void put(const Sample& sample, std::uint32_t offset, bool follows) {
      if (runs.empty()) {
        flags = 0x38;
        common = sample;
      }
      const bool appended = follows && !runs.empty();
      if (!appended) {
        runs.push_back({.offset = offset, .firstFlags = sample.flags, .samples = {}});
      }
      Run& run = runs.back();
      if (common.length != sample.length || appended) {
        flags &= ~0x8U;
        std::ranges::for_each(runs, [](Run& r) { r.flags |= 0x100; });
      }
      if (common.size != sample.size || appended) {
        flags &= ~0x10U;
        std::ranges::for_each(runs, [](Run& r) { r.flags |= 0x200; });
      }
      if (common.flags != sample.flags || appended) {
        if (run.samples.size() == 1) {
          common.flags = sample.flags;
          run.flags |= 0x4;
        } else {
          flags &= ~0x20U;
          run.flags = (run.flags | 0x400) & ~0x4U;
        }
      }
      run.samples.push_back(sample);
    }

    [[nodiscard]] Data write(std::uint32_t id, std::uint64_t base) const {
      Data tfhd;
      add(tfhd, {flags | 0x1, id, static_cast<std::uint32_t>(base >> 32U), static_cast<std::uint32_t>(base)});
      if ((flags & 0x8) != 0) {
        add(tfhd, {common.length});
      }
      if ((flags & 0x10) != 0) {
        add(tfhd, {common.size});
      }
      if ((flags & 0x20) != 0) {
        add(tfhd, {common.flags});
      }
      Data tfdt;
      add(tfdt, {0, 3000});
      std::vector<Data> content{box("tfhd", {tfhd}), box("tfdt", {tfdt})};
      for (const Run& run : runs) {
        Data trun;
        add(trun, {run.flags, static_cast<std::uint32_t>(run.samples.size()), run.offset});
        if ((run.flags & 0x4) != 0) {
          add(trun, {run.firstFlags});
        }
        for (const Sample& sample : run.samples) {
          if ((run.flags & 0x100) != 0) {
            add(trun, {sample.length});
          }
          if ((run.flags & 0x200) != 0) {
            add(trun, {sample.size});
          }
          if ((run.flags & 0x400) != 0) {
            add(trun, {sample.flags});
          }
        }
        content.push_back(box("trun", {trun}));
      }
      return box("traf", content);
    }
  };

  // ---- a reader of its own -----------------------------------------------------------------------------------------

  class Reader {
  public:
    explicit Reader(std::span<const std::uint8_t> bytes) : m_bytes(bytes) {}
    std::uint32_t next() {
      std::uint32_t value = 0;
      for (int i = 0; i < 4; ++i) {
        value = (value << 8U) | (m_at < m_bytes.size() ? m_bytes[m_at] : 0U);
        ++m_at;
      }
      return value;
    }
    [[nodiscard]] bool inside() const { return m_at <= m_bytes.size(); }

  private:
    std::span<const std::uint8_t> m_bytes;
    std::size_t m_at = 0;
  };
  template <class F> void each(std::span<const std::uint8_t> content, F&& f) {
    while (content.size() >= 8) {
      const std::size_t size = Reader(content).next();
      f(std::string_view(reinterpret_cast<const char*>(content.data()) + 4, 4), content.subspan(8, size - 8));
      content = content.subspan(size);
    }
  }

  std::vector<std::vector<Sample>> read(const Data& moof, std::uint64_t position) {
    std::vector<std::vector<Sample>> tracks;
    each(std::span(moof).subspan(8), [&](std::string_view type, std::span<const std::uint8_t> traf) {
      if (type != "traf") {
        return;
      }
      std::uint64_t base = 0;
      Sample common; // trex: mp4mux writes zeros
      auto& samples = tracks.emplace_back();
      each(traf, [&](std::string_view inner, std::span<const std::uint8_t> content) {
        Reader in(content);
        const std::uint32_t flags = in.next() & 0xFFFFFFU;
        if (inner == "tfhd") {
          in.next();
          base = (flags & 0x20000) != 0 ? position : 0;
          if ((flags & 0x1) != 0) {
            const std::uint64_t high = in.next();
            base = (high << 32U) | in.next();
          }
          if ((flags & 0x2) != 0) {
            check(in.next() == 1, "the only sample description");
          }
          common.length = (flags & 0x8) != 0 ? in.next() : 0;
          common.size = (flags & 0x10) != 0 ? in.next() : 0;
          common.flags = (flags & 0x20) != 0 ? in.next() : 0;
          check(in.inside(), "the head has room for its fields");
        } else if (inner == "trun") {
          const std::uint32_t count = in.next();
          std::uint64_t at = base + static_cast<std::uint64_t>(static_cast<std::int32_t>(in.next()));
          const std::uint32_t firstFlags = (flags & 0x4) != 0 ? in.next() : 0;
          for (std::uint32_t i = 0; i < count; ++i) {
            Sample sample = common;
            sample.at = at;
            sample.length = (flags & 0x100) != 0 ? in.next() : sample.length;
            sample.size = (flags & 0x200) != 0 ? in.next() : sample.size;
            sample.flags =
                (flags & 0x400) != 0 ? in.next() : (i == 0 && (flags & 0x4) != 0 ? firstFlags : common.flags);
            at += sample.size;
            samples.push_back(sample);
          }
          check(in.inside(), "a run has room for its fields");
        }
      });
    });
    return tracks;
  }

  // ---- random parts ------------------------------------------------------------------------------------------------

  struct Part {
    Data moof;
    std::uint64_t position = 0;
    std::vector<std::vector<Sample>> samples;
  };

  Part make(std::mt19937& random) {
    const auto below = [&](std::uint32_t n) { return static_cast<std::uint32_t>(random() % n); };
    // Parts far into a long recording as well.
    const std::uint64_t base = below(2) == 0 ? below(1'000'000) : 5'000'000'000ULL + below(1'000'000);
    const std::uint32_t trackCount = 1 + below(2);
    const std::uint32_t sizes = 1 + below(3);
    std::vector<Track> tracks(trackCount);
    Part part;
    part.samples.resize(trackCount);
    std::uint32_t offset = 16;
    std::uint32_t last = trackCount;
    const std::uint32_t count = trackCount + below(40);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t t = i < trackCount ? i : below(trackCount);
      const Sample sample{
          .at = base + offset,
          .size = 161 + 10 * below(sizes),
          .length = t == 1 ? 960 : 100 + below(2),
          .flags = t == 1 || part.samples[t].empty() ? 0xc0U : 0x100c0U,
      };
      tracks[t].put(sample, offset, last == t);
      part.samples[t].push_back(sample);
      last = t;
      offset += sample.size;
    }
    std::vector<Data> content{box("mfhd", {Data(8)})};
    for (std::uint32_t t = 0; t < trackCount; ++t) {
      content.push_back(tracks[t].write(t + 1, base));
    }
    part.moof = box("moof", content);
    part.position = base + offset;
    return part;
  }

  // What a player goes by. The flags say where one can jump to, and mp4mux itself is not exact there.
  bool sameData(const std::vector<std::vector<Sample>>& a, const std::vector<std::vector<Sample>>& b) {
    return std::ranges::equal(a, b, [](const auto& x, const auto& y) {
      return std::ranges::equal(x, y, [](const Sample& s, const Sample& t) {
        return s.at == t.at && s.size == t.size && s.length == t.length;
      });
    });
  }

} // namespace

int main() {
  std::mt19937 random(7);
  int broken = 0;
  for (int i = 0; i < 20000; ++i) {
    Part part = make(random);
    const auto before = read(part.moof, part.position);
    const Data written = part.moof;
    completeRecordingParts(part.moof);
    const auto after = read(part.moof, part.position);
    check(part.moof.size() == written.size(), "nothing moves");
    check(sameData(after, part.samples), "every sample has its place, size and length");
    if (sameData(before, part.samples)) {
      check(part.moof == written, "a part that is whole stays as it is");
    } else {
      ++broken;
      for (std::size_t t = 0; t < before.size() && t < after.size(); ++t) {
        check(
            std::ranges::equal(before[t], after[t], {}, &Sample::flags, &Sample::flags), "the samples keep their flags"
        );
      }
    }
    const Data once = part.moof;
    completeRecordingParts(part.moof);
    check(part.moof == once, "once is enough");
  }
  check(broken > 1000, "the gap that is repaired occurs");

  // Pictures and sound pass through here as well: no bytes may read or write outside.
  for (int i = 0; i < 20000; ++i) {
    Data data = make(random).moof;
    data.resize(random() % (data.size() + 1));
    for (int change = 0; change < i % 5 && !data.empty(); ++change) {
      data[random() % data.size()] = static_cast<std::uint8_t>(random());
    }
    completeRecordingParts(data);
  }

  if (g_failures == 0) {
    std::println("recording parts: all passed, {} of 20000 needed the repair", broken);
  }
  return g_failures == 0 ? 0 : 1;
}
