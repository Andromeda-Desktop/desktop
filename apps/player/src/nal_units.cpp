#include "nal_units.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <utility>

namespace nal {

  namespace {
    // Without the 3 that keeps start codes out of a unit.
    Bytes unescaped(View unit) {
      Bytes out;
      out.reserve(unit.size());
      int zeros = 0;
      for (const std::uint8_t byte : unit) {
        if (zeros >= 2 && byte == 3) {
          zeros = 0;
          continue;
        }
        zeros = byte == 0 ? zeros + 1 : 0;
        out.push_back(byte);
      }
      return out;
    }

    Bytes escaped(View unit) {
      Bytes out;
      out.reserve(unit.size() + unit.size() / 100 + 4);
      int zeros = 0;
      for (const std::uint8_t byte : unit) {
        if (zeros >= 2 && byte <= 3) {
          out.push_back(3);
          zeros = 0;
        }
        zeros = byte == 0 ? zeros + 1 : 0;
        out.push_back(byte);
      }
      return out;
    }

    class Reader {
    public:
      explicit Reader(View bytes, std::size_t at = 0) : m_bytes(bytes), m_at(at) {}
      [[nodiscard]] unsigned bits(int count) {
        unsigned out = 0;
        for (int i = 0; i < count; ++i) {
          const std::size_t byte = m_at / 8;
          if (byte >= m_bytes.size()) {
            m_good = false;
            return 0;
          }
          out = out << 1U | (m_bytes[byte] >> (7U - m_at % 8U) & 1U);
          ++m_at;
        }
        return out;
      }
      [[nodiscard]] bool flag() { return bits(1) != 0; }
      void skip(std::size_t count) {
        m_at += count;
        m_good = m_good && m_at <= m_bytes.size() * 8;
      }
      [[nodiscard]] unsigned ue() {
        int zeros = 0;
        while (m_good && !flag()) {
          if (++zeros > 31) {
            m_good = false;
          }
        }
        return m_good ? (1U << static_cast<unsigned>(zeros)) - 1U + bits(zeros) : 0U;
      }
      void golomb() { (void)ue(); }
      [[nodiscard]] std::size_t at() const { return m_at; }
      [[nodiscard]] bool good() const { return m_good; }

    private:
      View m_bytes;
      std::size_t m_at;
      bool m_good = true;
    };

    class Writer {
    public:
      void bits(unsigned value, int count) {
        for (int i = count - 1; i >= 0; --i) {
          if (m_at % 8 == 0) {
            m_bytes.push_back(0);
          }
          m_bytes.back() = static_cast<std::uint8_t>(m_bytes.back() | (value >> static_cast<unsigned>(i) & 1U) << (7U - m_at % 8U));
          ++m_at;
        }
      }
      void ue(unsigned value) {
        const unsigned coded = value + 1;
        int length = 0;
        while (coded >> static_cast<unsigned>(length) > 1U) {
          ++length;
        }
        bits(0, length);
        bits(coded, length + 1);
      }
      void copy(View from, std::size_t begin, std::size_t end) {
        Reader in(from, begin);
        while (in.at() < end) {
          bits(in.bits(1), 1);
        }
      }
      // rbsp_trailing_bits and byte_alignment look the same: a 1, then zeros.
      void align() {
        bits(1, 1);
        while (m_at % 8 != 0) {
          bits(0, 1);
        }
      }
      void bytes(View more) { m_bytes.insert(m_bytes.end(), more.begin(), more.end()); }
      [[nodiscard]] Bytes take() { return std::move(m_bytes); }

    private:
      Bytes m_bytes;
      std::size_t m_at = 0;
    };

    // Where the payload ends: before the last 1.
    std::optional<std::size_t> payloadEnd(View rbsp) {
      std::size_t size = rbsp.size();
      while (size > 0 && rbsp[size - 1] == 0) {
        --size;
      }
      if (size == 0) {
        return std::nullopt;
      }
      unsigned bit = 0;
      while ((rbsp[size - 1] >> bit & 1U) == 0) {
        ++bit;
      }
      return size * 8 - bit - 1;
    }

    constexpr int kVps = 32;
    constexpr int kSps = 33;
    constexpr int kPps = 34;
    constexpr std::size_t kHevcHead = 16; // bits

    // profile_tier_level(1, layers - 1)
    void skipProfile(Reader& in, unsigned layers) {
      in.skip(88 + 8);
      std::array<bool, 8> profile{};
      std::array<bool, 8> level{};
      for (unsigned i = 0; i + 1 < layers; ++i) {
        profile.at(i) = in.flag();
        level.at(i) = in.flag();
      }
      if (layers > 1) {
        in.skip((8 - (layers - 1)) * 2UL);
      }
      for (unsigned i = 0; i + 1 < layers; ++i) {
        in.skip((profile.at(i) ? 88U : 0U) + (level.at(i) ? 8U : 0U));
      }
    }
  } // namespace

  std::vector<View> split(View packet, int lengthSize) {
    std::vector<View> out;
    if (lengthSize > 0) {
      const auto head = static_cast<std::size_t>(lengthSize);
      while (packet.size() > head) {
        std::size_t size = 0;
        for (std::size_t i = 0; i < head; ++i) {
          size = size << 8U | packet[i];
        }
        packet = packet.subspan(head);
        size = std::min(size, packet.size());
        if (size > 0) {
          out.push_back(packet.first(size));
        }
        packet = packet.subspan(size);
      }
      return out;
    }
    const auto next = [&](std::size_t from) {
      for (std::size_t i = from; i + 3 <= packet.size(); ++i) {
        if (packet[i] == 0 && packet[i + 1] == 0 && packet[i + 2] == 1) {
          return i;
        }
      }
      return packet.size();
    };
    for (std::size_t at = next(0); at < packet.size();) {
      const std::size_t begin = at + 3;
      at = next(begin);
      std::size_t end = at;
      while (end > begin && packet[end - 1] == 0) {
        --end; // of the next start code
      }
      if (end > begin) {
        out.push_back(packet.subspan(begin, end - begin));
      }
    }
    return out;
  }

  void append(Bytes& out, View unit) {
    out.insert(out.end(), {0, 0, 0, 1});
    out.insert(out.end(), unit.begin(), unit.end());
  }

  int type(Codec codec, View unit) {
    if (unit.empty()) {
      return -1;
    }
    return codec == Codec::H264 ? unit[0] & 31 : unit[0] >> 1 & 63;
  }

  bool isParameterSet(Codec codec, View unit) {
    const int t = type(codec, unit);
    return codec == Codec::H264 ? t == 7 || t == 8 : t >= kVps && t <= kPps;
  }

  bool isPicture(Codec codec, View unit) {
    const int t = type(codec, unit);
    return codec == Codec::H264 ? t >= 1 && t <= 5 : t >= 0 && t < 32;
  }

  bool startsAnew(Codec codec, View unit) {
    const int t = type(codec, unit);
    return codec == Codec::H264 ? t == 5 : t >= 16 && t <= 21;
  }

  View endOfSequence(Codec codec) {
    static constexpr std::array<std::uint8_t, 1> kH264{10};
    static constexpr std::array<std::uint8_t, 2> kHevc{36 << 1, 1};
    return codec == Codec::H264 ? View(kH264) : View(kHevc);
  }

  std::optional<Configuration> configuration(Codec codec, View extradata) {
    Configuration out;
    if (extradata.size() < 7) {
      return std::nullopt;
    }
    if (extradata[0] == 0) { // start codes; avcC and hvcC begin with their version, 1
      for (const View unit : split(extradata, 0)) {
        if (isParameterSet(codec, unit)) {
          out.sets.emplace_back(unit.begin(), unit.end());
        }
      }
      return out;
    }
    std::size_t at = 0;
    const auto byte = [&]() -> unsigned { return at < extradata.size() ? extradata[at++] : (++at, 0U); };
    const auto units = [&](unsigned count) {
      for (unsigned i = 0; i < count; ++i) {
        const unsigned high = byte();
        const std::size_t size = high << 8U | byte();
        if (at + size > extradata.size()) {
          return false;
        }
        const View unit = extradata.subspan(at, size);
        if (isParameterSet(codec, unit)) {
          out.sets.emplace_back(unit.begin(), unit.end());
        }
        at += size;
      }
      return true;
    };
    if (codec == Codec::H264) {
      out.lengthSize = static_cast<int>(extradata[4] & 3U) + 1;
      at = 5;
      if (!units(byte() & 31U) || !units(byte())) {
        return std::nullopt;
      }
    } else {
      if (extradata.size() < 23) {
        return std::nullopt;
      }
      out.lengthSize = static_cast<int>(extradata[21] & 3U) + 1;
      at = 22;
      for (unsigned arrays = byte(); arrays > 0; --arrays) {
        (void)byte();
        const unsigned high = byte();
        if (!units(high << 8U | byte())) {
          return std::nullopt;
        }
      }
    }
    return out;
  }

  std::optional<unsigned> spsNumber(Codec codec, View unit) {
    const Bytes rbsp = unescaped(unit);
    if (codec == Codec::H264) {
      Reader in(rbsp, 8 + 24);
      const unsigned number = in.ue();
      return in.good() && type(codec, unit) == 7 ? std::optional(number) : std::nullopt;
    }
    Reader in(rbsp, kHevcHead + 4);
    const unsigned layers = in.bits(3) + 1;
    in.skip(1);
    skipProfile(in, layers);
    const unsigned number = in.ue();
    return in.good() && type(codec, unit) == kSps ? std::optional(number) : std::nullopt;
  }

  std::optional<Bytes> HevcRenumber::set(View unit) {
    const Bytes rbsp = unescaped(unit);
    const auto end = payloadEnd(rbsp);
    if (!end.has_value() || rbsp.size() < 4) {
      return std::nullopt;
    }
    Writer out;
    Reader in(rbsp, kHevcHead);
    switch (type(Codec::Hevc, unit)) {
    case kVps:
      in.skip(4);
      out.copy(rbsp, 0, kHevcHead);
      out.bits(m_number, 4);
      out.copy(rbsp, in.at(), *end);
      break;
    case kSps: {
      in.skip(4);
      const unsigned layers = in.bits(3) + 1;
      in.skip(1);
      skipProfile(in, layers);
      out.copy(rbsp, 0, kHevcHead);
      out.bits(m_number, 4);
      out.copy(rbsp, kHevcHead + 4, in.at());
      in.golomb();
      out.ue(m_number);
      out.copy(rbsp, in.at(), *end);
      const unsigned chroma = in.ue();
      m_gray = chroma == 0;
      m_planes = chroma == 3 && in.flag();
      in.golomb(); // width
      in.golomb(); // height
      if (in.flag()) {
        for (int i = 0; i < 4; ++i) {
          in.golomb();
        }
      }
      in.golomb(); // depths
      in.golomb();
      in.golomb(); // bits of the picture order count
      for (unsigned i = in.flag() ? 0 : layers - 1; i < layers; ++i) {
        in.golomb();
        in.golomb();
        in.golomb();
      }
      for (int i = 0; i < 6; ++i) {
        in.golomb(); // block sizes and depths
      }
      if (in.flag()) {
        return std::nullopt; // scaling lists: ours has none
      }
      in.skip(1);
      m_sao = in.flag();
      break;
    }
    case kPps:
      out.copy(rbsp, 0, kHevcHead);
      in.golomb();
      in.golomb();
      out.ue(m_number);
      out.ue(m_number);
      out.copy(rbsp, in.at(), *end);
      in.skip(1); // dependent slice segments: never in a picture's first
      m_outputFlag = in.flag();
      m_extraBits = in.bits(3);
      in.skip(2);
      in.golomb();
      in.golomb();
      in.golomb(); // se: as long as ue
      in.skip(2);
      if (in.flag()) {
        in.golomb();
      }
      in.golomb();
      in.golomb();
      m_chromaOffsets = in.flag();
      in.skip(3);
      m_entryPoints = in.flag(); // tiles
      m_entryPoints = in.flag() || m_entryPoints;
      if (m_entryPoints) {
        return std::nullopt;
      }
      m_acrossSlices = in.flag();
      m_deblockingOverride = false;
      m_deblockingOff = false;
      if (in.flag()) {
        m_deblockingOverride = in.flag();
        m_deblockingOff = in.flag();
        if (!m_deblockingOff) {
          in.golomb();
          in.golomb();
        }
      }
      if (in.flag()) {
        return std::nullopt; // scaling lists
      }
      in.skip(1);
      in.golomb();
      m_extension = in.flag();
      m_known = true;
      break;
    default: return std::nullopt;
    }
    if (!in.good()) {
      return std::nullopt;
    }
    out.align();
    return escaped(out.take());
  }

  std::optional<Bytes> HevcRenumber::picture(View unit) const {
    const int t = type(Codec::Hevc, unit);
    if (!m_known || (t != 19 && t != 20)) {
      return std::nullopt;
    }
    const Bytes rbsp = unescaped(unit);
    Reader in(rbsp, kHevcHead);
    if (!in.flag()) {
      return std::nullopt; // a second slice
    }
    in.skip(1);
    Writer out;
    out.copy(rbsp, 0, in.at());
    in.golomb();
    out.ue(m_number);
    const std::size_t rest = in.at();
    in.skip(m_extraBits);
    if (in.ue() != 2) {
      return std::nullopt; // not a slice that stands alone
    }
    in.skip((m_outputFlag ? 1U : 0U) + (m_planes ? 2U : 0U));
    bool filtered = false;
    if (m_sao) {
      filtered = in.flag();
      if (!m_gray && !m_planes) {
        filtered = in.flag() || filtered;
      }
    }
    in.golomb(); // the quantizer
    if (m_chromaOffsets) {
      in.golomb();
      in.golomb();
    }
    bool deblockingOff = m_deblockingOff;
    if (m_deblockingOverride && in.flag()) {
      deblockingOff = in.flag();
      if (!deblockingOff) {
        in.golomb();
        in.golomb();
      }
    }
    if (m_acrossSlices && (filtered || !deblockingOff)) {
      in.skip(1);
    }
    if (m_extension) {
      const unsigned bytes = in.ue();
      in.skip(bytes * 8UL);
    }
    const std::size_t head = in.at();
    // byte_alignment(): a 1, then zeros. Anything else says that the head was read wrong.
    if (!in.flag()) {
      return std::nullopt;
    }
    while (in.good() && in.at() % 8 != 0) {
      if (in.flag()) {
        return std::nullopt;
      }
    }
    if (!in.good()) {
      return std::nullopt;
    }
    out.copy(rbsp, rest, head);
    out.align();
    out.bytes(View(rbsp).subspan(in.at() / 8));
    return escaped(out.take());
  }

} // namespace nal
