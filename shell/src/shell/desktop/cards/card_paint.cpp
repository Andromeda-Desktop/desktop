#include "shell/desktop/cards/card_paint.h"

#include "render/core/box_blur.h"
#include "render/core/image_file_loader.h"
#include "shell/desktop/cards/focus_card_model.h"
#include "ui/contrast.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <format>
#include <librsvg/rsvg.h>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kPi = std::numbers::pi_v<float>;
    // Module glass over a white backdrop, the lightest ground a card can stand on (encoded sRGB).
    constexpr float kLightestGlass = 0.56F;
    // The lightest drawn ground, over that glass, on which the faintest card text still holds 4.5:1.
    constexpr float kTextGround = 0.39F;
    // The contrast a day sky holds, a little over the 4.5:1 its text needs.
    constexpr double kTextContrast = 4.55;
    // The right edge of the lines on the right of a wide weather card.
    constexpr float kLinesRight = 316.0F;
    // How far outside a text the ground eases back to the painted colours.
    constexpr float kTextFeather = 16.0F;
    // The same around a single line of a weather card, whose pictures keep their shape.
    constexpr float kGlyphFeather = 10.0F;

    struct Rgb {
      float r = 0.0F;
      float g = 0.0F;
      float b = 0.0F;
    };

    constexpr Rgb rgb(std::uint32_t hex) {
      return {
          static_cast<float>((hex >> 16U) & 0xFFU) / 255.0F, static_cast<float>((hex >> 8U) & 0xFFU) / 255.0F,
          static_cast<float>(hex & 0xFFU) / 255.0F
      };
    }

    struct Stop {
      float at = 0.0F;
      Rgb color;
      float alpha = 1.0F;
    };

    struct Rect {
      float x = 0.0F;
      float y = 0.0F;
      float width = 0.0F;
      float height = 0.0F;
      // How far outside it a held ground eases back to the painted colours.
      float feather = kTextFeather;
    };

    struct SurfaceDeleter {
      void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); }
    };
    struct ContextDeleter {
      void operator()(cairo_t* cr) const { cairo_destroy(cr); }
    };
    struct PatternDeleter {
      void operator()(cairo_pattern_t* pattern) const { cairo_pattern_destroy(pattern); }
    };
    using Surface = std::unique_ptr<cairo_surface_t, SurfaceDeleter>;
    using Context = std::unique_ptr<cairo_t, ContextDeleter>;
    using Pattern = std::unique_ptr<cairo_pattern_t, PatternDeleter>;

    void source(cairo_t* cr, const Rgb& color, float alpha = 1.0F) {
      cairo_set_source_rgba(cr, color.r, color.g, color.b, alpha);
    }

    void addStops(cairo_pattern_t* pattern, std::span<const Stop> stops) {
      for (const Stop& stop : stops) {
        cairo_pattern_add_color_stop_rgba(pattern, stop.at, stop.color.r, stop.color.g, stop.color.b, stop.alpha);
      }
    }

    // A premultiplied ARGB32 surface with a context drawing in the mockup's units from `origin`.
    struct Canvas {
      Surface surface;
      Context cr;
      int width = 0;
      int height = 0;
      float scale = 1.0F;
      float originX = 0.0F;
      float originY = 0.0F;

      Canvas(const Rect& area, float pixelsPerUnit)
          : width(std::max(1, static_cast<int>(std::lround(area.width * pixelsPerUnit)))),
            height(std::max(1, static_cast<int>(std::lround(area.height * pixelsPerUnit)))), scale(pixelsPerUnit),
            originX(area.x), originY(area.y) {
        surface.reset(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height));
        cr.reset(cairo_create(surface.get()));
        cairo_scale(cr.get(), scale, scale);
        cairo_translate(cr.get(), -originX, -originY);
      }

      [[nodiscard]] cairo_t* operator*() const { return cr.get(); }
    };

    Raster toRaster(Canvas& canvas) {
      cairo_surface_flush(canvas.surface.get());
      const auto* data = cairo_image_surface_get_data(canvas.surface.get());
      const int stride = cairo_image_surface_get_stride(canvas.surface.get());
      Raster raster;
      raster.width = canvas.width;
      raster.height = canvas.height;
      raster.rgba.resize(static_cast<std::size_t>(canvas.width) * static_cast<std::size_t>(canvas.height) * 4U);
      std::size_t out = 0;
      for (int y = 0; y < canvas.height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        for (int x = 0; x < canvas.width; ++x, out += 4) {
          const std::uint32_t pixel = row[x];
          const std::uint32_t alpha = pixel >> 24U;
          const auto straight = [alpha](std::uint32_t channel) {
            return static_cast<std::uint8_t>(alpha == 0 ? 0 : std::min(255U, (channel * 255U + alpha / 2U) / alpha));
          };
          raster.rgba[out] = straight((pixel >> 16U) & 0xFFU);
          raster.rgba[out + 1] = straight((pixel >> 8U) & 0xFFU);
          raster.rgba[out + 2] = straight(pixel & 0xFFU);
          raster.rgba[out + 3] = static_cast<std::uint8_t>(alpha);
        }
      }
      return raster;
    }

    float linear(float v) { return v <= 0.04045F ? v / 12.92F : std::pow((v + 0.055F) / 1.055F, 2.4F); }

    float luminance(float r, float g, float b) { return 0.2126F * linear(r) + 0.7152F * linear(g) + 0.0722F * linear(b); }

    // What a ground colour, in front of `glass`, is scaled by so it is no lighter than `limit` in luminance.
    float heldScale(float r, float g, float b, float glass, float limit) {
      if (luminance(r + glass, g + glass, b + glass) <= limit) {
        return 1.0F;
      }
      float low = 0.0F;
      float high = 1.0F;
      for (int i = 0; i < 8; ++i) {
        const float mid = (low + high) * 0.5F;
        (luminance(r * mid + glass, g * mid + glass, b * mid + glass) > limit ? high : low) = mid;
      }
      return low;
    }

    // Darkens the painted ground under each text just enough to hold the contrast, keeping its hue.
    void holdContrast(Canvas& canvas, std::span<const Rect> texts, float limit) {
      cairo_surface_flush(canvas.surface.get());
      auto* data = cairo_image_surface_get_data(canvas.surface.get());
      const int stride = cairo_image_surface_get_stride(canvas.surface.get());
      for (int y = 0; y < canvas.height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        const float uy = canvas.originY + (static_cast<float>(y) + 0.5F) / canvas.scale;
        for (int x = 0; x < canvas.width; ++x) {
          const float ux = canvas.originX + (static_cast<float>(x) + 0.5F) / canvas.scale;
          float strength = 0.0F;
          for (const Rect& text : texts) {
            const float dx = std::max({text.x - ux, 0.0F, ux - (text.x + text.width)});
            const float dy = std::max({text.y - uy, 0.0F, uy - (text.y + text.height)});
            const float away = std::clamp(std::hypot(dx, dy) / text.feather, 0.0F, 1.0F);
            strength = std::max(strength, 1.0F - away * away * (3.0F - 2.0F * away));
          }
          if (strength <= 0.0F) {
            continue;
          }
          const std::uint32_t pixel = row[x];
          const std::uint32_t alpha = pixel >> 24U;
          const float r = static_cast<float>((pixel >> 16U) & 0xFFU) / 255.0F;
          const float g = static_cast<float>((pixel >> 8U) & 0xFFU) / 255.0F;
          const float b = static_cast<float>(pixel & 0xFFU) / 255.0F;
          const float glass = (1.0F - static_cast<float>(alpha) / 255.0F) * kLightestGlass;
          const float held = heldScale(r, g, b, glass, limit);
          if (held >= 1.0F) {
            continue;
          }
          const float k = 1.0F - strength * (1.0F - held);
          const auto scaled = [k](float channel) { return static_cast<std::uint32_t>(channel * k * 255.0F); };
          row[x] = (alpha << 24U) | (scaled(r) << 16U) | (scaled(g) << 8U) | scaled(b);
        }
      }
      cairo_surface_mark_dirty(canvas.surface.get());
    }

    // Draws `draw` on its own layer, blurred by a CSS filter blur of `sigma` units, over the canvas.
    template <typename Draw> void blurred(Canvas& canvas, float sigma, const Draw& draw) {
      Canvas layer(
          {canvas.originX, canvas.originY, static_cast<float>(canvas.width) / canvas.scale,
           static_cast<float>(canvas.height) / canvas.scale},
          canvas.scale
      );
      draw(*layer);
      cairo_surface_flush(layer.surface.get());
      auto* data = cairo_image_surface_get_data(layer.surface.get());
      const std::size_t row = static_cast<std::size_t>(layer.width) * 4U;
      const auto stride = static_cast<std::size_t>(cairo_image_surface_get_stride(layer.surface.get()));
      std::vector<std::uint8_t> pixels(row * static_cast<std::size_t>(layer.height));
      for (std::size_t y = 0; y < static_cast<std::size_t>(layer.height); ++y) {
        std::copy_n(data + y * stride, row, pixels.data() + y * row);
      }
      blurRgba(pixels, layer.width, layer.height, static_cast<int>(std::lround(2.0F * sigma * canvas.scale)));
      for (std::size_t y = 0; y < static_cast<std::size_t>(layer.height); ++y) {
        std::copy_n(pixels.data() + y * row, row, data + y * stride);
      }
      cairo_surface_mark_dirty(layer.surface.get());

      cairo_save(*canvas);
      cairo_identity_matrix(*canvas);
      cairo_set_source_surface(*canvas, layer.surface.get(), 0, 0);
      cairo_paint(*canvas);
      cairo_restore(*canvas);
    }

    void verticalGradient(cairo_t* cr, const Rect& area, std::span<const Stop> stops, float alpha) {
      const Pattern pattern(cairo_pattern_create_linear(0, area.y, 0, area.y + area.height));
      addStops(pattern.get(), stops);
      cairo_save(cr);
      cairo_rectangle(cr, area.x, area.y, area.width, area.height);
      cairo_clip(cr);
      cairo_set_source(cr, pattern.get());
      cairo_paint_with_alpha(cr, alpha);
      cairo_restore(cr);
    }

    void glow(cairo_t* cr, float x, float y, float radius, std::span<const Stop> stops, float alpha) {
      const Pattern pattern(cairo_pattern_create_radial(x, y, 0, x, y, radius));
      addStops(pattern.get(), stops);
      cairo_save(cr);
      cairo_set_source(cr, pattern.get());
      cairo_paint_with_alpha(cr, alpha);
      cairo_restore(cr);
    }

    void ellipse(cairo_t* cr, float x, float y, float rx, float ry) {
      cairo_save(cr);
      cairo_translate(cr, x, y);
      cairo_scale(cr, rx, ry);
      cairo_new_sub_path(cr);
      cairo_arc(cr, 0, 0, 1, 0, 2.0 * kPi);
      cairo_restore(cr);
    }

    struct CloudTone {
      Rgb shade;
      Rgb light;
      float alpha = 1.0F;
    };

    // The mockup's cloud: six soft ovals, a shaded pass under a light one.
    void cloud(Canvas& canvas, float x, float y, float k, const CloudTone& tone, float alpha) {
      constexpr std::array<std::array<float, 3>, 6> kOvals{
          {{-34, 6, 12}, {-18, -1, 17}, {2, -8, 22}, {24, -2, 17}, {42, 5, 12}, {4, 6, 20}}
      };
      const std::array<std::pair<Rgb, std::pair<float, float>>, 2> passes{
          {{tone.shade, {0.55F, 5.0F}}, {tone.light, {0.80F, 0.0F}}}
      };
      for (const auto& [color, pass] : passes) {
        const auto [strength, drop] = pass;
        blurred(canvas, 2.5F, [&](cairo_t* cr) {
          source(cr, color, alpha * tone.alpha * strength);
          for (const auto& oval : kOvals) {
            ellipse(cr, x + oval[0] * k, y + (oval[1] + drop) * k, oval[2] * k, oval[2] * k * 0.62F);
            cairo_fill(cr);
          }
        });
      }
    }

    // A repeatable scatter across the card.
    std::pair<float, float> scattered(int i, float width, float height) {
      return {std::fmod(static_cast<float>(i) * 73.7F, width), std::fmod(static_cast<float>(i) * 41.3F, height)};
    }

    void rain(cairo_t* cr, float width, float height) {
      source(cr, rgb(0xa9d4ff), 0.38F);
      cairo_set_line_width(cr, 1.0);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      for (int i = 0; i < static_cast<int>(width * height / 1100.0F); ++i) {
        const auto [x, y] = scattered(i, width, height);
        cairo_move_to(cr, x, y);
        cairo_line_to(cr, x - 3.0F, y + 9.0F);
        cairo_stroke(cr);
      }
    }

    void snow(cairo_t* cr, float width, float height) {
      for (int i = 0; i < static_cast<int>(width * height / 900.0F); ++i) {
        const auto [x, y] = scattered(i, width, height);
        source(cr, rgb(0xffffff), 0.30F + 0.45F * static_cast<float>((i * 7) % 10) / 10.0F);
        cairo_arc(cr, x, y, 0.8F + 0.5F * static_cast<float>(i % 3), 0, 2.0 * kPi);
        cairo_fill(cr);
      }
    }

    void stars(cairo_t* cr, float width) {
      for (int i = 0; i < 46; ++i) {
        const auto [a, b] = scattered(i, 336.0F, 96.0F);
        // Clear of the figures on the left and the lines on the right.
        if ((a > 206 && b < 60) || (a < 120 && b > 12 && b < 76) || a >= width) {
          continue;
        }
        source(cr, rgb(0xffffff), 0.25F + 0.55F * static_cast<float>((i * 7) % 10) / 10.0F);
        cairo_arc(cr, a, b, 0.55F + 0.35F * static_cast<float>(i % 3), 0, 2.0 * kPi);
        cairo_fill(cr);
      }
    }

    // The moon with its glow, or with `diskOnly` the disk alone, softly edged.
    void moon(cairo_t* cr, WidgetSize size, float alpha, bool diskOnly) {
      const bool small = size == WidgetSize::Small;
      const std::array<Stop, 4> stops{
          {{0.0F, rgb(0xffffff), 0.95F},
           {0.13F, rgb(0xecf0ff), 0.95F},
           {0.16F, rgb(0xbecdff), 0.28F},
           {diskOnly ? 0.2F : 1.0F, rgb(0xbecdff), 0.0F}}
      };
      glow(cr, small ? 112.0F : 168.0F, small ? 52.0F : 42.0F, 70.0F, stops, alpha);
    }

    // A sky from its top to its horizon; a day with no sky has two stops of it.
    constexpr std::size_t kSkyStops = 3;
    using SkyColors = std::array<Stop, kSkyStops>;

    SkyColors skyColors(SkyKind sky, bool night, WidgetSize size) {
      const auto three = [](std::uint32_t top, std::uint32_t middle, std::uint32_t bottom, float at) {
        return SkyColors{{{0.0F, rgb(top)}, {at, rgb(middle)}, {1.0F, rgb(bottom)}}};
      };
      switch (sky) {
      case SkyKind::Clear:
      case SkyKind::FewClouds:
      case SkyKind::PartlyCloudy:
        if (night) {
          return size == WidgetSize::Large ? three(0x0a1236, 0x1c2c68, 0x141d44, 0.42F)
                                           : three(0x0a1236, 0x1c2c68, 0x3d4a86, 0.6F);
        }
        if (size == WidgetSize::Large) {
          return three(0x1c5596, 0x3a78b0, 0x27507e, 0.42F);
        }
        return three(0x1c5596, 0x3f7fb6, 0x5a9bd8, 0.6F);
      case SkyKind::Overcast:
        return night ? three(0x141a2a, 0x232c40, 0x30394c, 0.6F) : three(0x4a5a72, 0x5f7592, 0x71849f, 0.6F);
      case SkyKind::Fog:
        return night ? three(0x232833, 0x363c48, 0x464b55, 0.6F) : three(0x55667e, 0x6b7e97, 0x8193aa, 0.6F);
      case SkyKind::Rain:
        return night ? three(0x0f1726, 0x1a2537, 0x263246, 0.6F) : three(0x2b3d55, 0x3c506a, 0x4d5d70, 0.6F);
      case SkyKind::Snow:
        return night ? three(0x1c2742, 0x2d3a58, 0x45516c, 0.6F) : three(0x45587a, 0x64799a, 0x8a98ab, 0.6F);
      case SkyKind::Storm:
        return night ? three(0x0d1020, 0x1a1d30, 0x27283a, 0.6F) : three(0x1f2437, 0x353b53, 0x4a4a5e, 0.6F);
      }
      return three(0x1c5596, 0x3f7fb6, 0x5a9bd8, 0.6F);
    }

    // Every line of a weather card stands on its sky, so the whole gradient holds the contrast; what is painted over
    // it is held only where a line stands. Scaling keeps the night, rain, snow and storm skies deep.
    void skyGradient(cairo_t* cr, const Rect& area, std::span<const Stop> stops, float alpha) {
      SkyColors held{};
      const std::size_t count = std::min(stops.size(), held.size());
      for (std::size_t i = 0; i < count; ++i) {
        const Rgb color = stops[i].color;
        const float k = heldScale(
            color.r * alpha, color.g * alpha, color.b * alpha, (1.0F - alpha) * kLightestGlass, linear(kTextGround)
        );
        held[i] = {stops[i].at, {color.r * k, color.g * k, color.b * k}, stops[i].alpha};
      }
      verticalGradient(cr, area, std::span(held).first(count), alpha);
    }

    // `color` painted at `alpha` over the lightest glass.
    Color overGlass(const Color& color, float alpha) {
      const auto over = [alpha](float channel) { return channel * alpha + (1.0F - alpha) * kLightestGlass; };
      return Color{over(color.r), over(color.g), over(color.b)};
    }

    // The lightest shade of `color`, keeping its hue and chroma, on which text of `ink` holds its contrast.
    Rgb heldByLightness(const Rgb& color, float alpha, float ink) {
      const auto holds = [&](const Color& shade) {
        const Color ground = overGlass(shade, alpha);
        const auto text = [ink](float channel) { return ink + (1.0F - ink) * channel; };
        return contrastRatio(Color{text(ground.r), text(ground.g), text(ground.b)}, ground) >= kTextContrast;
      };
      const Color own{color.r, color.g, color.b};
      if (holds(own)) {
        return color;
      }
      const Oklch tone = toOklch(own);
      double low = 0.0;
      double high = tone.lightness;
      Color best{};
      for (int i = 0; i < 12; ++i) {
        const double middle = (low + high) * 0.5;
        const Color shade = fromOklch({.lightness = middle, .chroma = tone.chroma, .hueRadians = tone.hueRadians});
        if (holds(shade)) {
          low = middle;
          best = shade;
        } else {
          high = middle;
        }
      }
      return {best.r, best.g, best.b};
    }

    // A day sky written pixel by pixel and dithered, so neither its slope nor the sun's halo bands. The sun is a soft
    // white disc in a warm halo that ends kSunReach from `sun` with no edge. Returns the luminance of the lightest
    // ground the sky makes, which what is painted over it is held to.
    float daySky(
        Canvas& canvas, float height, std::span<const Stop> stops, float alpha, float ink,
        std::optional<std::pair<float, float>> sun
    ) {
      constexpr float kSunCore = 8.0F;
      constexpr std::array<std::array<float, 4>, 4> kBayer{
          {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}}
      };
      SkyColors held{};
      const std::size_t count = std::min(stops.size(), held.size());
      float lightest = 0.0F;
      for (std::size_t i = 0; i < count; ++i) {
        held[i] = {stops[i].at, heldByLightness(stops[i].color, alpha, ink), 1.0F};
        const Color ground = overGlass(Color{held[i].color.r, held[i].color.g, held[i].color.b}, alpha);
        lightest = std::max(lightest, luminance(ground.r, ground.g, ground.b));
      }
      const auto mix = [](const Rgb& from, const Rgb& to, float t) {
        return Rgb{from.r + (to.r - from.r) * t, from.g + (to.g - from.g) * t, from.b + (to.b - from.b) * t};
      };

      cairo_surface_flush(canvas.surface.get());
      auto* data = cairo_image_surface_get_data(canvas.surface.get());
      const int stride = cairo_image_surface_get_stride(canvas.surface.get());
      for (int y = 0; y < canvas.height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        const float uy = canvas.originY + (static_cast<float>(y) + 0.5F) / canvas.scale;
        const float t = std::clamp(uy / height, 0.0F, 1.0F);
        std::size_t next = 1;
        while (next + 1 < count && t > held[next].at) {
          ++next;
        }
        const Stop& from = held[next - 1];
        const Stop& to = held[next];
        const Rgb sky = mix(from.color, to.color, std::clamp((t - from.at) / (to.at - from.at), 0.0F, 1.0F));
        for (int x = 0; x < canvas.width; ++x) {
          Rgb premultiplied{sky.r * alpha, sky.g * alpha, sky.b * alpha};
          float coverage = alpha;
          if (sun.has_value()) {
            const float ux = canvas.originX + (static_cast<float>(x) + 0.5F) / canvas.scale;
            const float away = std::hypot(ux - sun->first, uy - sun->second);
            if (away < kSunReach) {
              const float out = std::clamp((away - kSunCore) / (kSunReach - kSunCore), 0.0F, 1.0F);
              const float fall = 1.0F - out * out * (3.0F - 2.0F * out);
              const float glowAlpha = 0.95F * fall * fall * alpha;
              const Rgb warm = mix(rgb(0xfffdf0), rgb(0xffe7a8), away / kSunReach);
              premultiplied = mix(premultiplied, warm, glowAlpha);
              coverage = glowAlpha + coverage * (1.0F - glowAlpha);
            }
          }
          const float dither = (kBayer[static_cast<std::size_t>(y & 3)][static_cast<std::size_t>(x & 3)] + 0.5F) / 16.0F;
          const auto channel = [dither](float value) {
            return std::min(255U, static_cast<std::uint32_t>(value * 255.0F + dither));
          };
          row[x] = (channel(coverage) << 24U)
              | (channel(premultiplied.r) << 16U)
              | (channel(premultiplied.g) << 8U)
              | channel(premultiplied.b);
        }
      }
      cairo_surface_mark_dirty(canvas.surface.get());
      return lightest;
    }

    // Where the card's lines on the right begin; the card's width when it has none.
    float linesLeft(const WeatherLines& lines, WidgetSize size) {
      const float width = cardUnits(size).width;
      if (size == WidgetSize::Small) {
        return width;
      }
      const float widest = std::max(lines.headline, lines.detail);
      return widest > 0.0F ? kLinesRight - widest : width;
    }

    float temperatureRight(const WeatherLines& lines, WidgetSize size) {
      return (size == WidgetSize::Small ? 14.0F : 18.0F) + lines.temperature;
    }

    struct CloudPlace {
      float x = 0.0F;
      float y = 0.0F;
      float k = 1.0F;
    };

    // A cloud of the mockup moved, and narrowed when it must be, so that it lies under no line: it ends left of the
    // lines on the right where it reaches their height, and starts right of the temperature.
    CloudPlace clearOfLines(CloudPlace place, const WeatherLines& lines, WidgetSize size) {
      // The ovals reach this far from the cloud's place, per unit of its scale.
      constexpr float kLeft = 46.0F;
      constexpr float kRight = 54.0F;
      constexpr float kTop = 22.0F;
      constexpr float kLinesBottom = 46.0F;
      const bool besideLines = place.y - kTop * place.k < kLinesBottom;
      const float width = cardUnits(size).width;
      const float lineStart = besideLines ? linesLeft(lines, size) : width;
      const float right = lineStart < width ? lineStart - Style::spaceSm : width;
      const float left = temperatureRight(lines, size) + kGlyphFeather;
      place.k = std::max(std::min(place.k, (right - left) / (kLeft + kRight)), place.k * 0.6F);
      place.x = std::min(std::max(place.x, left + kLeft * place.k), right - kRight * place.k);
      return place;
    }

    // Returns the luminance what is painted over the sky is held to.
    float paintSky(Canvas& canvas, const WeatherCardData& card, WidgetSize size, const WeatherLines& lines) {
      const CardUnits units = cardUnits(size);
      cairo_t* cr = *canvas;
      const Rect area{0.0F, 0.0F, units.width, units.height};
      if (card.state == WeatherState::Offline) {
        const std::array<Stop, 2> grey{{{0.0F, rgb(0x3c4656)}, {1.0F, rgb(0x5d6673)}}};
        return daySky(canvas, units.height, grey, 0.86F, kInkDimmed, std::nullopt);
      }

      const float alpha = card.night ? 0.80F : 0.86F;
      const SkyColors stops = skyColors(card.sky, card.night, size);
      const bool small = size == WidgetSize::Small;
      const bool clearing = card.sky == SkyKind::Clear
          || card.sky == SkyKind::FewClouds
          || card.sky == SkyKind::PartlyCloudy;
      float limit = linear(kTextGround);
      if (!card.night && (clearing || card.sky == SkyKind::Overcast || card.sky == SkyKind::Fog)) {
        const auto sun = clearing ? std::optional(sunCentre(size, lines)) : std::nullopt;
        limit = daySky(canvas, units.height, stops, alpha, kInkSecondary, sun);
      } else {
        skyGradient(cr, area, stops, alpha);
        if (clearing) {
          // The glow is held with the sky, evenly; then the disk goes back on at its own brightness.
          moon(cr, size, alpha, false);
          const std::array<Rect, 1> everywhere{area};
          holdContrast(canvas, everywhere, limit);
          moon(cr, size, alpha, true);
        }
      }

      const float dim = card.night ? 0.35F : 1.0F;
      const CloudTone fair{rgb(0x8fb0cf), rgb(0xffffff), dim};
      const CloudTone grey{rgb(0x8a97a8), rgb(0xcfd6df), 0.75F * dim};
      const CloudTone dark{rgb(0x3d4a5e), rgb(0x8b99ac), 0.75F * dim};
      // The main cloud of the mockup, and the small high one beside it.
      const auto mainCloud = [&](float y) {
        return clearOfLines({small ? 127.3F : 178.0F, y, small ? 0.52F : 0.68F}, lines, size);
      };
      const auto drawCloud = [&](const CloudPlace& place, const CloudTone& tone, float strength) {
        cloud(canvas, place.x, place.y, place.k, tone, strength);
      };
      const auto highCloud = [&](const CloudTone& tone, float strength) {
        if (!small) {
          cloud(canvas, 118.0F, 30.0F, 0.36F, tone, strength);
        }
      };

      switch (card.sky) {
      case SkyKind::Clear:
        break;
      case SkyKind::FewClouds:
        highCloud(fair, 0.5F);
        break;
      case SkyKind::PartlyCloudy:
        drawCloud(mainCloud(small ? 67.3F : 62.0F), fair, 0.95F);
        if (size == WidgetSize::Medium) {
          highCloud(fair, 0.5F);
        }
        break;
      case SkyKind::Overcast:
        drawCloud(mainCloud(small ? 67.3F : 62.0F), grey, 0.95F);
        highCloud(grey, 0.8F);
        // Between the temperature and the lines beside it.
        drawCloud(clearOfLines({small ? 104.0F : 146.0F, small ? 40.0F : 46.0F, 0.4F}, lines, size), grey, 0.7F);
        break;
      case SkyKind::Fog:
        blurred(canvas, 7.0F, [&](cairo_t* layer) {
          source(layer, rgb(0xffffff), 0.22F * (card.night ? 0.5F : 1.0F));
          for (int band = 0; band < static_cast<int>(units.height / 30.0F); ++band) {
            const float y = 44.0F + static_cast<float>(band) * 28.0F;
            const float shift = band % 2 == 0 ? -20.0F : 30.0F;
            ellipse(layer, units.width * 0.5F + shift, y, units.width * 0.55F, 7.0F);
            cairo_fill(layer);
          }
        });
        break;
      case SkyKind::Rain:
        drawCloud(mainCloud(small ? 56.0F : 52.0F), dark, 0.95F);
        highCloud(dark, 0.8F);
        rain(cr, units.width, units.height);
        break;
      case SkyKind::Snow:
        drawCloud(mainCloud(small ? 56.0F : 52.0F), grey, 0.95F);
        highCloud(grey, 0.8F);
        snow(cr, units.width, units.height);
        break;
      case SkyKind::Storm: {
        const CloudPlace place = mainCloud(small ? 52.0F : 48.0F);
        drawCloud(place, dark, 1.0F);
        highCloud(dark, 0.9F);
        rain(cr, units.width, units.height);
        const float x = place.x + 6.0F;
        const float y = small ? 62.0F : 58.0F;
        source(cr, rgb(0xffffff), 0.7F);
        cairo_move_to(cr, x, y);
        cairo_line_to(cr, x - 7.0F, y + 13.0F);
        cairo_line_to(cr, x - 1.0F, y + 13.0F);
        cairo_line_to(cr, x - 5.0F, y + 24.0F);
        cairo_line_to(cr, x + 6.0F, y + 9.0F);
        cairo_line_to(cr, x, y + 9.0F);
        cairo_line_to(cr, x + 4.0F, y);
        cairo_close_path(cr);
        cairo_fill(cr);
        break;
      }
      }
      return limit;
    }

    // Where the lines stand, for what is painted over the sky. Clouds and the sun are held only close to a line, so
    // they keep their shape; fog and falling weather fill the card, where a row is one band and no dark patch shows.
    std::vector<Rect> weatherTexts(const WeatherCardData& card, WidgetSize size, const WeatherLines& lines) {
      constexpr float kBandFeather = 28.0F;
      constexpr float kCornerFeather = 40.0F;
      const bool filled = card.state != WeatherState::Offline
          && (card.sky == SkyKind::Fog
              || card.sky == SkyKind::Rain
              || card.sky == SkyKind::Snow
              || card.sky == SkyKind::Storm);
      const float feather = filled ? kCornerFeather : kGlyphFeather;
      const CardUnits units = cardUnits(size);
      const auto band = [&](float y, float height) {
        return Rect{-kBandFeather, y, units.width + 2.0F * kBandFeather, height, kBandFeather};
      };
      std::vector<Rect> texts;
      const auto line = [&](float x, float y, float width, float height) {
        if (width > 0.0F) {
          texts.push_back({x, y, width, height, feather});
        }
      };
      if (size == WidgetSize::Small) {
        line(16, 18, lines.place, 12);
        line(16, 40, lines.temperature, 34);
        if (filled) {
          texts.push_back(band(110, 32));
        } else {
          line(16, 111, lines.headline, 12);
          line(16, 131, lines.detail, 12);
        }
        return texts;
      }
      line(20, 18, lines.place, 12);
      line(20, 40, lines.temperature, 34);
      line(kLinesRight - lines.headline, 18, lines.headline, 12);
      line(kLinesRight - lines.detail, 34, lines.detail, 12);
      // The degrees over the curve.
      std::optional<float> highest;
      std::optional<float> lowest;
      for (std::size_t i = 0; i < card.points.size() && card.state != WeatherState::Offline; ++i) {
        const auto y = curveY(card.points, i);
        if (!y.has_value()) {
          continue;
        }
        highest = std::min(highest.value_or(*y), *y);
        lowest = std::max(lowest.value_or(*y), *y);
        if (!filled) {
          const float x = kCurveFirstX + static_cast<float>(i) * kCurveStepX;
          texts.push_back({x - 11.0F, *y - 18.0F, 25.0F, 12, feather});
        }
      }
      if (filled && highest) {
        texts.push_back(band(*highest - 18.0F, *lowest - *highest + 12.0F));
      }
      if (!card.points.empty()) {
        texts.push_back(band(138, 12));
      }
      if (size == WidgetSize::Large && !card.days.empty()) {
        texts.push_back(band(180, 136));
      }
      return texts;
    }

    constexpr std::string_view iconBody(WeatherIcon icon) {
      switch (icon) {
      case WeatherIcon::Clear:
        return R"(<circle cx="10" cy="10" r="5" fill="#ffe3a0"/>)";
      case WeatherIcon::Partly:
        return R"(<circle cx="7.5" cy="8" r="4" fill="#ffe3a0"/><path d="M7.5 16a3.5 3.5 0 0 1-.2-7A5 5 0 0 1 16 10.5a2.8 2.8 0 0 1-.3 5.5Z" fill="#fff"/>)";
      case WeatherIcon::Cloud:
        return R"(<path d="M6 15.5a4 4 0 0 1-.3-8A5.5 5.5 0 0 1 16 9.5a3 3 0 0 1-.3 6Z" fill="#fff"/>)";
      case WeatherIcon::Fog:
        return R"(<path d="M3 6h14M5 10h12M3 14h11" stroke="#fff" stroke-width="1.5"/>)";
      case WeatherIcon::Rain:
        return R"(<path d="M6 12a3.5 3.5 0 0 1-.3-7A5 5 0 0 1 15 6.5a2.8 2.8 0 0 1-.3 5.5Z" fill="#fff"/><path d="m7 14-1 3M11 14l-1 3M15 14l-1 3" stroke="#a9d4ff" stroke-width="1.5"/>)";
      case WeatherIcon::Snow:
        return R"(<path d="M6 12a3.5 3.5 0 0 1-.3-7A5 5 0 0 1 15 6.5a2.8 2.8 0 0 1-.3 5.5Z" fill="#fff"/><path d="M6.5 15.5h.01M10.5 16.5h.01M14.5 15.5h.01" stroke="#fff" stroke-width="2"/>)";
      case WeatherIcon::Storm:
        return R"(<path d="M6 12a3.5 3.5 0 0 1-.3-7A5 5 0 0 1 15 6.5a2.8 2.8 0 0 1-.3 5.5Z" fill="#fff"/><path d="m11 12.5-2.5 3.5h3L9.5 19" stroke="#ffe3a0" stroke-width="1.5" fill="none"/>)";
      }
      return {};
    }

    // Draws an SVG document of `width` x `height` units with its corner at the units' origin.
    void drawSvg(cairo_t* cr, const std::string& body, float width, float height) {
      const std::string document = std::format(
          R"(<svg xmlns="http://www.w3.org/2000/svg" width="{0}" height="{1}" viewBox="0 0 {0} {1}" fill="none" stroke-linecap="round" stroke-linejoin="round">{2}</svg>)",
          width, height, body
      );
      RsvgHandle* handle =
          rsvg_handle_new_from_data(reinterpret_cast<const guint8*>(document.data()), document.size(), nullptr);
      if (handle == nullptr) {
        return;
      }
      const RsvgRectangle viewport{0.0, 0.0, width, height};
      rsvg_handle_render_document(handle, cr, &viewport, nullptr);
      g_object_unref(handle);
    }

    // The day curve, the rules, the day icons and the range bars over the sky.
    std::string weatherMarks(const WeatherCardData& card, WidgetSize size) {
      std::string body;
      const bool offline = card.state == WeatherState::Offline;
      std::string curve;
      std::optional<std::pair<float, float>> last;
      for (std::size_t i = 0; i < card.points.size(); ++i) {
        const auto y = curveY(card.points, i);
        if (!y.has_value()) {
          last.reset();
          continue;
        }
        const float x = kCurveFirstX + static_cast<float>(i) * kCurveStepX;
        if (!last.has_value()) {
          curve += std::format("M{} {}", x, *y);
        } else {
          const float middle = (last->first + x) * 0.5F;
          curve += std::format("C{} {} {} {} {} {}", middle, last->second, middle, *y, x, *y);
        }
        last = {x, *y};
      }
      if (!curve.empty()) {
        body += offline
            ? std::format(R"(<path d="{}" stroke="#fff" stroke-opacity=".6" stroke-width="1.5" stroke-dasharray="1 5"/>)", curve)
            : std::format(R"(<path d="{}" stroke="#fff" stroke-opacity=".9" stroke-width="1.5"/>)", curve);
      }
      if (!offline && card.points.size() > kWeatherNowPoint) {
        if (const auto y = curveY(card.points, kWeatherNowPoint); y.has_value()) {
          body += std::format(
              R"(<circle cx="{}" cy="{}" r="4" fill="#ffb84d"/>)",
              kCurveFirstX + static_cast<float>(kWeatherNowPoint) * kCurveStepX, *y
          );
        }
      }

      if (size != WidgetSize::Large || card.days.empty()) {
        return body;
      }
      body += R"(<rect x="20" y="164" width="296" height="1" fill="#fff" fill-opacity=".22"/>)";
      body += R"(<defs><linearGradient id="range" gradientUnits="userSpaceOnUse" x1="156" x2="272" y1="0" y2="0"><stop stop-color="#a9d4ff"/><stop offset="1" stop-color="#ffe3a0"/></linearGradient></defs>)";
      for (std::size_t i = 0; i < card.days.size(); ++i) {
        const WeatherDayRow& day = card.days[i];
        const float top = 172.0F + static_cast<float>(i) * 30.0F;
        body += std::format(R"svg(<g transform="translate(76 {})">{}</g>)svg", top + 6.0F, iconBody(day.icon));
        body += std::format(
            R"(<path d="M158 {0}H270" stroke="#fff" stroke-opacity=".28" stroke-width="3"/>)", top + 16.0F
        );
        if (day.to > day.from || day.to > 0.0F) {
          body += std::format(
              R"svg(<path d="M{} {}H{}" stroke="url(#range)" stroke-width="3"/>)svg", 158.0F + day.from * 112.0F, top + 16.0F,
              158.0F + day.to * 112.0F
          );
        }
      }
      return body;
    }

    // The art, centre-cropped to a square of at least `pixels`; null when it cannot be read.
    Surface loadArt(const std::string& path, int pixels) {
      if (path.empty()) {
        return nullptr;
      }
      const auto loaded = loadImageFile(path, pixels, true);
      if (!loaded || loaded->width <= 0 || loaded->height <= 0) {
        return nullptr;
      }
      Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, loaded->width, loaded->height));
      cairo_surface_flush(surface.get());
      auto* data = cairo_image_surface_get_data(surface.get());
      const int stride = cairo_image_surface_get_stride(surface.get());
      for (int y = 0; y < loaded->height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        for (int x = 0; x < loaded->width; ++x) {
          const std::size_t at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(loaded->width)
                                  + static_cast<std::size_t>(x))
              * 4U;
          const std::uint32_t alpha = loaded->rgba[at + 3];
          const auto premultiplied = [&](std::size_t channel) {
            return (static_cast<std::uint32_t>(loaded->rgba[at + channel]) * alpha + 127U) / 255U;
          };
          row[x] = (alpha << 24U) | (premultiplied(0) << 16U) | (premultiplied(1) << 8U) | premultiplied(2);
        }
      }
      cairo_surface_mark_dirty(surface.get());
      return surface;
    }

    // Draws the square art stretched over `square`, inside the current path.
    void fillArt(cairo_t* cr, cairo_surface_t* art, const Rect& square) {
      cairo_save(cr);
      cairo_clip_preserve(cr);
      cairo_translate(cr, square.x, square.y);
      const double side = cairo_image_surface_get_width(art);
      cairo_scale(cr, square.width / side, square.height / side);
      cairo_set_source_surface(cr, art, 0, 0);
      cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
      cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
      cairo_paint(cr);
      cairo_restore(cr);
      cairo_new_path(cr);
    }

    void roundedRect(cairo_t* cr, const Rect& rect, float radius) {
      const float r = std::min({radius, rect.width * 0.5F, rect.height * 0.5F});
      cairo_new_sub_path(cr);
      cairo_arc(cr, rect.x + rect.width - r, rect.y + r, r, -kPi * 0.5F, 0);
      cairo_arc(cr, rect.x + rect.width - r, rect.y + rect.height - r, r, 0, kPi * 0.5F);
      cairo_arc(cr, rect.x + r, rect.y + rect.height - r, r, kPi * 0.5F, kPi);
      cairo_arc(cr, rect.x + r, rect.y + r, r, kPi, kPi * 1.5F);
      cairo_close_path(cr);
    }

    // A CSS box shadow in the mockup's deep blue: offset, blur radius and opacity of a rounded rect.
    void dropShadow(Canvas& canvas, const Rect& rect, float radius, float dx, float dy, float blur, float opacity) {
      const float margin = blur + std::max(std::abs(dx), std::abs(dy));
      Canvas shape(
          {rect.x - margin, rect.y - margin, rect.width + 2.0F * margin, rect.height + 2.0F * margin}, canvas.scale
      );
      cairo_translate(*shape, dx, dy);
      roundedRect(*shape, rect, radius);
      source(*shape, rgb(0x000000));
      cairo_fill(*shape);
      cairo_surface_flush(shape.surface.get());

      const auto* data = cairo_image_surface_get_data(shape.surface.get());
      const int stride = cairo_image_surface_get_stride(shape.surface.get());
      std::vector<std::uint8_t> alpha(static_cast<std::size_t>(shape.width) * static_cast<std::size_t>(shape.height));
      for (int y = 0; y < shape.height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        for (int x = 0; x < shape.width; ++x) {
          alpha[static_cast<std::size_t>(y * shape.width + x)] = static_cast<std::uint8_t>(row[x] >> 24U);
        }
      }
      blurAlpha(alpha, shape.width, shape.height, static_cast<int>(std::lround(blur * canvas.scale)));

      const Surface mask(cairo_image_surface_create(CAIRO_FORMAT_A8, shape.width, shape.height));
      cairo_surface_flush(mask.get());
      auto* out = cairo_image_surface_get_data(mask.get());
      const int maskStride = cairo_image_surface_get_stride(mask.get());
      for (int y = 0; y < shape.height; ++y) {
        std::copy_n(alpha.data() + static_cast<std::ptrdiff_t>(y) * shape.width, shape.width,
                    out + static_cast<std::ptrdiff_t>(y) * maskStride);
      }
      cairo_surface_mark_dirty(mask.get());

      cairo_t* cr = *canvas;
      cairo_save(cr);
      // The shadow falls outside the shape only.
      cairo_rectangle(cr, rect.x - margin, rect.y - margin, rect.width + 2.0F * margin, rect.height + 2.0F * margin);
      roundedRect(cr, rect, radius);
      cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
      cairo_clip(cr);
      cairo_translate(cr, rect.x - margin, rect.y - margin);
      cairo_scale(cr, 1.0 / canvas.scale, 1.0 / canvas.scale);
      cairo_set_source_rgba(cr, 0.0, 4.0 / 255.0, 20.0 / 255.0, opacity);
      cairo_mask_surface(cr, mask.get(), 0, 0);
      cairo_restore(cr);
    }

    void insetRing(cairo_t* cr, const Rect& rect, float radius, float opacity) {
      source(cr, rgb(0xffffff), opacity);
      cairo_set_line_width(cr, 0.5);
      roundedRect(cr, {rect.x + 0.25F, rect.y + 0.25F, rect.width - 0.5F, rect.height - 0.5F}, radius - 0.25F);
      cairo_stroke(cr);
    }

    // The mockup's vinyl: grooves two units apart under two soft glints.
    void record(Canvas& canvas, float x, float y, float diameter) {
      const Rect box{x, y, diameter, diameter};
      dropShadow(canvas, box, diameter * 0.5F, 0.0F, 4.0F, 12.0F, 0.45F);

      Canvas disc(box, canvas.scale);
      cairo_surface_flush(disc.surface.get());
      auto* data = cairo_image_surface_get_data(disc.surface.get());
      const int stride = cairo_image_surface_get_stride(disc.surface.get());
      const float radius = static_cast<float>(disc.width) * 0.5F;
      const Rgb groove = rgb(0x15161b);
      const Rgb ridge = rgb(0x24262e);
      constexpr std::array<std::array<float, 2>, 8> kGlints{
          {{0.0F, 0.0F}, {0.08F, 0.0F}, {0.14F, 0.26F}, {0.21F, 0.0F}, {0.58F, 0.0F}, {0.64F, 0.20F}, {0.71F, 0.0F},
           {1.0F, 0.0F}}
      };
      for (int py = 0; py < disc.height; ++py) {
        auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::ptrdiff_t>(py) * stride);
        for (int px = 0; px < disc.width; ++px) {
          const float dx = static_cast<float>(px) + 0.5F - radius;
          const float dy = static_cast<float>(py) + 0.5F - radius;
          const float distance = std::hypot(dx, dy);
          const float coverage = std::clamp(radius - distance + 0.5F, 0.0F, 1.0F);
          if (coverage <= 0.0F) {
            continue;
          }
          // Averaged over the pixel, so the grooves do not beat against it.
          float mix = 0.0F;
          for (int sample = 0; sample < 4; ++sample) {
            const float offset = (static_cast<float>(sample) - 1.5F) * 0.25F;
            const float phase = std::fmod((distance + offset) / canvas.scale + 2.0F, 2.0F);
            mix += phase < 1.0F ? 0.0F : std::min((phase - 1.0F) * 2.0F, 1.0F);
          }
          mix *= 0.25F;
          float turn = std::atan2(dx, -dy) / (2.0F * kPi) - 20.0F / 360.0F;
          turn -= std::floor(turn);
          float glint = 0.0F;
          for (std::size_t i = 1; i < kGlints.size(); ++i) {
            if (turn <= kGlints[i][0]) {
              const float span = kGlints[i][0] - kGlints[i - 1][0];
              glint = std::lerp(kGlints[i - 1][1], kGlints[i][1], (turn - kGlints[i - 1][0]) / span);
              break;
            }
          }
          const auto channel = [&](float dark, float light) {
            const float value = std::lerp(std::lerp(dark, light, mix), 1.0F, glint);
            return static_cast<std::uint32_t>(value * coverage * 255.0F + 0.5F);
          };
          const auto alpha = static_cast<std::uint32_t>(coverage * 255.0F + 0.5F);
          row[px] = (alpha << 24U) | (channel(groove.r, ridge.r) << 16U) | (channel(groove.g, ridge.g) << 8U)
              | channel(groove.b, ridge.b);
        }
      }
      cairo_surface_mark_dirty(disc.surface.get());

      cairo_t* cr = *canvas;
      cairo_save(cr);
      cairo_translate(cr, x, y);
      cairo_scale(cr, 1.0 / canvas.scale, 1.0 / canvas.scale);
      cairo_set_source_surface(cr, disc.surface.get(), 0, 0);
      cairo_paint(cr);
      cairo_restore(cr);
      insetRing(cr, box, diameter * 0.5F, 0.30F);
    }

    void recordWithLabel(Canvas& canvas, float x, float y, float diameter, cairo_surface_t* art) {
      record(canvas, x, y, diameter);
      cairo_t* cr = *canvas;
      const float side = diameter * 0.4F;
      const Rect label{x + (diameter - side) * 0.5F, y + (diameter - side) * 0.5F, side, side};
      roundedRect(cr, label, side * 0.5F);
      if (art != nullptr) {
        // The art at 220 %, 30 % across and 40 % down, so the label shows a detail of it.
        const float zoomed = side * 2.2F;
        fillArt(cr, art, {label.x + (side - zoomed) * 0.3F, label.y + (side - zoomed) * 0.4F, zoomed, zoomed});
      } else {
        source(cr, rgb(0x3a3d49));
        cairo_fill(cr);
      }
      insetRing(cr, label, side * 0.5F, 0.40F);
    }

    // The cover shown while there is no art: CSS linear-gradient(145deg, #4a4e5c, #2f323d).
    void standIn(cairo_t* cr, const Rect& rect) {
      const float angle = 145.0F * kPi / 180.0F;
      const float length = std::abs(rect.width * std::sin(angle)) + std::abs(rect.height * std::cos(angle));
      const float cx = rect.x + rect.width * 0.5F;
      const float cy = rect.y + rect.height * 0.5F;
      const float dx = std::sin(angle) * length * 0.5F;
      const float dy = -std::cos(angle) * length * 0.5F;
      const Pattern pattern(cairo_pattern_create_linear(cx - dx, cy - dy, cx + dx, cy + dy));
      const std::array<Stop, 2> stops{{{0.0F, rgb(0x4a4e5c)}, {1.0F, rgb(0x2f323d)}}};
      addStops(pattern.get(), stops);
      cairo_set_source(cr, pattern.get());
      cairo_fill(cr);
    }

    // The art blurred by 17 units, more saturated and dimmed, filling the card.
    void albumColors(Canvas& canvas, cairo_surface_t* art, const CardUnits& units) {
      constexpr float kReach = 64.0F;
      constexpr float kShrink = 8.0F;
      const Rect area{-kReach, -kReach, units.width + 2.0F * kReach, units.height + 2.0F * kReach};
      Canvas small(area, 1.0F / kShrink);
      const Rect drawn{-50.0F, -50.0F, 436.0F, units.height + 100.0F};
      const float side = std::max(drawn.width, drawn.height);
      cairo_rectangle(*small, drawn.x, drawn.y, drawn.width, drawn.height);
      fillArt(
          *small, art,
          {drawn.x - (side - drawn.width) * 0.5F, drawn.y - (side - drawn.height) * 0.5F, side, side}
      );
      cairo_surface_flush(small.surface.get());

      auto* data = cairo_image_surface_get_data(small.surface.get());
      const auto stride = static_cast<std::size_t>(cairo_image_surface_get_stride(small.surface.get()));
      const std::size_t row = static_cast<std::size_t>(small.width) * 4U;
      std::vector<std::uint8_t> pixels(row * static_cast<std::size_t>(small.height));
      for (std::size_t y = 0; y < static_cast<std::size_t>(small.height); ++y) {
        std::copy_n(data + y * stride, row, pixels.data() + y * row);
      }
      blurRgba(pixels, small.width, small.height, static_cast<int>(std::lround(2.0F * 17.0F / kShrink)));
      constexpr float kSaturation = 1.35F;
      constexpr float kBrightness = 0.58F;
      for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const float b = pixels[i];
        const float g = pixels[i + 1];
        const float r = pixels[i + 2];
        const float grey = 0.213F * r + 0.715F * g + 0.072F * b;
        const float alpha = pixels[i + 3];
        const auto adjusted = [&](float channel) {
          return static_cast<std::uint8_t>(
              std::clamp((grey + (channel - grey) * kSaturation) * kBrightness, 0.0F, alpha) + 0.5F
          );
        };
        pixels[i] = adjusted(b);
        pixels[i + 1] = adjusted(g);
        pixels[i + 2] = adjusted(r);
      }
      for (std::size_t y = 0; y < static_cast<std::size_t>(small.height); ++y) {
        std::copy_n(pixels.data() + y * row, row, data + y * stride);
      }
      cairo_surface_mark_dirty(small.surface.get());

      cairo_t* cr = *canvas;
      cairo_save(cr);
      cairo_translate(cr, area.x, area.y);
      cairo_scale(cr, kShrink, kShrink);
      cairo_set_source_surface(cr, small.surface.get(), 0, 0);
      cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
      cairo_paint_with_alpha(cr, 0.88);
      cairo_restore(cr);
    }

    // The small card: the cover over the whole card, darkened where the lines stand.
    void paintSmallCover(Canvas& canvas, cairo_surface_t* art) {
      cairo_t* cr = *canvas;
      const Rect full{0, 0, 160, 160};
      cairo_rectangle(cr, full.x, full.y, full.width, full.height);
      if (art != nullptr) {
        fillArt(cr, art, full);
      } else {
        standIn(cr, full);
      }
      const std::array<Stop, 2> scrim{{{0.0F, rgb(0x080c18), 0.0F}, {1.0F, rgb(0x080c18), 0.72F}}};
      verticalGradient(cr, {0, 64, 160, 96}, scrim, 1.0F);
      // A light cover is darkened further under the lines, easing in over a long way so that no edge shows.
      const std::array<Rect, 1> lines{{{0, 110, 160, 50, 72.0F}}};
      holdContrast(canvas, lines, linear(kTextGround));
    }

  } // namespace

  CardUnits cardUnits(WidgetSize size) {
    switch (size) {
    case WidgetSize::Mini:
      return {72.0F, 72.0F};
    case WidgetSize::Small:
      return {160.0F, 160.0F};
    case WidgetSize::Medium:
      return {336.0F, 160.0F};
    case WidgetSize::Large:
      return {336.0F, 336.0F};
    }
    return {160.0F, 160.0F};
  }

  std::optional<float> curveY(const std::vector<WeatherPoint>& points, std::size_t index) {
    if (index >= points.size() || !points[index].degrees.has_value()) {
      return std::nullopt;
    }
    int lowest = *points[index].degrees;
    int highest = lowest;
    for (const WeatherPoint& point : points) {
      if (point.degrees.has_value()) {
        lowest = std::min(lowest, *point.degrees);
        highest = std::max(highest, *point.degrees);
      }
    }
    const float share = highest > lowest
        ? static_cast<float>(*points[index].degrees - lowest) / static_cast<float>(highest - lowest)
        : 0.5F;
    return 128.0F - share * 22.0F;
  }

  std::pair<float, float> sunCentre(WidgetSize size, const WeatherLines& lines) {
    const bool small = size == WidgetSize::Small;
    // The disc keeps clear of where the temperature's ground is held and, where there is room for both, of the
    // lines on the right.
    const float clearOfTemperature = temperatureRight(lines, size) + kGlyphFeather + kSunDisc;
    const float x = std::min(small ? 112.0F : 158.0F, linesLeft(lines, size) - 18.0F);
    return {
        std::min(std::max(x, clearOfTemperature), cardUnits(size).width - 8.0F),
        small ? 52.0F : 42.0F
    };
  }

  Raster paintWeather(const WeatherCardData& card, WidgetSize size, const WeatherLines& lines, float pixelsPerUnit) {
    const CardUnits units = cardUnits(size);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2.0F * kGroundInset, units.height - 2.0F * kGroundInset},
        pixelsPerUnit
    );
    const float limit = paintSky(canvas, card, size, lines);
    const std::vector<Rect> texts = weatherTexts(card, size, lines);
    holdContrast(canvas, texts, limit);
    if (card.night && card.state != WeatherState::Offline
        && (card.sky == SkyKind::Clear || card.sky == SkyKind::FewClouds || card.sky == SkyKind::PartlyCloudy)) {
      stars(*canvas, units.width);
    }
    drawSvg(*canvas, weatherMarks(card, size), units.width, units.height);
    return toRaster(canvas);
  }

  Raster paintMusic(const MusicPaint& paint, WidgetSize size, float pixelsPerUnit) {
    const CardUnits units = cardUnits(size);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2.0F * kGroundInset, units.height - 2.0F * kGroundInset},
        pixelsPerUnit
    );
    const bool large = size == WidgetSize::Large;
    const bool roomy = large && !paint.queued;
    const float cover = large ? (roomy ? 200.0F : 168.0F) : (size == WidgetSize::Small ? 160.0F : 128.0F);
    // The large record stands as far out of its cover as the card's right padding allows.
    const float record = large ? (roomy ? 180.0F : 152.0F) : 120.0F;
    // Enough pixels for the label's 220 % detail as well as the cover.
    const float detail = std::max(cover, record * 0.4F * 2.2F);
    const Surface art = loadArt(paint.artPath, static_cast<int>(std::ceil(detail * pixelsPerUnit)));

    if (size == WidgetSize::Small) {
      paintSmallCover(canvas, art.get());
      return toRaster(canvas);
    }

    if (art != nullptr) {
      albumColors(canvas, art.get(), units);
      // Held over the whole blurred ground, which shows no edge where a light cover was darkened.
      const std::array<Rect, 1> ground{{{0.0F, 0.0F, units.width, units.height}}};
      holdContrast(canvas, ground, linear(kTextGround));
    }

    if (large) {
      recordWithLabel(canvas, 136.0F, roomy ? 30.0F : 28.0F, record, art.get());
    } else {
      recordWithLabel(canvas, 76.0F, 20.0F, record, art.get());
    }
    const float at = large ? 20.0F : 16.0F;
    const Rect box{at, at, cover, cover};
    const float radius = 12.0F * paint.radiusScale;
    dropShadow(canvas, box, radius, large ? 6.0F : 4.0F, 2.0F, large ? 18.0F : 14.0F, large ? 0.45F : 0.42F);
    cairo_t* cr = *canvas;
    roundedRect(cr, box, radius);
    if (art != nullptr) {
      fillArt(cr, art.get(), box);
    } else {
      standIn(cr, box);
    }
    insetRing(cr, box, radius, art != nullptr ? 0.38F : 0.30F);
    return toRaster(canvas);
  }

  Raster paintMediaGlyph(MediaGlyph glyph, float units, float pixelsPerUnit, bool onWhite) {
    std::string_view shape;
    if (onWhite) {
      // The small card's button: 16 units, dark on white.
      shape = glyph == MediaGlyph::Pause
          ? R"(<rect x="4" y="3" width="3" height="10" rx="1" fill="#161a24"/><rect x="9" y="3" width="3" height="10" rx="1" fill="#161a24"/>)"
          : R"(<path d="M5 3.5v9l7.5-4.5Z" fill="#161a24" stroke="#161a24"/>)";
    } else {
      switch (glyph) {
      case MediaGlyph::Previous:
        shape = R"svg(<path d="M20 6.5v11L12.5 12ZM12 6.5v11L4.5 12Z" fill="url(#fade)" stroke="url(#fade)"/>)svg";
        break;
      case MediaGlyph::Play:
        shape = R"svg(<path d="M8 5.5v13l10.5-6.5Z" fill="url(#fade)" stroke="url(#fade)" stroke-width="1.5"/>)svg";
        break;
      case MediaGlyph::Pause:
        shape = R"svg(<rect x="6.5" y="5" width="4" height="14" rx="1.5" fill="url(#fade)"/><rect x="13.5" y="5" width="4" height="14" rx="1.5" fill="url(#fade)"/>)svg";
        break;
      case MediaGlyph::Next:
        shape = R"svg(<path d="M4 6.5v11l7.5-5.5ZM12 6.5v11l7.5-5.5Z" fill="url(#fade)" stroke="url(#fade)"/>)svg";
        break;
      }
    }
    const float view = onWhite ? 16.0F : 24.0F;
    Canvas canvas({0, 0, units, units}, pixelsPerUnit);
    cairo_scale(*canvas, units / view, units / view);
    drawSvg(
        *canvas,
        std::format(
            R"(<defs><linearGradient id="fade" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#fff"/><stop offset="1" stop-color="#fff" stop-opacity=".62"/></linearGradient></defs>{})",
            shape
        ),
        view, view
    );
    return toRaster(canvas);
  }

  Raster paintFocusGlow(int tick) {
    Canvas canvas({0, 0, kFocusCentre * 2.0F, kFocusCentre * 2.0F}, 0.5F);
    cairo_t* cr = *canvas;
    const float angle = static_cast<float>(tick) * 2.0F * kPi / kFocusTicks;
    const float x = kFocusCentre + std::sin(angle) * kFocusGlowRing;
    const float y = kFocusCentre - std::cos(angle) * kFocusGlowRing;
    const Pattern glow(cairo_pattern_create_radial(x, y, 0.0, x, y, kFocusGlowRadius));
    addStops(
        glow.get(),
        std::array{
            Stop{0.0F, rgb(0xffb84d), focusGlowAlpha(0.0F)},
            Stop{0.35F, rgb(0xff963c), focusGlowAlpha(0.35F * kFocusGlowRadius)},
            Stop{1.0F, rgb(0xff8c32), 0.0F},
        }
    );
    cairo_set_source(cr, glow.get());
    cairo_paint(cr);
    return toRaster(canvas);
  }

  Raster paintDayTimeline(const std::vector<TimelineBar>& bars, int hours, float pixelsPerUnit) {
    const CardUnits units = cardUnits(WidgetSize::Medium);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2 * kGroundInset, units.height - 2 * kGroundInset}, pixelsPerUnit
    );
    cairo_t* cr = *canvas;
    // Forty-eight ticks for any span, a long one on each hour.
    constexpr int kTicks = 48;
    const int perHour = std::max(1, kTicks / std::max(1, hours));
    const Rgb white = rgb(0xffffff);
    cairo_set_line_width(cr, 1.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int i = 0; i <= kTicks; ++i) {
      const bool major = i % perHour == 0;
      const float x = kTimelineX + static_cast<float>(i) * kTimelineWidth / kTicks;
      source(cr, white, major ? 0.7F : 0.34F);
      cairo_move_to(cr, x, kTimelineY + (major ? 20.0F : 26.0F));
      cairo_line_to(cr, x, kTimelineY + 32.0F);
      cairo_stroke(cr);
    }
    for (const TimelineBar& bar : bars) {
      const float width = std::max(4.0F, (bar.to - bar.from) * kTimelineWidth);
      roundedRect(cr, {kTimelineX + bar.from * kTimelineWidth, kTimelineY + 4.0F, width, 8.0F}, 2.0F);
      source(cr, {bar.color.r, bar.color.g, bar.color.b});
      cairo_fill(cr);
    }
    return toRaster(canvas);
  }

  Raster paintBatteryCurve(const BatteryCurve& curve, float height, float pixelsPerUnit) {
    const CardUnits units = cardUnits(WidgetSize::Large);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2 * kGroundInset, units.height - 2 * kGroundInset}, pixelsPerUnit
    );
    cairo_t* cr = *canvas;
    const Rgb white = rgb(0xffffff);
    const float base = kChargeY + height;
    const auto x = [](float place) { return kChargeX + place * kChargeWidth; };
    const auto y = [height](float level) { return kChargeY + (1.0F - level) * height; };

    source(cr, white, 0.25F);
    cairo_rectangle(cr, kChargeX, base, kChargeWidth, 1.0);
    cairo_fill(cr);

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (curve.past.size() >= 2) {
      const auto line = [&] {
        cairo_move_to(cr, x(curve.past.front().first), y(curve.past.front().second));
        for (const auto& [place, level] : curve.past) {
          cairo_line_to(cr, x(place), y(level));
        }
      };
      line();
      cairo_line_to(cr, x(curve.past.back().first), base);
      cairo_line_to(cr, x(curve.past.front().first), base);
      cairo_close_path(cr);
      const std::array<Stop, 2> fill{{{0.0F, white, 0.30F}, {1.0F, white, 0.0F}}};
      const Pattern gradient(cairo_pattern_create_linear(0, kChargeY, 0, base));
      addStops(gradient.get(), fill);
      cairo_set_source(cr, gradient.get());
      cairo_fill(cr);
      line();
      source(cr, white);
      cairo_set_line_width(cr, 1.75);
      cairo_stroke(cr);
    }
    if (curve.ahead.has_value()) {
      const std::array<double, 2> dashes{1.0, 5.0};
      cairo_set_dash(cr, dashes.data(), static_cast<int>(dashes.size()), 0.0);
      cairo_move_to(cr, x(kBatteryNowAt), y(curve.level));
      cairo_line_to(cr, x(curve.ahead->first), y(curve.ahead->second));
      source(cr, white, 0.6F);
      cairo_set_line_width(cr, 1.5);
      cairo_stroke(cr);
      cairo_set_dash(cr, nullptr, 0, 0.0);
    }
    cairo_arc(cr, x(kBatteryNowAt), y(curve.level), 4.0, 0.0, 2.0 * std::numbers::pi);
    source(cr, rgb(0xffb84d));
    cairo_fill(cr);
    return toRaster(canvas);
  }

  float systemDialX(std::size_t index, std::size_t count) {
    const float width = cardUnits(WidgetSize::Medium).width;
    const float step = (width - 32.0F) / static_cast<float>(std::max<std::size_t>(count, 1));
    return 16.0F + (static_cast<float>(index) + 0.5F) * step;
  }

  Raster paintSystem(const SystemCardData& card, WidgetSize size, float pixelsPerUnit) {
    const CardUnits units = cardUnits(size);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2 * kGroundInset, units.height - 2 * kGroundInset}, pixelsPerUnit
    );
    cairo_t* cr = *canvas;
    const Rgb white = rgb(0xffffff);
    const Rgb amber = rgb(0xffb84d);
    constexpr float kRing = 34.0F;
    constexpr float kStroke = 7.0F;
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, kStroke);
    for (std::size_t i = 0; i < card.meters.size(); ++i) {
      const float x = systemDialX(i, card.meters.size());
      cairo_new_sub_path(cr);
      cairo_arc(cr, x, kSystemDialY, kRing, 0.0, 2.0 * kPi);
      source(cr, white, 0.22F);
      cairo_stroke(cr);
      if (card.meters[i].level > 0.0F) {
        cairo_arc(cr, x, kSystemDialY, kRing, -0.5 * kPi, (2.0F * card.meters[i].level - 0.5F) * kPi);
        source(cr, card.meters[i].high ? amber : white);
        cairo_stroke(cr);
      }
    }
    if (size != WidgetSize::Large) {
      return toRaster(canvas);
    }

    constexpr float kLeft = 20.0F;
    constexpr float kAcross = 296.0F;
    constexpr float kTop = 190.0F;
    constexpr float kUp = 96.0F;
    constexpr float kBase = kTop + kUp;
    source(cr, white, 0.2F);
    cairo_rectangle(cr, kLeft, 152.0, kAcross, 1.0);
    cairo_fill(cr);
    for (int line = 0; line <= 2; ++line) {
      source(cr, white, line == 2 ? 0.25F : 0.12F);
      cairo_rectangle(cr, kLeft, kTop + static_cast<float>(line) * kUp * 0.5F, kAcross, 1.0);
      cairo_fill(cr);
    }
    // Each line's name lies beside a dot of its ink.
    cairo_arc(cr, 24.0, 172.0, 4.0, 0.0, 2.0 * kPi);
    source(cr, white);
    cairo_fill(cr);

    if (card.history.size() < 2) {
      return toRaster(canvas);
    }
    // The newest reading stands at the right edge, and a short history does not reach the left one.
    constexpr float kReadings = 59.0F;
    const float first = kReadings - static_cast<float>(card.history.size() - 1);
    const auto trace = [&](float SystemReading::* value) {
      for (std::size_t i = 0; i < card.history.size(); ++i) {
        const float x = kLeft + (first + static_cast<float>(i)) * kAcross / kReadings;
        const float y = kBase - std::clamp(card.history[i].*value, 0.0F, 1.0F) * kUp;
        i == 0 ? cairo_move_to(cr, x, y) : cairo_line_to(cr, x, y);
      }
    };
    trace(&SystemReading::cpu);
    cairo_line_to(cr, kLeft + kAcross, kBase);
    cairo_line_to(cr, kLeft + first * kAcross / kReadings, kBase);
    cairo_close_path(cr);
    const std::array<Stop, 2> fill{{{0.0F, white, 0.34F}, {1.0F, white, 0.04F}}};
    const Pattern gradient(cairo_pattern_create_linear(0, kTop, 0, kBase));
    addStops(gradient.get(), fill);
    cairo_set_source(cr, gradient.get());
    cairo_fill(cr);
    trace(&SystemReading::cpu);
    source(cr, white);
    cairo_set_line_width(cr, 1.75);
    cairo_stroke(cr);
    trace(&SystemReading::memory);
    const std::array<double, 2> dashes{4.0, 4.0};
    cairo_set_dash(cr, dashes.data(), static_cast<int>(dashes.size()), 0.0);
    source(cr, white, 0.7F);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
    return toRaster(canvas);
  }

  DialPlace dialPlace(std::size_t index, std::size_t count) {
    if (count <= 1) {
      return {80.0F, 66.0F, 52.0F};
    }
    const float step = cardUnits(WidgetSize::Medium).width / static_cast<float>(count);
    return {(static_cast<float>(index) + 0.5F) * step, 56.0F, 38.0F};
  }

  Raster paintDials(const std::vector<WorldClockFace>& faces, WidgetSize size, float pixelsPerUnit) {
    const CardUnits units = cardUnits(size);
    Canvas canvas(
        {kGroundInset, kGroundInset, units.width - 2 * kGroundInset, units.height - 2 * kGroundInset}, pixelsPerUnit
    );
    cairo_t* cr = *canvas;
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (std::size_t i = 0; i < faces.size(); ++i) {
      const WorldClockFace& face = faces[i];
      const DialPlace place = dialPlace(i, faces.size());
      const Rgb ground = face.night ? rgb(0x14171f) : rgb(0xffffff);
      const Rgb ink = face.night ? rgb(0xffffff) : rgb(0x14171f);
      const float r = place.radius;
      cairo_new_sub_path(cr);
      cairo_arc(cr, place.x, place.y, r, 0.0, 2.0 * kPi);
      source(cr, ground, face.night ? 0.86F : 0.94F);
      cairo_fill(cr);
      const auto line = [&](float angle, float from, float to, float width, const Rgb& color, float alpha) {
        const float x = std::sin(angle);
        const float y = -std::cos(angle);
        cairo_move_to(cr, place.x + x * from, place.y + y * from);
        cairo_line_to(cr, place.x + x * to, place.y + y * to);
        source(cr, color, alpha);
        cairo_set_line_width(cr, width);
        cairo_stroke(cr);
      };
      for (int hour = 0; hour < 12; ++hour) {
        const bool quarter = hour % 3 == 0;
        line(
            static_cast<float>(hour) * kPi / 6.0F, r * (quarter ? 0.78F : 0.84F), r * 0.90F, r * (quarter ? 0.05F : 0.03F),
            ink, quarter ? 0.9F : 0.5F
        );
      }
      const float minutes = static_cast<float>(face.minute);
      const float hours = static_cast<float>(face.hour % 12) + minutes / 60.0F;
      line(hours * kPi / 6.0F, 0.0F, r * 0.48F, r * 0.09F, ink, 1.0F);
      line(minutes * kPi / 30.0F, 0.0F, r * 0.72F, r * 0.065F, ink, 1.0F);
      cairo_arc(cr, place.x, place.y, r * 0.075F, 0.0, 2.0 * kPi);
      source(cr, rgb(0xffb84d));
      cairo_fill(cr);
    }
    return toRaster(canvas);
  }

} // namespace desktop_cards
