// The index boxes mp4mux writes for a recording, with the size of a part's last sample missing.
#include "capture/recording_parts.h"

#include <cstdint>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

  using Data = std::vector<std::uint8_t>;

  int g_failures = 0;

  void check(bool ok, std::string_view what) {
    if (!ok) {
      ++g_failures;
      std::println(stderr, "FAIL: {}", what);
    }
  }

  Data words(std::initializer_list<std::uint32_t> values) {
    Data out;
    for (const std::uint32_t value : values) {
      for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift)));
      }
    }
    return out;
  }
  Data box(std::string_view type, std::initializer_list<Data> content) {
    Data body;
    for (const Data& part : content) {
      body.insert(body.end(), part.begin(), part.end());
    }
    Data out = words({static_cast<std::uint32_t>(body.size() + 8)});
    out.insert(out.end(), type.begin(), type.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
  }

  Data track(std::uint32_t id, std::uint32_t handler, Data lengths) {
    return box(
        "trak",
        {box("tkhd", {words({7, 1, 2, id, 0})}),
         box("mdia",
             {box("hdlr", {words({0, 0, handler, 0})}),
              box("minf", {box("stbl", {box("stsd", {words({0, 0})}), box("stts", {std::move(lengths)})})})})}
    );
  }
  Data
  header(std::uint32_t videoLength, std::uint32_t videoFlags, std::uint32_t soundLength, std::uint32_t soundFlags) {
    return box(
        "moov",
        {box("mvhd", {words({0, 0})}), track(1, 0x76696465, words({0, 2, 1, 7, 29, 100})),
         track(2, 0x736f756e, words({0, 3, 1, 680, 48, 960, 1, 961})),
         box("mvex",
             {box("trex", {words({0, 1, 1, videoLength, 0, videoFlags})}),
              box("trex", {words({0, 2, 1, soundLength, 0, soundFlags})})})}
    );
  }

  Data part(Data tfhd, std::initializer_list<Data> runs) {
    Data all;
    for (const Data& run : runs) {
      const Data trun = box("trun", {run});
      all.insert(all.end(), trun.begin(), trun.end());
    }
    return box(
        "moof",
        {box("mfhd", {words({0, 1})}),
         box("traf", {box("tfhd", {std::move(tfhd)}), box("tfdt", {words({0, 3000})}), std::move(all)})}
    );
  }

  Data completed(RecordingParts& parts, Data data) {
    parts.complete(data);
    return data;
  }

} // namespace

int main() {
  RecordingParts parts;

  const Data silence =
      part(words({0x21, 2, 0, 31244, 0xc0}), {words({0x301, 1, 16, 960, 161}), words({0x1, 1, 26040})});
  check(completed(parts, silence) == silence, "nothing changes before the header is known");

  check(
      completed(parts, header(0, 0, 0, 0)) == header(100, 0x100c0, 960, 0xc0),
      "the header says how long a sample is and whether it stands alone"
  );
  check(completed(parts, header(100, 0x100c0, 960, 0xc0)) == header(100, 0x100c0, 960, 0xc0), "once is enough");

  // The case ffmpeg refuses.
  check(
      completed(parts, silence)
          == part(words({0x11, 2, 0, 31244, 161}), {words({0x301, 1, 16, 960, 161}), words({0x1, 1, 26040})}),
      "the last sample gets the size of the first"
  );
  check(
      completed(parts, part(words({0x29, 1, 0, 9, 100, 0x100c0}), {words({0x201, 1, 16, 30}), words({0x1, 1, 50})}))
          == part(words({0x19, 1, 0, 9, 100, 30}), {words({0x201, 1, 16, 30}), words({0x1, 1, 50})}),
      "also behind a length for all"
  );
  check(
      completed(
          parts, part(words({0x9, 1, 0, 9, 100}), {words({0x601, 1, 16, 30, 0xc0}), words({0x401, 1, 50, 0x100c0})})
      ) == part(words({0x9, 1, 0, 9, 100}), {words({0x601, 1, 16, 30, 0xc0}), words({0x201, 1, 50, 30})}),
      "or in place of its own flags"
  );

  // Complete ones stay.
  for (const Data& whole : {
           part(words({0x39, 2, 0, 9, 960, 161, 0xc0}), {words({0x1, 1, 16}), words({0x1, 1, 50})}),
           part(words({0x21, 2, 0, 9, 0xc0}), {words({0x301, 1, 16, 960, 161}), words({0x301, 1, 50, 960, 80})}),
           part(words({0x21, 1, 0, 9, 0xc0}), {words({0x301, 1, 16, 100, 161}), words({0x1, 1, 50})}), // not its flags
           part(words({0x21, 3, 0, 9, 0xc0}), {words({0x301, 1, 16, 100, 161}), words({0x1, 1, 50})}), // no such track
           box("mdat", {silence}),
       }) {
    check(completed(parts, whole) == whole, "a part that needs nothing stays as it is");
  }

  // Pictures and sound pass through here as well: no bytes may read or write outside.
  std::mt19937 random(7);
  for (int i = 0; i < 20000; ++i) {
    Data data = i % 2 == 0 ? silence : header(0, 0, 0, 0);
    data.resize(random() % (data.size() + 1));
    for (int change = 0; change < i % 5 && !data.empty(); ++change) {
      data[random() % data.size()] = static_cast<std::uint8_t>(random());
    }
    parts.complete(data);
  }

  if (g_failures == 0) {
    std::println("recording parts: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
