#include "shell/editor/picture_colours.h"

#include "render/core/image_file_loader.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace editor {
  namespace {

    struct Oklch {
      float l = 0.0F;
      float c = 0.0F;
      float h = 0.0F;
    };

    float linear(float v) { return v <= 0.04045F ? v / 12.92F : std::pow((v + 0.055F) / 1.055F, 2.4F); }
    float encoded(float v) {
      return v <= 0.0031308F ? v * 12.92F : 1.055F * std::pow(v, 1.0F / 2.4F) - 0.055F;
    }

    Oklch toOklch(float r, float g, float b) {
      r = linear(r);
      g = linear(g);
      b = linear(b);
      const float l = std::cbrt(0.4122214708F * r + 0.5363325363F * g + 0.0514459929F * b);
      const float m = std::cbrt(0.2119034982F * r + 0.6806995451F * g + 0.1073969566F * b);
      const float s = std::cbrt(0.0883024619F * r + 0.2817188376F * g + 0.6299787005F * b);
      const float a = 1.9779984951F * l - 2.4285922050F * m + 0.4505937099F * s;
      const float bb = 0.0259040371F * l + 0.7827717662F * m - 0.8086757660F * s;
      return {0.2104542553F * l + 0.7936177850F * m - 0.0040720468F * s, std::hypot(a, bb), std::atan2(bb, a)};
    }

    bool inGamut(const Color& c) {
      return std::ranges::all_of(std::array{c.r, c.g, c.b}, [](float v) { return v >= -0.001F && v <= 1.001F; });
    }

    // The nearest colour a screen has: as colourful as asked, or less.
    Color fromOklch(Oklch want) {
      for (;;) {
        const float a = want.c * std::cos(want.h);
        const float b = want.c * std::sin(want.h);
        const float l = std::pow(want.l + 0.3963377774F * a + 0.2158037573F * b, 3.0F);
        const float m = std::pow(want.l - 0.1055613458F * a - 0.0638541728F * b, 3.0F);
        const float s = std::pow(want.l - 0.0894841775F * a - 1.2914855480F * b, 3.0F);
        const Color linearColour{
            4.0767416621F * l - 3.3077115913F * m + 0.2309699292F * s,
            -1.2684380046F * l + 2.6097574011F * m - 0.3413193965F * s,
            -0.0041960863F * l - 0.7034186147F * m + 1.7076147010F * s, 1.0F
        };
        if (inGamut(linearColour) || want.c < 0.002F) {
          const auto out = [](float v) { return std::clamp(encoded(std::clamp(v, 0.0F, 1.0F)), 0.0F, 1.0F); };
          return {out(linearColour.r), out(linearColour.g), out(linearColour.b), 1.0F};
        }
        want.c *= 0.94F;
      }
    }

  } // namespace

  PictureColours pictureColours(std::span<const std::uint8_t> rgba) {
    constexpr std::size_t kHues = 24;
    // A hue counts by how much of the picture has it and how colourful it is there.
    std::array<float, kHues> weight{};
    std::array<float, kHues> colourful{};
    std::array<float, kHues> x{};
    std::array<float, kHues> y{};
    float dark = 1.0F;
    for (std::size_t at = 0; at + 3 < rgba.size(); at += 4) {
      const Oklch c = toOklch(
          static_cast<float>(rgba[at]) / 255.0F, static_cast<float>(rgba[at + 1]) / 255.0F,
          static_cast<float>(rgba[at + 2]) / 255.0F
      );
      dark = std::min(dark, c.l);
      if (c.c < 0.02F) {
        continue;
      }
      const float turn = c.h / (2.0F * std::numbers::pi_v<float>) + 1.0F;
      const auto bin = static_cast<std::size_t>((turn - std::floor(turn)) * static_cast<float>(kHues)) % kHues;
      weight[bin] += c.c;
      colourful[bin] = std::max(colourful[bin], c.c);
      x[bin] += c.c * std::cos(c.h);
      y[bin] += c.c * std::sin(c.h);
    }
    // Neighbours share their weight, so that a colour on the line between two hues is not halved.
    std::array<float, kHues> even{};
    for (std::size_t i = 0; i < kHues; ++i) {
      even[i] = weight[i] + 0.5F * (weight[(i + 1) % kHues] + weight[(i + kHues - 1) % kHues]);
    }
    const auto first = static_cast<std::size_t>(std::ranges::max_element(even) - even.begin());
    std::size_t second = first;
    float best = 0.0F;
    for (std::size_t i = 0; i < kHues; ++i) {
      const std::size_t apart = std::min((i + kHues - first) % kHues, (first + kHues - i) % kHues);
      if (apart >= 3 && even[i] > best && even[i] > even[first] * 0.04F) {
        best = even[i];
        second = i;
      }
    }
    // Without colour in the picture: a warm white and a cool one.
    const bool plain = even[first] <= 0.0F;
    const auto hue = [&](std::size_t bin, float fallback) {
      return plain || weight[bin] <= 0.0F ? fallback : std::atan2(y[bin], x[bin]);
    };
    const float hueA = hue(first, 1.2F);
    const float hueB = second == first ? hueA + (plain ? 3.0F : 0.7F) : hue(second, hueA + 0.7F);
    const float chromaA = plain ? 0.03F : std::clamp(colourful[first], 0.06F, 0.2F);
    const float chromaB = plain ? 0.03F : std::clamp(colourful[second], 0.06F, 0.2F);
    return {
        Color{1.0F, 1.0F, 1.0F, 1.0F}, fromOklch({0.92F, std::min(chromaA, 0.07F), hueA}), fromOklch({0.9F, std::min(chromaB, 0.08F), hueB}),
        fromOklch({0.76F, chromaA, hueA}), fromOklch({0.7F, chromaB, hueB}),
        fromOklch({0.24F, std::min(chromaA, 0.06F), hueA}),
    };
  }

  PictureColours pictureColoursOf(const std::string& file) {
    constexpr int kSample = 96;
    if (!file.empty()) {
      if (const auto image = loadImageFile(file, kSample); image.has_value()) {
        return pictureColours(image->rgba);
      }
    }
    return pictureColours({});
  }

} // namespace editor
