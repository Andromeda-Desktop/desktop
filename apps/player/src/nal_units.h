#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The parts of an H.264 or HEVC stream that a cut has to look into: a packet is a row of units, some hold pictures and
// some the parameter sets that a decoder needs before them. Pieces of a file that are kept and pieces that are made
// again stand in one stream, each with its own parameter sets, so the sets of the new pieces get numbers of their own.
namespace nal {

  enum class Codec : std::uint8_t { H264, Hevc };
  using Bytes = std::vector<std::uint8_t>;
  using View = std::span<const std::uint8_t>;

  // The units of a packet. `lengthSize`: the bytes of the length before each unit (MP4, Matroska); 0: start codes.
  [[nodiscard]] std::vector<View> split(View packet, int lengthSize);
  void append(Bytes& out, View unit); // after a start code
  [[nodiscard]] int type(Codec codec, View unit);
  [[nodiscard]] bool isParameterSet(Codec codec, View unit);
  [[nodiscard]] bool isPicture(Codec codec, View unit);
  // Nothing from this picture on needs one from before it, but for HEVC the pictures shown before it.
  [[nodiscard]] bool startsAnew(Codec codec, View unit);
  // The unit that says that the stream before it has ended.
  [[nodiscard]] View endOfSequence(Codec codec);

  struct Configuration {
    int lengthSize = 0;
    std::vector<Bytes> sets; // VPS, SPS and PPS
  };
  // Of a stream's extradata: avcC, hvcC or units after start codes. nullopt: damaged.
  [[nodiscard]] std::optional<Configuration> configuration(Codec codec, View extradata);

  // The number of an H.264 SPS or of an HEVC SPS; nullopt: damaged.
  [[nodiscard]] std::optional<unsigned> spsNumber(Codec codec, View unit);

  // Gives the parameter sets of an HEVC stream and its pictures another number. Only for what our own encoder makes for
  // the pieces at a cut: every picture an IDR of one slice. nullopt for any other.
  class HevcRenumber {
  public:
    explicit HevcRenumber(unsigned number) : m_number(number) {}
    [[nodiscard]] std::optional<Bytes> set(View unit);
    [[nodiscard]] std::optional<Bytes> picture(View unit) const;

  private:
    unsigned m_number;
    // Of the SPS and the PPS: what stands in the head of a slice.
    bool m_sao = false;
    bool m_planes = false; // separate colour planes
    bool m_gray = false;
    bool m_outputFlag = false;
    unsigned m_extraBits = 0;
    bool m_chromaOffsets = false;
    bool m_deblockingOverride = false;
    bool m_deblockingOff = false;
    bool m_acrossSlices = false;
    bool m_entryPoints = false;
    bool m_extension = false;
    bool m_known = false;
  };

} // namespace nal
