#include "markup/annotation_raster.h"

#include "markup/annotation_redact.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <pango/pangocairo.h>
#include <string>
#include <utility>

namespace markup {
  namespace {

    constexpr const char* kTextFontFamily = "Inter Variable,Sans Semi-Bold";
    constexpr double kHighlighterAlpha = 0.45;
    // The soft shapes of a blur mark, of its size, and the smallest cell that keeps
    // its rough color (logical px).
    constexpr double kGrainShare = 0.45;
    constexpr double kRedactCell = 96.0;
    // Text stands on a round label of its color: the room around it, in font sizes.
    constexpr double kLabelSide = 0.85;
    constexpr double kLabelAbove = 0.42;
    // The ring of a number, of its radius.
    constexpr double kRing = 0.13;

    struct TextMetrics {
      double left = 0.0; // relative to the anchor x
      double top = 0.0;  // relative to the anchor y (baseline), negative above it
      double width = 0.0;
      double height = 0.0;
    };

    [[nodiscard]] PangoFontDescription* makeTextFont(double sizePx) {
      PangoFontDescription* font = pango_font_description_from_string(kTextFontFamily);
      pango_font_description_set_absolute_size(font, std::max(1.0, sizePx) * PANGO_SCALE);
      return font;
    }

    void applyTextLayout(PangoLayout* layout, const Annotation& annotation) {
      PangoFontDescription* font = makeTextFont(annotation.width);
      pango_layout_set_font_description(layout, font);
      pango_font_description_free(font);
      pango_layout_set_single_paragraph_mode(layout, TRUE);
      pango_layout_set_text(layout, annotation.text.c_str(), -1);
    }

    [[nodiscard]] TextMetrics measureTextUncached(const Annotation& annotation) {
      cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
      cairo_t* cr = cairo_create(surface);
      PangoLayout* layout = pango_cairo_create_layout(cr);
      applyTextLayout(layout, annotation);

      int layoutWidth = 0;
      int layoutHeight = 0;
      pango_layout_get_pixel_size(layout, &layoutWidth, &layoutHeight);
      const double baseline = static_cast<double>(pango_layout_get_baseline(layout)) / PANGO_SCALE;

      g_object_unref(layout);
      cairo_destroy(cr);
      cairo_surface_destroy(surface);

      return TextMetrics{
          .left = 0.0,
          .top = -baseline,
          .width = static_cast<double>(layoutWidth),
          .height = static_cast<double>(layoutHeight),
      };
    }

    [[nodiscard]] TextMetrics textMetrics(const Annotation& annotation) {
      // Pango measurement dominates hit testing and dirty-rect math during a text
      // edit, so results are memoized per (content, font size). One for each
      // thread: the picture is saved on a worker while the window goes on.
      thread_local std::map<std::pair<std::string, double>, TextMetrics> cache;
      const auto key = std::pair<std::string, double>(annotation.text, annotation.width);
      const auto it = cache.find(key);
      if (it != cache.end()) {
        return it->second;
      }
      if (cache.size() > 512) {
        cache.clear();
      }
      const TextMetrics metrics = measureTextUncached(annotation);
      cache.emplace(key, metrics);
      return metrics;
    }

    void setSourceColor(cairo_t* cr, const AnnotationColor& color, double alphaOverride) {
      cairo_set_source_rgba(cr, color.r, color.g, color.b, alphaOverride);
    }

    // Black or white, whichever is read on `color`.
    void setInkOn(cairo_t* cr, const AnnotationColor& color) {
      const double luminance = (0.299 * color.r) + (0.587 * color.g) + (0.114 * color.b);
      const double shade = luminance > 0.62 ? 0.0 : 1.0;
      cairo_set_source_rgba(cr, shade, shade, shade, color.a);
    }

    void drawPolyline(cairo_t* cr, const std::vector<AnnotationPoint>& points) {
      cairo_move_to(cr, points.front().x, points.front().y);
      for (std::size_t i = 1; i < points.size(); ++i) {
        cairo_line_to(cr, points[i].x, points[i].y);
      }
    }

    void appendQuadraticCurve(cairo_t* cr, AnnotationPoint start, AnnotationPoint control, AnnotationPoint end) {
      constexpr double kControlScale = 2.0 / 3.0;
      cairo_curve_to(
          cr, start.x + ((control.x - start.x) * kControlScale), start.y + ((control.y - start.y) * kControlScale),
          end.x + ((control.x - end.x) * kControlScale), end.y + ((control.y - end.y) * kControlScale), end.x, end.y
      );
    }

    void drawSmoothPolyline(cairo_t* cr, const std::vector<AnnotationPoint>& points) {
      if (points.size() < 3) {
        drawPolyline(cr, points);
        return;
      }

      AnnotationPoint current = points.front();
      cairo_move_to(cr, current.x, current.y);
      for (std::size_t i = 1; i + 1 < points.size(); ++i) {
        const AnnotationPoint end{
            .x = (points[i].x + points[i + 1].x) * 0.5,
            .y = (points[i].y + points[i + 1].y) * 0.5,
        };
        appendQuadraticCurve(cr, current, points[i], end);
        current = end;
      }
      appendQuadraticCurve(cr, current, points.back(), points.back());
    }

    void renderText(cairo_t* cr, const Annotation& annotation) {
      if (annotation.text.empty()) {
        return;
      }
      const TextMetrics metrics = textMetrics(annotation);
      const AnnotationRect label = measureText(annotation);
      const double radius = label.height / 2.0;
      cairo_arc(cr, label.x + radius, label.y + radius, radius, std::numbers::pi / 2.0, std::numbers::pi * 3.0 / 2.0);
      cairo_arc(
          cr, label.x + label.width - radius, label.y + radius, radius, -std::numbers::pi / 2.0, std::numbers::pi / 2.0
      );
      cairo_close_path(cr);
      cairo_fill(cr);
      setInkOn(cr, annotation.stroke);
      PangoLayout* layout = pango_cairo_create_layout(cr);
      applyTextLayout(layout, annotation);
      cairo_move_to(cr, annotation.points.front().x + metrics.left, annotation.points.front().y + metrics.top);
      pango_cairo_show_layout(cr, layout);
      g_object_unref(layout);
    }

    void renderNumbering(cairo_t* cr, const Annotation& annotation) {
      const AnnotationPoint anchor = annotation.points.front();
      const double circleRadius = annotation.width / 2.0;
      // A white ring keeps it apart from a picture of its own color.
      cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, annotation.stroke.a);
      cairo_arc(cr, anchor.x, anchor.y, circleRadius, 0.0, 2.0 * std::numbers::pi);
      cairo_fill(cr);
      setSourceColor(cr, annotation.stroke, annotation.stroke.a);
      cairo_arc(cr, anchor.x, anchor.y, circleRadius * (1.0 - kRing), 0.0, 2.0 * std::numbers::pi);
      cairo_fill(cr);

      Annotation label = annotation;
      label.width = annotation.width * 0.5;
      label.text = annotation.text.empty() ? std::string("?") : annotation.text;
      const TextMetrics metrics = textMetrics(label);

      setInkOn(cr, annotation.stroke);
      PangoLayout* layout = pango_cairo_create_layout(cr);
      applyTextLayout(layout, label);
      cairo_move_to(cr, anchor.x - (metrics.width / 2.0), anchor.y - (metrics.height / 2.0));
      pango_cairo_show_layout(cr, layout);
      g_object_unref(layout);
    }

    // What the finished picture doesn't show, in device pixels: no mark may tell
    // anything about it.
    struct Hidden {
      std::optional<PixelRect> shown;
      std::vector<PixelRect> covered;
    };

    // Whether the picture is mostly light along a stroke; so is one that isn't known.
    [[nodiscard]] bool
    lightBelow(cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, const Hidden& hidden) {
      if (background == nullptr || cairo_surface_get_type(background) != CAIRO_SURFACE_TYPE_IMAGE) {
        return true;
      }
      cairo_surface_flush(background);
      const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(background));
      const int width = cairo_image_surface_get_width(background);
      const int height = cairo_image_surface_get_height(background);
      const int stride = cairo_image_surface_get_stride(background) / 4;
      constexpr std::size_t kPoints = 64;
      constexpr int kAcross = 5;
      const std::vector<AnnotationPoint>& path = annotation.points;
      int light = 0;
      int seen = 0;
      // Even steps through the points, and between them: a straight stroke has only two.
      for (std::size_t i = 0; i < kPoints; ++i) {
        const double at =
            static_cast<double>(i) * static_cast<double>(path.size() - 1) / static_cast<double>(kPoints - 1);
        const auto from = static_cast<std::size_t>(at);
        const std::size_t to = std::min(from + 1, path.size() - 1);
        for (int j = 0; j < kAcross; ++j) {
          double x = std::lerp(path[from].x, path[to].x, at - static_cast<double>(from));
          double y = std::lerp(path[from].y, path[to].y, at - static_cast<double>(from))
              + (annotation.width * ((static_cast<double>(j) / (kAcross - 1)) - 0.5));
          cairo_user_to_device(cr, &x, &y);
          if (x < 0.0 || y < 0.0 || x >= width || y >= height) {
            continue;
          }
          if (std::ranges::any_of(hidden.covered, [&](const PixelRect& r) {
                return x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height;
              })) {
            continue;
          }
          const std::uint32_t pixel =
              pixels[(static_cast<std::ptrdiff_t>(y) * stride) + static_cast<std::ptrdiff_t>(x)];
          const std::uint32_t luma =
              (((pixel >> 16U) & 0xFFU) * 54U) + (((pixel >> 8U) & 0xFFU) * 183U) + ((pixel & 0xFFU) * 19U);
          light += luma > 128U * 256U ? 1 : 0;
          ++seen;
        }
      }
      return light * 2 >= seen;
    }

    // Whole device pixels, rounded outward: an edge pixel that is covered by half
    // would still show half of what was there.
    [[nodiscard]] PixelRect pixelsOf(cairo_t* cr, const AnnotationRect& rect) {
      double left = rect.x;
      double top = rect.y;
      double right = rect.x + rect.width;
      double bottom = rect.y + rect.height;
      cairo_user_to_device(cr, &left, &top);
      cairo_user_to_device(cr, &right, &bottom);
      const int x = static_cast<int>(std::floor(std::min(left, right)));
      const int y = static_cast<int>(std::floor(std::min(top, bottom)));
      return {
          .x = x,
          .y = y,
          .width = static_cast<int>(std::ceil(std::max(left, right))) - x,
          .height = static_cast<int>(std::ceil(std::max(top, bottom))) - y,
      };
    }

    [[nodiscard]] AnnotationRect rectOf(const Annotation& annotation) {
      const AnnotationPoint start = annotation.points.front();
      const AnnotationPoint end = annotation.points.back();
      return {
          .x = std::min(start.x, end.x),
          .y = std::min(start.y, end.y),
          .width = std::abs(end.x - start.x),
          .height = std::abs(end.y - start.y),
      };
    }

    void renderBlur(
        cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, double scale, const Hidden& hidden
    ) {
      if (background == nullptr || cairo_surface_get_type(background) != CAIRO_SURFACE_TYPE_IMAGE) {
        return;
      }
      // The part lies in the background's own pixel grid, so it is mapped through
      // the current transform.
      const PixelRect part = pixelsOf(cr, rectOf(annotation));

      cairo_surface_flush(background);
      const ArgbView picture{
          .pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(background)),
          .width = cairo_image_surface_get_width(background),
          .height = cairo_image_surface_get_height(background),
          .stride = cairo_image_surface_get_stride(background) / 4,
      };
      const double pixels = std::max(scale, 0.01);
      Redaction cover = redact(
          picture, part, annotation.width * kGrainShare * pixels, kRedactCell * pixels, annotation.seed,
          hidden.shown.value_or(PixelRect{.x = 0, .y = 0, .width = picture.width, .height = picture.height}),
          hidden.covered
      );
      if (cover.pixels.empty()) {
        return;
      }
      cairo_surface_t* surface = cairo_image_surface_create_for_data(
          reinterpret_cast<unsigned char*>(cover.pixels.data()), CAIRO_FORMAT_ARGB32, cover.width, cover.height,
          cover.width * 4
      );

      cairo_save(cr);
      cairo_identity_matrix(cr);
      cairo_rectangle(cr, part.x, part.y, part.width, part.height);
      cairo_clip(cr);
      cairo_translate(cr, part.x, part.y);
      cairo_scale(cr, cover.step, cover.step);
      cairo_set_source_surface(cr, surface, 0.0, 0.0);
      cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
      // Past the last pixel the last pixel goes on; otherwise the edge fades and
      // shows what is below.
      cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
      cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
      cairo_paint(cr);
      cairo_restore(cr);
      cairo_surface_destroy(surface);
    }

    void argb32ToStraightRgba(const unsigned char* src, int srcStride, std::uint8_t* dst, int width, int height) {
      for (int y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(
            src + (static_cast<std::size_t>(y) * static_cast<std::size_t>(srcStride))
        );
        std::uint8_t* outRow = dst + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4U);
        for (int x = 0; x < width; ++x) {
          const std::uint32_t pixel = row[static_cast<std::size_t>(x)];
          const auto a = static_cast<std::uint8_t>((pixel >> 24) & 0xFFU);
          auto r = static_cast<std::uint8_t>((pixel >> 16) & 0xFFU);
          auto g = static_cast<std::uint8_t>((pixel >> 8) & 0xFFU);
          auto b = static_cast<std::uint8_t>(pixel & 0xFFU);
          if (a != 0 && a != 255) {
            r = static_cast<std::uint8_t>(std::min(255, ((r * 255) + (a / 2)) / a));
            g = static_cast<std::uint8_t>(std::min(255, ((g * 255) + (a / 2)) / a));
            b = static_cast<std::uint8_t>(std::min(255, ((b * 255) + (a / 2)) / a));
          }
          outRow[(x * 4) + 0] = r;
          outRow[(x * 4) + 1] = g;
          outRow[(x * 4) + 2] = b;
          outRow[(x * 4) + 3] = a;
        }
      }
    }

  } // namespace

  AnnotationRect measureText(const Annotation& annotation) {
    if (annotation.points.empty()) {
      return AnnotationRect{};
    }
    const TextMetrics metrics = textMetrics(annotation);
    const double side = annotation.width * kLabelSide;
    const double above = annotation.width * kLabelAbove;
    return AnnotationRect{
        .x = annotation.points.front().x + metrics.left - side,
        .y = annotation.points.front().y + metrics.top - above,
        .width = metrics.width + (2.0 * side),
        .height = metrics.height + (2.0 * above),
    };
  }

  namespace {

    void
    render(cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, double scale, const Hidden& hidden);

  } // namespace

  void renderAnnotation(cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, double scale) {
    render(cr, annotation, background, scale, {});
  }

  void renderAnnotations(
      cairo_t* cr, std::span<const Annotation> annotations, cairo_surface_t* background, double scale,
      std::optional<AnnotationRect> shown
  ) {
    Hidden hidden;
    if (shown.has_value()) {
      hidden.shown = pixelsOf(cr, *shown);
    }
    for (const Annotation& annotation : annotations) {
      const bool filled = (annotation.tool == AnnotationTool::Rectangle || annotation.tool == AnnotationTool::Circle)
          && annotation.fill.a > 0.0F;
      if (!annotation.points.empty() && (annotation.tool == AnnotationTool::Blur || filled)) {
        hidden.covered.push_back(pixelsOf(cr, rectOf(annotation)));
      }
    }
    for (const Annotation& annotation : annotations) {
      render(cr, annotation, background, scale, hidden);
    }
  }

  namespace {

    void
    render(cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, double scale, const Hidden& hidden) {
      if (annotation.points.empty()) {
        return;
      }

      cairo_new_path(cr);
      cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
      cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
      cairo_set_line_width(cr, annotation.width);
      setSourceColor(
          cr, annotation.stroke,
          annotation.tool == AnnotationTool::Highlighter ? kHighlighterAlpha : annotation.stroke.a
      );

      switch (annotation.tool) {
      case AnnotationTool::Move:
      case AnnotationTool::Eraser:
      case AnnotationTool::Crop:
        return;

      case AnnotationTool::Text:
        renderText(cr, annotation);
        return;

      case AnnotationTool::Numbering:
        renderNumbering(cr, annotation);
        return;

      case AnnotationTool::Highlighter: {
        const AnnotationPoint first = annotation.points.front();
        // Like ink on paper: dark letters stay dark. On a dark picture that would show nothing.
        cairo_save(cr);
        if (lightBelow(cr, annotation, background, hidden)) {
          cairo_set_operator(cr, CAIRO_OPERATOR_MULTIPLY);
        }
        if (annotation.points.size() == 1) {
          cairo_rectangle(
              cr, first.x - (annotation.width / 4.0), first.y - (annotation.width / 2.0), annotation.width / 2.0,
              annotation.width
          );
          cairo_fill(cr);
        } else {
          cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
          drawPolyline(cr, annotation.points);
          cairo_stroke(cr);
        }
        cairo_restore(cr);
        return;
      }

      case AnnotationTool::Blur:
        if (annotation.points.size() >= 2) {
          renderBlur(cr, annotation, background, scale, hidden);
        }
        return;

      case AnnotationTool::Rectangle:
      case AnnotationTool::Circle:
      case AnnotationTool::Line:
      case AnnotationTool::Arrow:
      case AnnotationTool::Brush:
        break;
      }

      if (annotationToolIsShape(annotation.tool) && annotation.points.size() >= 2) {
        const AnnotationPoint start = annotation.points.front();
        const AnnotationPoint end = annotation.points.back();
        const double left = std::min(start.x, end.x);
        const double top = std::min(start.y, end.y);
        const double rectWidth = std::abs(end.x - start.x);
        const double rectHeight = std::abs(end.y - start.y);

        switch (annotation.tool) {
        case AnnotationTool::Rectangle:
          cairo_rectangle(cr, left, top, rectWidth, rectHeight);
          break;
        case AnnotationTool::Circle: {
          const double radiusX = rectWidth / 2.0;
          const double radiusY = rectHeight / 2.0;
          cairo_save(cr);
          cairo_translate(cr, left + radiusX, top + radiusY);
          cairo_scale(cr, std::max(radiusX, 0.0001), std::max(radiusY, 0.0001));
          cairo_arc(cr, 0.0, 0.0, 1.0, 0.0, 2.0 * std::numbers::pi);
          cairo_restore(cr);
          break;
        }
        case AnnotationTool::Line:
          cairo_move_to(cr, start.x, start.y);
          cairo_line_to(cr, end.x, end.y);
          cairo_stroke(cr);
          return;
        case AnnotationTool::Arrow: {
          const AnnotationPoint bend = arrowBend(start, end);
          const double angle = std::atan2(end.y - bend.y, end.x - bend.x);
          const double headSize = arrowHead(annotation);
          constexpr double kHeadSpread = std::numbers::pi / 5.0;
          cairo_move_to(cr, start.x, start.y);
          appendQuadraticCurve(cr, start, bend, end);
          cairo_stroke(cr);
          cairo_move_to(cr, end.x, end.y);
          cairo_line_to(
              cr, end.x - (headSize * std::cos(angle - kHeadSpread)), end.y - (headSize * std::sin(angle - kHeadSpread))
          );
          cairo_move_to(cr, end.x, end.y);
          cairo_line_to(
              cr, end.x - (headSize * std::cos(angle + kHeadSpread)), end.y - (headSize * std::sin(angle + kHeadSpread))
          );
          cairo_stroke(cr);
          return;
        }
        default:
          return;
        }

        if (annotation.fill.a > 0.0F) {
          setSourceColor(cr, annotation.fill, annotation.fill.a);
          cairo_fill_preserve(cr);
          setSourceColor(cr, annotation.stroke, annotation.stroke.a);
        }
        cairo_stroke(cr);
        return;
      }

      if (annotation.points.size() == 1) {
        const AnnotationPoint point = annotation.points.front();
        cairo_arc(cr, point.x, point.y, annotation.width / 2.0, 0.0, 2.0 * std::numbers::pi);
        cairo_fill(cr);
        return;
      }

      drawSmoothPolyline(cr, annotation.points);
      cairo_stroke(cr);
    }

  } // namespace

  cairo_surface_t* toCairo(const Picture& image) {
    if (image.width <= 0 || image.height <= 0) {
      return nullptr;
    }
    const auto expected = static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4U;
    if (image.rgba.size() < expected) {
      return nullptr;
    }

    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, image.width, image.height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(surface);
      return nullptr;
    }

    unsigned char* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    for (int y = 0; y < image.height; ++y) {
      auto* dstRow =
          reinterpret_cast<std::uint32_t*>(data + (static_cast<std::size_t>(y) * static_cast<std::size_t>(stride)));
      const std::uint8_t* srcRow =
          image.rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) * 4U);
      for (int x = 0; x < image.width; ++x) {
        const std::uint32_t r = srcRow[(x * 4) + 0];
        const std::uint32_t g = srcRow[(x * 4) + 1];
        const std::uint32_t b = srcRow[(x * 4) + 2];
        const std::uint32_t a = srcRow[(x * 4) + 3];
        // cairo ARGB32 is premultiplied.
        const std::uint32_t pr = ((r * a) + 127) / 255;
        const std::uint32_t pg = ((g * a) + 127) / 255;
        const std::uint32_t pb = ((b * a) + 127) / 255;
        dstRow[static_cast<std::size_t>(x)] = (a << 24) | (pr << 16) | (pg << 8) | pb;
      }
    }
    cairo_surface_mark_dirty(surface);
    return surface;
  }

  void
  copyArgb32RectToRgba(cairo_surface_t* source, int x, int y, int width, int height, std::vector<std::uint8_t>& out) {
    out.clear();
    if (source == nullptr || width <= 0 || height <= 0) {
      return;
    }
    cairo_surface_flush(source);
    const unsigned char* data = cairo_image_surface_get_data(source);
    const int stride = cairo_image_surface_get_stride(source);
    const int surfaceWidth = cairo_image_surface_get_width(source);
    const int surfaceHeight = cairo_image_surface_get_height(source);
    if (data == nullptr || x < 0 || y < 0 || x + width > surfaceWidth || y + height > surfaceHeight) {
      return;
    }

    out.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
    argb32ToStraightRgba(
        data + (static_cast<std::size_t>(y) * static_cast<std::size_t>(stride)) + (static_cast<std::size_t>(x) * 4U),
        stride, out.data(), width, height
    );
  }

  Picture composeExport(
      const Picture& background, double logicalWidth, double logicalHeight, const AnnotationDocument& document
  ) {
    // Blur samples the untouched capture, so the annotated canvas is a separate
    // surface.
    cairo_surface_t* source = toCairo(background);
    if (source == nullptr) {
      return Picture{};
    }
    cairo_surface_t* canvas = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, background.width, background.height);
    if (cairo_surface_status(canvas) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(canvas);
      cairo_surface_destroy(source);
      return Picture{};
    }

    const double scaleX = logicalWidth > 0.0 ? static_cast<double>(background.width) / logicalWidth : 1.0;
    const double scaleY = logicalHeight > 0.0 ? static_cast<double>(background.height) / logicalHeight : 1.0;

    cairo_t* cr = cairo_create(canvas);
    cairo_set_source_surface(cr, source, 0.0, 0.0);
    cairo_paint(cr);
    cairo_scale(cr, scaleX, scaleY);
    renderAnnotations(cr, document.annotations(), source, std::min(scaleX, scaleY), document.crop());
    // A mark that could not be drawn may be one that hides something.
    const bool drawn = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
    cairo_destroy(cr);
    if (!drawn) {
      cairo_surface_destroy(canvas);
      cairo_surface_destroy(source);
      return Picture{};
    }

    cairo_surface_t* result = canvas;
    if (const auto crop = document.crop(); crop.has_value() && crop->width > 0.0 && crop->height > 0.0) {
      const int cropX = std::clamp(static_cast<int>(std::round(crop->x * scaleX)), 0, background.width - 1);
      const int cropY = std::clamp(static_cast<int>(std::round(crop->y * scaleY)), 0, background.height - 1);
      const int cropWidth = std::clamp(static_cast<int>(std::round(crop->width * scaleX)), 1, background.width - cropX);
      const int cropHeight =
          std::clamp(static_cast<int>(std::round(crop->height * scaleY)), 1, background.height - cropY);

      cairo_surface_t* cropped = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, cropWidth, cropHeight);
      if (cairo_surface_status(cropped) == CAIRO_STATUS_SUCCESS) {
        cairo_t* cropCr = cairo_create(cropped);
        cairo_set_source_surface(cropCr, canvas, -static_cast<double>(cropX), -static_cast<double>(cropY));
        cairo_paint(cropCr);
        cairo_destroy(cropCr);
        result = cropped;
      } else {
        // The whole picture would show what was cut off.
        cairo_surface_destroy(cropped);
        cairo_surface_destroy(canvas);
        cairo_surface_destroy(source);
        return Picture{};
      }
    }

    cairo_surface_flush(result);
    const int outWidth = cairo_image_surface_get_width(result);
    const int outHeight = cairo_image_surface_get_height(result);
    Picture out{
        .width = outWidth,
        .height = outHeight,
        .rgba = {},
    };
    out.rgba.resize(static_cast<std::size_t>(outWidth) * static_cast<std::size_t>(outHeight) * 4U);
    argb32ToStraightRgba(
        cairo_image_surface_get_data(result), cairo_image_surface_get_stride(result), out.rgba.data(), outWidth,
        outHeight
    );

    if (result != canvas) {
      cairo_surface_destroy(result);
    }
    cairo_surface_destroy(canvas);
    cairo_surface_destroy(source);
    return out;
  }

} // namespace markup
