#include "shell/desktop/cards/photo_paint.h"

#include "render/core/image_file_loader.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace desktop_cards {

  namespace {

    // Mockup `kind:'art'` parameters (desktop-widgets-glass.js).
    constexpr float kBevel = 14.0F;
    constexpr float kRefract = 10.0F;
    constexpr float kRim = 0.85F;
    constexpr float kSmooth = 2.0F;
    constexpr double kInf = 1e20;
    constexpr int kMinDecodeTarget = 64;
    constexpr int kMaxDecodeTarget = 4096;

    struct SurfaceDeleter {
      void operator()(cairo_surface_t* surface) const { cairo_surface_destroy(surface); }
    };
    struct ContextDeleter {
      void operator()(cairo_t* cr) const { cairo_destroy(cr); }
    };
    using Surface = std::unique_ptr<cairo_surface_t, SurfaceDeleter>;
    using Context = std::unique_ptr<cairo_t, ContextDeleter>;

    void traceMask(cairo_t* cr, const PhotoMaskPath& mask) {
      cairo_new_path(cr);
      for (const PhotoPathOp& op : mask.ops) {
        switch (op.kind) {
        case PhotoPathOp::Kind::MoveTo:
          cairo_move_to(cr, op.to.x, op.to.y);
          break;
        case PhotoPathOp::Kind::LineTo:
          cairo_line_to(cr, op.to.x, op.to.y);
          break;
        case PhotoPathOp::Kind::QuadTo: {
          double x0 = 0.0;
          double y0 = 0.0;
          cairo_get_current_point(cr, &x0, &y0);
          const double cx = op.c1.x;
          const double cy = op.c1.y;
          const double x3 = op.to.x;
          const double y3 = op.to.y;
          cairo_curve_to(
              cr, x0 + (2.0 / 3.0) * (cx - x0), y0 + (2.0 / 3.0) * (cy - y0),
              x3 + (2.0 / 3.0) * (cx - x3), y3 + (2.0 / 3.0) * (cy - y3), x3, y3
          );
          break;
        }
        case PhotoPathOp::Kind::CubicTo:
          cairo_curve_to(cr, op.c1.x, op.c1.y, op.c2.x, op.c2.y, op.to.x, op.to.y);
          break;
        case PhotoPathOp::Kind::Close:
          cairo_close_path(cr);
          break;
        }
      }
    }

    // 1D squared Euclidean distance transform (Felzenszwalb-Huttenlocher), matching edt1 in the mockup.
    void edt1(
        const double* f, int n, double* d, std::vector<int>& v, std::vector<double>& z
    ) {
      int k = 0;
      v[0] = 0;
      z[0] = -kInf;
      z[1] = kInf;
      for (int q = 1; q < n; ++q) {
        double s = 0.0;
        do {
          const int r = v[static_cast<std::size_t>(k)];
          s = (f[q] - f[r] + static_cast<double>(q) * q - static_cast<double>(r) * r) / (2.0 * (q - r));
        } while (s <= z[static_cast<std::size_t>(k)] && --k > -1);
        ++k;
        v[static_cast<std::size_t>(k)] = q;
        z[static_cast<std::size_t>(k)] = s;
        z[static_cast<std::size_t>(k + 1)] = kInf;
      }
      k = 0;
      for (int q = 0; q < n; ++q) {
        while (z[static_cast<std::size_t>(k + 1)] < q) {
          ++k;
        }
        const int r = v[static_cast<std::size_t>(k)];
        const double diff = static_cast<double>(q - r);
        d[q] = f[r] + diff * diff;
      }
    }

    // Inner distance in pixels, with a 1-pixel zero border around `alpha` so edges on the canvas boundary bevel.
    std::vector<float> innerDistance(const std::vector<std::uint8_t>& alpha, int w, int h) {
      const int pw = w + 2;
      const int ph = h + 2;
      const std::size_t total = static_cast<std::size_t>(pw) * static_cast<std::size_t>(ph);
      std::vector<double> g(total, 0.0);
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          const float a = static_cast<float>(alpha[static_cast<std::size_t>(y * w + x)]) / 255.0F;
          const double value = a >= 1.0F ? kInf : (a <= 0.0F ? 0.0 : std::pow(std::max(0.0, a - 0.5), 2.0));
          g[static_cast<std::size_t>((y + 1) * pw + (x + 1))] = value;
        }
      }

      const int maxN = std::max(pw, ph);
      std::vector<double> f(static_cast<std::size_t>(maxN));
      std::vector<double> d(static_cast<std::size_t>(maxN));
      std::vector<int> v(static_cast<std::size_t>(maxN));
      std::vector<double> z(static_cast<std::size_t>(maxN + 1));

      for (int x = 0; x < pw; ++x) {
        for (int y = 0; y < ph; ++y) {
          f[static_cast<std::size_t>(y)] = g[static_cast<std::size_t>(y * pw + x)];
        }
        edt1(f.data(), ph, d.data(), v, z);
        for (int y = 0; y < ph; ++y) {
          g[static_cast<std::size_t>(y * pw + x)] = d[static_cast<std::size_t>(y)];
        }
      }
      for (int y = 0; y < ph; ++y) {
        for (int x = 0; x < pw; ++x) {
          f[static_cast<std::size_t>(x)] = g[static_cast<std::size_t>(y * pw + x)];
        }
        edt1(f.data(), pw, d.data(), v, z);
        for (int x = 0; x < pw; ++x) {
          g[static_cast<std::size_t>(y * pw + x)] = std::sqrt(d[static_cast<std::size_t>(x)]);
        }
      }

      std::vector<float> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          out[static_cast<std::size_t>(y * w + x)] =
              static_cast<float>(g[static_cast<std::size_t>((y + 1) * pw + (x + 1))]);
        }
      }
      return out;
    }

    std::vector<float> boxBlurField(const std::vector<float>& src, int w, int h, int radius) {
      if (radius < 1) {
        return src;
      }
      std::vector<float> tmp(src.size());
      std::vector<float> out(src.size());
      const float inv = 1.0F / static_cast<float>(2 * radius + 1);
      for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y * w);
        float sum = 0.0F;
        for (int x = -radius; x <= radius; ++x) {
          sum += src[row + static_cast<std::size_t>(std::clamp(x, 0, w - 1))];
        }
        for (int x = 0; x < w; ++x) {
          tmp[row + static_cast<std::size_t>(x)] = sum * inv;
          sum += src[row + static_cast<std::size_t>(std::min(w - 1, x + radius + 1))]
              - src[row + static_cast<std::size_t>(std::max(0, x - radius))];
        }
      }
      for (int x = 0; x < w; ++x) {
        float sum = 0.0F;
        for (int y = -radius; y <= radius; ++y) {
          sum += tmp[static_cast<std::size_t>(std::clamp(y, 0, h - 1) * w + x)];
        }
        for (int y = 0; y < h; ++y) {
          out[static_cast<std::size_t>(y * w + x)] = sum * inv;
          sum += tmp[static_cast<std::size_t>(std::min(h - 1, y + radius + 1) * w + x)]
              - tmp[static_cast<std::size_t>(std::max(0, y - radius) * w + x)];
        }
      }
      return out;
    }

    float sampleChannel(const std::vector<std::uint8_t>& rgba, int w, int h, float fx, float fy, int ch) {
      const float maxX = std::max(0.0F, static_cast<float>(w) - 1.001F);
      const float maxY = std::max(0.0F, static_cast<float>(h) - 1.001F);
      fx = std::clamp(fx, 0.0F, maxX);
      fy = std::clamp(fy, 0.0F, maxY);
      const int ix = static_cast<int>(fx);
      const int iy = static_cast<int>(fy);
      const float u = fx - static_cast<float>(ix);
      const float v = fy - static_cast<float>(iy);
      const int ix1 = std::min(w - 1, ix + 1);
      const int iy1 = std::min(h - 1, iy + 1);
      const std::size_t j00 = static_cast<std::size_t>((iy * w + ix) * 4 + ch);
      const std::size_t j10 = static_cast<std::size_t>((iy * w + ix1) * 4 + ch);
      const std::size_t j01 = static_cast<std::size_t>((iy1 * w + ix) * 4 + ch);
      const std::size_t j11 = static_cast<std::size_t>((iy1 * w + ix1) * 4 + ch);
      const float top = static_cast<float>(rgba[j00]) * (1.0F - u) + static_cast<float>(rgba[j10]) * u;
      const float bot = static_cast<float>(rgba[j01]) * (1.0F - u) + static_cast<float>(rgba[j11]) * u;
      return top * (1.0F - v) + bot * v;
    }

    Surface toCairoSurface(const LoadedImageFile& image) {
      Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, image.width, image.height));
      cairo_surface_flush(surface.get());
      auto* dst = cairo_image_surface_get_data(surface.get());
      const int stride = cairo_image_surface_get_stride(surface.get());
      for (int y = 0; y < image.height; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(dst + static_cast<std::ptrdiff_t>(y) * stride);
        const std::size_t srcRow = static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) * 4U;
        for (int x = 0; x < image.width; ++x) {
          const std::size_t at = srcRow + static_cast<std::size_t>(x) * 4U;
          const std::uint32_t a = image.rgba[at + 3];
          const auto premul = [&](std::size_t ch) {
            return (static_cast<std::uint32_t>(image.rgba[at + ch]) * a + 127U) / 255U;
          };
          row[x] = (a << 24U) | (premul(0) << 16U) | (premul(1) << 8U) | premul(2);
        }
      }
      cairo_surface_mark_dirty(surface.get());
      return surface;
    }

    std::vector<std::uint8_t> toStraightRgba(cairo_surface_t* surface, int w, int h) {
      cairo_surface_flush(surface);
      const auto* data = cairo_image_surface_get_data(surface);
      const int stride = cairo_image_surface_get_stride(surface);
      std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
      for (int y = 0; y < h; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data + static_cast<std::ptrdiff_t>(y) * stride);
        std::size_t out = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4U;
        for (int x = 0; x < w; ++x, out += 4) {
          const std::uint32_t px = row[x];
          const std::uint32_t a = px >> 24U;
          const auto straight = [a](std::uint32_t c) {
            return static_cast<std::uint8_t>(a == 0 ? 0 : std::min(255U, (c * 255U + a / 2U) / a));
          };
          rgba[out + 0] = straight((px >> 16U) & 0xFFU);
          rgba[out + 1] = straight((px >> 8U) & 0xFFU);
          rgba[out + 2] = straight(px & 0xFFU);
          rgba[out + 3] = static_cast<std::uint8_t>(a);
        }
      }
      return rgba;
    }

  } // namespace

  Raster paintPhoto(const PhotoPaint& paint, desktop_widgets::WidgetSize size, float pixelsPerUnit) {
    if (paint.path.empty() || !(pixelsPerUnit > 0.0F)) {
      return {};
    }
    const CardUnits units = cardUnits(size);
    const int w = std::max(1, static_cast<int>(std::lround(units.width * pixelsPerUnit)));
    const int h = std::max(1, static_cast<int>(std::lround(units.height * pixelsPerUnit)));
    const float zoom = std::isfinite(paint.crop.zoom) ? std::clamp(paint.crop.zoom, kMinPhotoZoom, kMaxPhotoZoom) : 1.0F;
    const int targetSize = std::clamp(
        static_cast<int>(std::ceil(static_cast<float>(std::max(w, h)) * zoom * 2.0F)), kMinDecodeTarget,
        kMaxDecodeTarget
    );

    const auto loaded = loadImageFile(paint.path, targetSize, false);
    if (!loaded || loaded->width <= 0 || loaded->height <= 0 || loaded->rgba.empty()) {
      return {};
    }

    const PhotoMaskPath mask = photoMaskPath(paint.shape, units.width, units.height, paint.radiusScale);
    if (mask.ops.empty() || !(mask.bounds.width > 0.0F) || !(mask.bounds.height > 0.0F)) {
      return {};
    }

    // Rasterize the shape mask alpha at drawn pixel resolution.
    Surface maskSurface(cairo_image_surface_create(CAIRO_FORMAT_A8, w, h));
    Context maskCr(cairo_create(maskSurface.get()));
    cairo_scale(maskCr.get(), pixelsPerUnit, pixelsPerUnit);
    traceMask(maskCr.get(), mask);
    cairo_set_source_rgba(maskCr.get(), 1.0, 1.0, 1.0, 1.0);
    cairo_fill(maskCr.get());
    cairo_surface_flush(maskSurface.get());

    const auto* maskData = cairo_image_surface_get_data(maskSurface.get());
    const int maskStride = cairo_image_surface_get_stride(maskSurface.get());
    std::vector<std::uint8_t> alpha(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
      std::copy_n(maskData + static_cast<std::ptrdiff_t>(y) * maskStride, w, alpha.data() + y * w);
    }

    // Draw the cropped picture across the mask bounds.
    const PhotoRect draw =
        clampPhotoCrop(paint.crop, loaded->width, loaded->height, mask.bounds.width, mask.bounds.height);
    Surface artSurface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h));
    Context artCr(cairo_create(artSurface.get()));
    Surface sourceSurface = toCairoSurface(*loaded);
    cairo_scale(artCr.get(), pixelsPerUnit, pixelsPerUnit);
    cairo_translate(artCr.get(), mask.bounds.x + draw.x, mask.bounds.y + draw.y);
    cairo_scale(
        artCr.get(), draw.width / static_cast<float>(loaded->width), draw.height / static_cast<float>(loaded->height)
    );
    cairo_set_source_surface(artCr.get(), sourceSurface.get(), 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(artCr.get()), CAIRO_FILTER_GOOD);
    cairo_pattern_set_extend(cairo_get_source(artCr.get()), CAIRO_EXTEND_PAD);
    cairo_paint(artCr.get());
    const std::vector<std::uint8_t> art = toStraightRgba(artSurface.get(), w, h);

    // Distance field for bevel refraction and rim lighting (matching `kind:'art'` in desktop-widgets-glass.js).
    const std::vector<float> raw = innerDistance(alpha, w, h);
    const int smoothR = std::max(0, static_cast<int>(std::lround(kSmooth * pixelsPerUnit * 0.5F)));
    const std::vector<float> d = boxBlurField(boxBlurField(raw, w, h, smoothR), w, h, smoothR);

    Raster out;
    out.width = w;
    out.height = h;
    out.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U, 0);

    for (int y = 0; y < h; ++y) {
      const int yPrev = std::max(0, y - 1);
      const int yNext = std::min(h - 1, y + 1);
      for (int x = 0; x < w; ++x) {
        const std::size_t i = static_cast<std::size_t>(y * w + x);
        const std::uint8_t maskA = alpha[i];
        if (maskA == 0) {
          continue;
        }
        const int xPrev = std::max(0, x - 1);
        const int xNext = std::min(w - 1, x + 1);

        const float dd = raw[i] / pixelsPerUnit;
        const float ds = d[i] / pixelsPerUnit;
        float nx = d[static_cast<std::size_t>(y * w + xNext)] - d[static_cast<std::size_t>(y * w + xPrev)];
        float ny = d[static_cast<std::size_t>(yNext * w + x)] - d[static_cast<std::size_t>(yPrev * w + x)];
        const float nl = std::hypot(nx, ny);
        const float invNl = nl > 0.0F ? 1.0F / nl : 1.0F;
        const float nm = std::min(1.0F, nl * 0.9F);
        nx *= invNl;
        ny *= invNl;

        const float e = 1.0F - std::min(1.0F, ds / kBevel);
        const float lens = (1.0F - std::sqrt(std::max(0.0F, 1.0F - e * e))) * nm;
        const float sx = nx * kRefract * pixelsPerUnit * lens;
        const float sy = ny * kRefract * pixelsPerUnit * lens;

        const float nd = nx * 0.45F + ny * 0.89F;
        const float edgeT = std::max(0.0F, dd - 0.35F) / 0.85F;
        const float edge = std::exp(-(edgeT * edgeT));
        const float soft = std::exp(-dd / (kBevel * 0.32F));
        const float key = std::pow(std::max(0.0F, nd), 1.4F);
        const float back = std::pow(std::max(0.0F, -nd), 1.8F);
        const float li = std::min(
            0.96F, kRim * (edge * (0.20F + 0.80F * key + 0.55F * back) + soft * (0.20F * key + 0.13F * back))
        );
        const float shade = soft * (1.0F - edge) * 0.16F * std::max(0.0F, -nd);

        const std::size_t o = i * 4U;
        for (int ch = 0; ch < 3; ++ch) {
          const float ca = 0.93F + static_cast<float>(ch) * 0.07F;
          float col = sampleChannel(art, w, h, static_cast<float>(x) + sx * ca, static_cast<float>(y) + sy * ca, ch);
          col *= (1.0F - shade);
          col += (255.0F - col) * li;
          out.rgba[o + static_cast<std::size_t>(ch)] =
              static_cast<std::uint8_t>(std::clamp(std::lround(col), 0L, 255L));
        }
        const float artA = sampleChannel(art, w, h, static_cast<float>(x) + sx, static_cast<float>(y) + sy, 3);
        const std::uint8_t combinedA =
            static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(maskA) * (artA / 255.0F)), 0L, 255L));
        out.rgba[o + 3] = combinedA == 0 && li > 0.01F
            ? static_cast<std::uint8_t>(std::clamp(std::lround(static_cast<float>(maskA) * li), 0L, 255L))
            : combinedA;
      }
    }
    return out;
  }

  Raster paintPhotoDashedFrame(desktop_widgets::WidgetSize size, float pixelsPerUnit) {
    constexpr float kInset = 12.75F;
    constexpr float kRadius = 12.0F;
    constexpr float kStroke = 1.5F;
    const CardUnits units = cardUnits(size);
    return paintDashedFrame(
        {.width = units.width, .height = units.height, .inset = kInset, .radius = kRadius, .stroke = kStroke,
         .alpha = 0.6F},
        pixelsPerUnit
    );
  }

  Raster paintDashedFrame(const DashedFrame& frame, float pixelsPerUnit) {
    if (!(pixelsPerUnit > 0.0F)) {
      return {};
    }
    const int w = std::max(1, static_cast<int>(std::lround(frame.width * pixelsPerUnit)));
    const int h = std::max(1, static_cast<int>(std::lround(frame.height * pixelsPerUnit)));
    Surface surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h));
    Context cr(cairo_create(surface.get()));
    cairo_scale(cr.get(), pixelsPerUnit, pixelsPerUnit);

    const float rx = frame.inset;
    const float ry = frame.inset;
    const float rw = std::max(1.0F, frame.width - 2.0F * frame.inset);
    const float rh = std::max(1.0F, frame.height - 2.0F * frame.inset);
    const float r = std::min({frame.radius, rw * 0.5F, rh * 0.5F});
    constexpr double kHalfPi = 1.5707963267948966;

    cairo_new_sub_path(cr.get());
    cairo_arc(cr.get(), rx + rw - r, ry + r, r, -kHalfPi, 0.0);
    cairo_arc(cr.get(), rx + rw - r, ry + rh - r, r, 0.0, kHalfPi);
    cairo_arc(cr.get(), rx + r, ry + rh - r, r, kHalfPi, 2.0 * kHalfPi);
    cairo_arc(cr.get(), rx + r, ry + r, r, 2.0 * kHalfPi, 3.0 * kHalfPi);
    cairo_close_path(cr.get());

    const std::array<double, 2> dash{3.0, 3.0};
    cairo_set_dash(cr.get(), dash.data(), static_cast<int>(dash.size()), 0.0);
    cairo_set_line_width(cr.get(), frame.stroke);
    cairo_set_source_rgba(cr.get(), 1.0, 1.0, 1.0, frame.alpha);
    cairo_stroke(cr.get());

    return Raster{.rgba = toStraightRgba(surface.get(), w, h), .width = w, .height = h};
  }

} // namespace desktop_cards
