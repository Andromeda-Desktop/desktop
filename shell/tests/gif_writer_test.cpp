// Writes animations and reads them back with a small GIF reader of its own: every picture, its time, and the size.
#include "capture/gif_writer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}", what);
      }
    }
  }

  using Bytes = std::vector<std::uint8_t>;

  struct Shown {
    Bytes rgba;
    int hundredths = 0;
    int storedPixels = 0;
  };
  struct Animation {
    int width = 0;
    int height = 0;
    bool loops = false;
    std::vector<Shown> pictures;
  };

  // As the GIF89a specification says it; nothing for a file that breaks it.
  class Reader {
  public:
    explicit Reader(const Bytes& file) : m_file(file) {}

    std::optional<Animation> read() {
      Animation out;
      if (m_file.size() < 13 || std::memcmp(m_file.data(), "GIF89a", 6) != 0) {
        return std::nullopt;
      }
      m_at = 6;
      out.width = u16();
      out.height = u16();
      const int packed = u8();
      m_at += 2;
      if ((packed & 0x80) != 0) {
        return std::nullopt;
      }
      Bytes canvas(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4U, 0);
      int delay = 0;
      int clear = -1;
      while (m_at < m_file.size()) {
        switch (u8()) {
        case 0x3B:
          return m_at == m_file.size() ? std::optional(out) : std::nullopt;
        case 0x21: {
          const int label = u8();
          const Bytes data = blocks();
          if (label == 0xF9) {
            if (data.size() != 4 || ((data[0] >> 2) & 7) != 1) {
              return std::nullopt;
            }
            delay = data[1] | (data[2] << 8);
            clear = (data[0] & 1) != 0 ? data[3] : -1;
          } else if (label == 0xFF) {
            out.loops = data.size() == 14 && std::memcmp(data.data(), "NETSCAPE2.0", 11) == 0;
          }
          break;
        }
        case 0x2C: {
          const int left = u16();
          const int top = u16();
          const int width = u16();
          const int height = u16();
          const int flags = u8();
          if ((flags & 0x80) == 0 || left + width > out.width || top + height > out.height) {
            return std::nullopt;
          }
          const std::size_t colors = std::size_t{2} << (flags & 7);
          const std::size_t palette = m_at;
          m_at += colors * 3;
          const auto pixels = unpack(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
          if (!pixels.has_value()) {
            return std::nullopt;
          }
          for (std::size_t i = 0; i < pixels->size(); ++i) {
            const int color = (*pixels)[i];
            if (color == clear) {
              continue;
            }
            if (static_cast<std::size_t>(color) >= colors) {
              return std::nullopt;
            }
            const std::size_t x = static_cast<std::size_t>(left) + (i % static_cast<std::size_t>(width));
            const std::size_t y = static_cast<std::size_t>(top) + (i / static_cast<std::size_t>(width));
            const std::size_t to = ((y * static_cast<std::size_t>(out.width)) + x) * 4U;
            for (std::size_t c = 0; c < 3; ++c) {
              canvas[to + c] = m_file[palette + (static_cast<std::size_t>(color) * 3U) + c];
            }
            canvas[to + 3] = 255;
          }
          out.pictures.push_back({.rgba = canvas, .hundredths = delay, .storedPixels = width * height});
          break;
        }
        default:
          return std::nullopt;
        }
      }
      return std::nullopt;
    }

  private:
    int u8() { return m_at < m_file.size() ? m_file[m_at++] : 0; }
    int u16() {
      const int low = u8();
      return low | (u8() << 8);
    }
    Bytes blocks() {
      Bytes out;
      while (const int size = u8()) {
        for (int i = 0; i < size; ++i) {
          out.push_back(static_cast<std::uint8_t>(u8()));
        }
      }
      return out;
    }

    std::optional<Bytes> unpack(std::size_t count) {
      const int bits = u8();
      if (bits < 2 || bits > 8) {
        return std::nullopt;
      }
      const Bytes data = blocks();
      const int clear = 1 << bits;
      std::vector<Bytes> codes;
      const auto restart = [&] {
        codes.assign(static_cast<std::size_t>(clear) + 2, {});
        for (int i = 0; i < clear; ++i) {
          codes[static_cast<std::size_t>(i)] = {static_cast<std::uint8_t>(i)};
        }
      };
      restart();
      int width = bits + 1;
      std::size_t bit = 0;
      Bytes out;
      Bytes last;
      while (true) {
        if (bit + static_cast<std::size_t>(width) > data.size() * 8) {
          return std::nullopt;
        }
        std::size_t code = 0;
        for (int i = 0; i < width; ++i, ++bit) {
          code |= static_cast<std::size_t>((data[bit / 8] >> (bit % 8)) & 1) << i;
        }
        if (code == static_cast<std::size_t>(clear)) {
          restart();
          width = bits + 1;
          last.clear();
          continue;
        }
        if (code == static_cast<std::size_t>(clear) + 1) {
          // Nothing but the padding of the last byte may follow.
          return out.size() == count && data.size() * 8 - bit < 8 ? std::optional(out) : std::nullopt;
        }
        Bytes text;
        if (code < codes.size()) {
          text = codes[code];
        } else if (code == codes.size() && !last.empty()) {
          text = last;
          text.push_back(last.front());
        } else {
          return std::nullopt;
        }
        out.insert(out.end(), text.begin(), text.end());
        if (!last.empty() && codes.size() < 4096) {
          last.push_back(text.front());
          codes.push_back(last);
          if (codes.size() == (std::size_t{1} << width) && width < 12) {
            ++width;
          }
        }
        last = std::move(text);
      }
    }

    const Bytes& m_file;
    std::size_t m_at = 0;
  };

  struct Picture {
    int width;
    int height;
    Bytes rgba;
    Picture(int w, int h, std::array<int, 3> color = {255, 255, 255})
        : width(w), height(h), rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U, 255) {
      fill(0, 0, w, h, color);
    }
    void set(int x, int y, std::array<int, 3> color) {
      const std::size_t at =
          ((static_cast<std::size_t>(y) * static_cast<std::size_t>(width)) + static_cast<std::size_t>(x)) * 4U;
      for (std::size_t c = 0; c < 3; ++c) {
        rgba[at + c] = static_cast<std::uint8_t>(color[c]);
      }
    }
    void fill(int x, int y, int w, int h, std::array<int, 3> color) {
      for (int row = y; row < y + h; ++row) {
        for (int column = x; column < x + w; ++column) {
          set(column, row, color);
        }
      }
    }
  };

  struct File {
    Bytes bytes;
    GifWriter::Sink sink() {
      return [this](std::span<const std::uint8_t> next) {
        bytes.insert(bytes.end(), next.begin(), next.end());
        return true;
      };
    }
  };

  // Set GIF_OUT to a folder to look at the files.
  Animation readBack(const std::string& name, const File& file) {
    if (const char* folder = std::getenv("GIF_OUT"); folder != nullptr) {
      std::ofstream(std::string(folder) + "/" + name + ".gif", std::ios::binary)
          .write(reinterpret_cast<const char*>(file.bytes.data()), static_cast<std::streamsize>(file.bytes.size()));
    }
    auto animation = Reader(file.bytes).read();
    check(animation.has_value(), name + ": the file keeps to the format");
    return animation.value_or(Animation{});
  }

  // A window's worth of flat colors: every pixel must come back as it was.
  void testExact() {
    Picture picture(320, 200, {246, 245, 244});
    picture.fill(20, 20, 280, 30, {53, 132, 228});
    File file;
    GifWriter writer(320, 200, file.sink());
    std::vector<Bytes> added;
    for (int i = 0; i < 12; ++i) {
      picture.fill(30 + (i * 15), 80, 12, 40, {i * 20, 255 - (i * 20), 90});
      check(writer.add(picture.rgba, i * 100ms), "a picture is taken");
      added.push_back(picture.rgba);
    }
    check(writer.finish(1200ms), "it ends");
    const Animation back = readBack("exact", file);
    check(back.width == 320 && back.height == 200 && back.loops, "its size, and it starts again");
    check(back.pictures.size() == added.size(), std::format("twelve pictures, not {}", back.pictures.size()));
    for (std::size_t i = 0; i < std::min(added.size(), back.pictures.size()); ++i) {
      check(back.pictures[i].rgba == added[i], std::format("picture {} is the same", i));
      check(back.pictures[i].hundredths == 10, "each a tenth of a second");
      check(i == 0 || back.pictures[i].storedPixels == 12 * 40, "only what changed is stored");
    }
  }

  void testTimes() {
    Picture a(8, 8, {0, 0, 0});
    Picture b(8, 8, {255, 0, 0});
    File file;
    GifWriter writer(8, 8, file.sink());
    // 60 pictures a second for a minute: rounding must not add up.
    int added = 0;
    for (int i = 0; i < 3600; ++i) {
      added += writer.add((i / 3) % 2 == 0 ? a.rgba : b.rgba, 5s + std::chrono::nanoseconds(i * 16'666'667LL)) ? 1 : 0;
    }
    check(added == 3600 && writer.finish(65s), "a minute");
    const Animation minute = readBack("times", file);
    int total = 0;
    for (const Shown& shown : minute.pictures) {
      total += shown.hundredths;
      check(shown.hundredths >= 2, "none is shorter than viewers can show");
    }
    check(minute.pictures.size() == 1200, std::format("equal pictures are one, {}", minute.pictures.size()));
    check(total == 6000, std::format("a minute is a minute, {} hundredths", total));

    File still;
    GifWriter patient(8, 8, still.sink());
    check(patient.add(a.rgba, 0s) && patient.finish(1500s), "a picture shown for 25 minutes");
    const Animation long_ = readBack("still", still);
    total = 0;
    for (const Shown& shown : long_.pictures) {
      total += shown.hundredths;
      check(shown.rgba == a.rgba, "it stays the same");
    }
    check(total == 150000, "for 25 minutes");

    File close;
    GifWriter quick(8, 8, close.sink());
    check(quick.add(a.rgba, 0ms) && quick.add(b.rgba, 5ms) && quick.add(a.rgba, 9ms) && quick.finish(500ms), "a burst");
    const Animation burst = readBack("burst", close);
    check(burst.pictures.size() == 1 && burst.pictures[0].rgba == a.rgba, "the last of a burst is shown");
  }

  // Noise and gradients: more than 255 colors.
  void testManyColors() {
    std::mt19937 random(3);
    Picture picture(400, 300, {30, 30, 34});
    for (int y = 0; y < 220; ++y) {
      for (int x = 0; x < 400; ++x) {
        picture.set(x, y, {(x * 255) / 400, (y * 255) / 220, 128 + static_cast<int>(random() % 20U)});
      }
    }
    File file;
    GifWriter writer(400, 300, file.sink());
    check(writer.add(picture.rgba, 0s), "taken");
    picture.fill(100, 250, 50, 20, {200, 40, 40});
    check(writer.add(picture.rgba, 1s) && writer.finish(2s), "ends");
    const Animation back = readBack("many", file);
    check(back.pictures.size() == 2, "two pictures");
    if (back.pictures.size() != 2) {
      return;
    }
    double squares = 0.0;
    int most = 0;
    for (std::size_t i = 0; i < 400U * 220U * 4U; ++i) {
      if (i % 4 != 3) {
        const int off = std::abs(back.pictures[0].rgba[i] - picture.rgba[i]);
        squares += off * off;
        most = std::max(most, off);
      }
    }
    const double off = std::sqrt(squares / (400.0 * 220.0 * 3.0));
    std::println("many colors: {:.1f} of 255 off on average, {} at most", off, most);
    check(off < 12.0, "close to the picture");
    const std::size_t flat = ((280U * 400U) + 10U) * 4U;
    check(back.pictures[0].rgba[flat] == 30 && back.pictures[0].rgba[flat + 2] == 34, "an even area keeps its color");
    check(back.pictures[1].storedPixels == 50 * 20, "the still gradient is not stored again");
  }

  void testRandom() {
    for (unsigned seed = 0; seed < 150; ++seed) {
      std::mt19937 random(seed);
      const auto upTo = [&](int most) { return 1 + static_cast<int>(random() % static_cast<unsigned>(most)); };
      const int width = upTo(90);
      const int height = upTo(60);
      const int colors = upTo(255);
      Picture picture(width, height, {0, 0, 0});
      File file;
      GifWriter writer(width, height, file.sink());
      std::vector<Bytes> added;
      for (int i = 0; i < 6; ++i) {
        for (int n = upTo(width * height); n > 0; --n) {
          const int c = upTo(colors) - 1;
          picture.set(upTo(width) - 1, upTo(height) - 1, {c, (c * 7) % 256, (c * 13) % 256});
        }
        check(writer.add(picture.rgba, i * 40ms), "taken");
        if (added.empty() || added.back() != picture.rgba) {
          added.push_back(picture.rgba);
        }
      }
      check(writer.finish(240ms), "ends");
      const Animation back = readBack("random", file);
      check(back.pictures.size() == added.size(), std::format("seed {}: as many pictures", seed));
      for (std::size_t i = 0; i < std::min(added.size(), back.pictures.size()); ++i) {
        check(back.pictures[i].rgba == added[i], std::format("seed {}: picture {} is the same", seed, i));
      }
    }
  }

  void testRefusals() {
    File file;
    Picture picture(10, 10);
    check(!GifWriter(0, 10, file.sink()).add({}, 0s), "no width");
    check(!GifWriter(70000, 1, file.sink()).add(Bytes(280000), 0s), "wider than GIF can say");
    check(!GifWriter(10, 10, file.sink()).add(std::span(picture.rgba).first(399), 0s), "a byte short");
    check(!GifWriter(10, 10, file.sink()).finish(1s), "no picture at all");
    check(file.bytes.empty(), "nothing is written for them");

    int calls = 0;
    GifWriter full(10, 10, [&](std::span<const std::uint8_t>) { return ++calls < 2; });
    Picture other(10, 10, {0, 0, 0});
    bool ok = true;
    for (int i = 0; i < 10; ++i) {
      ok = full.add(i % 2 == 0 ? picture.rgba : other.rgba, i * 100ms) && ok;
    }
    check(!ok && !full.finish(1s) && calls == 2, "a full disk ends it at once");
  }

} // namespace

int main() {
  testExact();
  testTimes();
  testManyColors();
  testRandom();
  testRefusals();
  if (g_failures == 0) {
    std::println("GIF writer: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
