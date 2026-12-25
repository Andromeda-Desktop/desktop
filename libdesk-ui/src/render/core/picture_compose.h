#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// A picture drawn from parts of other pictures, on the GPU (RenderBackend::readPicture) or on the CPU (composeCpu).
namespace picture {

  // How the samples of a source are encoded. The picture is always sRGB.
  enum class Encoding : std::uint8_t {
    Srgb,
    // ST 2084 with BT.2020 primaries.
    Pq,
  };
  enum class Alpha : std::uint8_t { Opaque, Premultiplied, Straight };
  // The curve SDR content was decoded with on its way into a Pq source.
  enum class SdrCurve : std::uint8_t { Srgb, Gamma22 };

  struct Source {
    // Of the buffer, in its own orientation.
    int width = 0;
    int height = 0;
    // wl_output.transform of the buffer.
    std::int32_t transform = 0;
    Alpha alpha = Alpha::Opaque;
    Encoding encoding = Encoding::Srgb;
    // The luminance of SDR white in a Pq source, in cd/m2.
    float sdrWhite = 0.0F;
    SdrCurve sdrCurve = SdrCurve::Srgb;

    [[nodiscard]] int uprightWidth() const noexcept { return (transform & 1) != 0 ? height : width; }
    [[nodiscard]] int uprightHeight() const noexcept { return (transform & 1) != 0 ? width : height; }
  };

  struct Box {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool operator==(const Box&) const = default;
  };

  // A part of one upright source, drawn over what is below it and scaled to `target`.
  struct Layer {
    std::size_t source = 0;
    // In upright source pixels.
    Box part;
    // In picture pixels; may reach outside the picture.
    Box target;
    bool operator==(const Layer&) const = default;
  };

  struct Layout {
    int width = 0;
    int height = 0;
    std::vector<Layer> layers;
  };

  // The position in the buffer, 0..1, of the upright position (u, v) in 0..1.
  [[nodiscard]] std::array<double, 2> bufferPosition(std::int32_t transform, double u, double v) noexcept;

  // The order of one pixel's channels in memory, lowest address first; the 10-bit ones are one little-endian word with
  // the first channel in its lowest bits.
  enum class PixelOrder : std::uint8_t { Bgra8, Rgba8, Bgra1010102, Rgba1010102 };

  struct Pixels {
    const std::uint8_t* data = nullptr;
    std::size_t stride = 0;
    PixelOrder order = PixelOrder::Bgra8;
  };

  // Draws `layout` over a transparent picture into `rgba`: top row first, premultiplied alpha, width * height * 4
  // bytes. `sources` and `pixels` go together by index.
  void composeCpu(
      const Layout& layout, std::span<const Source> sources, std::span<const Pixels> pixels, std::span<std::uint8_t> rgba
  );

  // Turns premultiplied alpha into straight alpha.
  void unpremultiply(std::span<std::uint8_t> rgba) noexcept;

} // namespace picture
