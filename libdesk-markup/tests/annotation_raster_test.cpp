#include "markup/annotation_raster.h"

#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <print>
#include <utility>
#include <vector>

namespace {

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "annotation_raster_test: {}", message);
      return false;
    }
    return true;
  }

  std::uint32_t pixelAt(cairo_surface_t* surface, int x, int y) {
    cairo_surface_flush(surface);
    const unsigned char* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    return *reinterpret_cast<const std::uint32_t*>(data + (static_cast<std::size_t>(y) * stride) + (x * 4));
  }

  // Two vertical bands, so a blur that runs has something to average across.
  markup::Picture twoToneImage(int width, int height) {
    markup::Picture image{
        .width = width,
        .height = height,
        .rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * height * 4U, 0),
    };
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const std::size_t offset = ((static_cast<std::size_t>(y) * width) + x) * 4U;
        const std::uint8_t value = (x / 4) % 2 == 0 ? 0 : 255;
        image.rgba[offset + 0] = value;
        image.rgba[offset + 1] = value;
        image.rgba[offset + 2] = value;
        image.rgba[offset + 3] = 255;
      }
    }
    return image;
  }

} // namespace

int main() {
  bool ok = true;

  {
    // A highlighter leaves dark letters dark on a light page, and shows on a dark one.
    const auto over = [](std::uint8_t page, std::uint8_t letter) {
      markup::Picture picture{.width = 64, .height = 32, .rgba = std::vector<std::uint8_t>(64UZ * 32 * 4, page)};
      for (std::size_t i = 0; i < picture.rgba.size(); i += 4) {
        const std::size_t x = (i / 4) % 64;
        if (x >= 30 && x < 34) {
          picture.rgba[i] = picture.rgba[i + 1] = picture.rgba[i + 2] = letter;
        }
        picture.rgba[i + 3] = 255;
      }
      cairo_surface_t* background = markup::toCairo(picture);
      cairo_surface_t* surface = markup::toCairo(picture);
      cairo_t* cr = cairo_create(surface);
      const markup::Annotation stroke{
          .tool = markup::AnnotationTool::Highlighter,
          .width = 16.0,
          .stroke = {.r = 1.0F, .g = 0.8F, .b = 0.2F, .a = 1.0F},
          .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
          .points = {{.x = 12.0, .y = 16.0}, {.x = 52.0, .y = 16.0}},
          .text = {},
      };
      markup::renderAnnotation(cr, stroke, background, 1.0);
      cairo_destroy(cr);
      const std::pair result{pixelAt(surface, 20, 16) & 0xFFFFFFU, pixelAt(surface, 32, 16) & 0xFFFFFFU};
      cairo_surface_destroy(surface);
      cairo_surface_destroy(background);
      return result;
    };
    const auto [lightPage, darkLetter] = over(255, 20);
    ok = expect((lightPage & 0xFFU) < 200U && ((lightPage >> 16U) & 0xFFU) > 240U, "the light page turns yellow") && ok;
    ok = expect(((darkLetter >> 16U) & 0xFFU) <= 20U, "a dark letter on it stays dark") && ok;
    const auto [darkPage, lightLetter] = over(20, 240);
    ok = expect(((darkPage >> 16U) & 0xFFU) > 100U, "the highlight shows on a dark page") && ok;
    ok = expect(((lightLetter >> 16U) & 0xFFU) > 200U, "a light letter on it stays light") && ok;
  }

  {
    // A brush stroke paints along its path and nowhere else.
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 64);
    cairo_t* cr = cairo_create(surface);
    const markup::Annotation stroke{
        .tool = markup::AnnotationTool::Brush,
        .width = 6.0,
        .stroke = {.r = 1.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = 8.0, .y = 32.0}, {.x = 32.0, .y = 32.0}, {.x = 56.0, .y = 32.0}},
        .text = {},
    };
    markup::renderAnnotation(cr, stroke, nullptr, 1.0);
    cairo_destroy(cr);

    const std::uint32_t onPath = pixelAt(surface, 32, 32);
    const std::uint32_t corner = pixelAt(surface, 1, 1);
    ok = expect((onPath >> 24) == 0xFFU, "a stroked pixel is opaque") && ok;
    ok = expect(((onPath >> 16) & 0xFFU) == 0xFFU, "the stroke keeps its red channel") && ok;
    ok = expect((onPath & 0xFFFFU) == 0U, "the stroke has no green or blue") && ok;
    ok = expect(corner == 0U, "a pixel away from the path stays transparent") && ok;
    cairo_surface_destroy(surface);
  }

  {
    // Blur rewrites only the pixels inside its rect.
    const markup::Picture background = twoToneImage(64, 64);
    cairo_surface_t* source = markup::toCairo(background);
    ok = expect(source != nullptr, "toCairo produces a surface") && ok;
    if (source == nullptr) {
      return 1;
    }
    cairo_surface_t* target = markup::toCairo(background);

    const std::uint32_t insideBefore = pixelAt(target, 24, 24);
    const std::uint32_t outsideBefore = pixelAt(target, 45, 24);

    cairo_t* cr = cairo_create(target);
    const markup::Annotation blur{
        .tool = markup::AnnotationTool::Blur,
        .width = 32.0,
        .stroke = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = 10.0, .y = 10.0}, {.x = 40.0, .y = 40.0}},
        .text = {},
    };
    markup::renderAnnotation(cr, blur, source, 1.0);
    cairo_destroy(cr);

    ok = expect(pixelAt(target, 24, 24) != insideBefore, "blur changes pixels inside its rect") && ok;
    ok = expect(pixelAt(target, 45, 24) == outsideBefore, "blur leaves a pixel 5 px outside its rect alone") && ok;

    cairo_surface_destroy(target);
    cairo_surface_destroy(source);
  }

  {
    // Two pictures that differ only below blurs, a filled box and the crop give
    // the same export, with a highlighter over them too.
    const auto exported = [](bool other) {
      markup::Picture picture = twoToneImage(200, 100);
      for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 200; ++x) {
          const bool hidden = (x >= 40 && x < 120 && y >= 30 && y < 60) || y >= 80;
          if (hidden && (other || (x / 4) % 2 == 0)) {
            const std::size_t at = ((static_cast<std::size_t>(y) * 200U) + static_cast<std::size_t>(x)) * 4U;
            picture.rgba[at] = picture.rgba[at + 1] = picture.rgba[at + 2] = other ? 0 : 255;
          }
        }
      }
      markup::AnnotationDocument doc;
      doc.push(
          {.tool = markup::AnnotationTool::Blur, .width = 24.0, .points = {{.x = 40, .y = 30}, {.x = 70, .y = 60}}}
      );
      doc.push(
          {.tool = markup::AnnotationTool::Blur, .width = 24.0, .points = {{.x = 70, .y = 30}, {.x = 100, .y = 60}}}
      );
      doc.push(
          {.tool = markup::AnnotationTool::Rectangle,
           .width = 2.0,
           .stroke = {.a = 1.0F},
           .fill = {.a = 1.0F},
           .points = {{.x = 100, .y = 30}, {.x = 120, .y = 60}}}
      );
      doc.push(
          {.tool = markup::AnnotationTool::Highlighter,
           .width = 10.0,
           .stroke = {.r = 1.0F, .g = 0.8F, .b = 0.0F, .a = 1.0F},
           .points = {{.x = 45, .y = 45}, {.x = 95, .y = 45}}}
      );
      doc.setCrop(markup::AnnotationRect{.x = 0, .y = 0, .width = 200, .height = 80});
      return markup::composeExport(picture, 200.0, 100.0, doc).rgba;
    };
    const auto one = exported(false);
    ok = expect(!one.empty() && one == exported(true), "the export is the same whatever is hidden") && ok;
  }

  {
    // Nothing of what is under a blur reaches the export, also when its edges
    // lie between two pixels: lines one pixel wide, red on green, must leave
    // neither color inside, and all of them outside.
    markup::Picture lines = twoToneImage(120, 90);
    for (std::size_t i = 0; i < lines.rgba.size(); i += 4) {
      const std::size_t x = (i / 4U) % 120U;
      lines.rgba[i + 0] = x % 2U == 0U ? 255 : 0;
      lines.rgba[i + 1] = x % 2U == 0U ? 0 : 255;
      lines.rgba[i + 2] = 0;
      lines.rgba[i + 3] = 255;
    }
    for (const double scale : {1.0, 1.5}) {
      markup::AnnotationDocument doc;
      doc.push(
          markup::Annotation{
              .tool = markup::AnnotationTool::Blur,
              .width = 32.0,
              .stroke = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 1.0F},
              .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
              .points = {{.x = 20.3, .y = 15.6}, {.x = 60.7, .y = 40.2}},
              .text = {},
          }
      );
      const markup::Picture exported = markup::composeExport(lines, 120.0 / scale, 90.0 / scale, doc);
      const int left = static_cast<int>(std::floor(20.3 * scale));
      const int right = static_cast<int>(std::ceil(60.7 * scale));
      const int top = static_cast<int>(std::floor(15.6 * scale));
      const int bottom = static_cast<int>(std::ceil(40.2 * scale));
      bool hidden = true;
      bool untouched = true;
      for (int y = 0; y < 90; ++y) {
        for (int x = 0; x < 120; ++x) {
          const std::size_t at = ((static_cast<std::size_t>(y) * 120U) + static_cast<std::size_t>(x)) * 4U;
          const bool inside = x >= left && x < right && y >= top && y < bottom;
          if (inside) {
            hidden = hidden
                && exported.rgba[at] > 40
                && exported.rgba[at] < 215
                && exported.rgba[at + 1] > 40
                && exported.rgba[at + 1] < 215;
          } else {
            untouched = untouched && exported.rgba[at] == lines.rgba[at] && exported.rgba[at + 1] == lines.rgba[at + 1];
          }
        }
      }
      ok = expect(hidden, "no pixel under a blur shows what was there, up to its edges") && ok;
      ok = expect(untouched, "every pixel beside a blur is as it was") && ok;
    }
  }

  {
    // Export keeps the capture's native resolution: a logical crop scales by
    // the image/logical ratio.
    const markup::Picture background = twoToneImage(200, 200);
    markup::AnnotationDocument doc;
    doc.setCrop(markup::AnnotationRect{.x = 10.0, .y = 10.0, .width = 20.0, .height = 20.0});
    const markup::Picture exported = markup::composeExport(background, 100.0, 100.0, doc);
    ok = expect(exported.width == 40 && exported.height == 40, "composeExport scales the crop to device pixels") && ok;
    ok = expect(exported.rgba.size() == static_cast<std::size_t>(40) * 40U * 4U, "the exported buffer matches its size")
        && ok;
  }

  {
    // Without a crop the export covers the whole capture and carries the ink.
    const markup::Picture background = twoToneImage(64, 64);
    markup::AnnotationDocument doc;
    doc.push(
        markup::Annotation{
            .tool = markup::AnnotationTool::Rectangle,
            .width = 4.0,
            .stroke = {.r = 0.0F, .g = 1.0F, .b = 0.0F, .a = 1.0F},
            .fill = {.r = 0.0F, .g = 1.0F, .b = 0.0F, .a = 1.0F},
            .points = {{.x = 8.0, .y = 8.0}, {.x = 56.0, .y = 56.0}},
            .text = {},
        }
    );
    const markup::Picture exported = markup::composeExport(background, 64.0, 64.0, doc);
    ok = expect(exported.width == 64 && exported.height == 64, "an uncropped export keeps the capture size") && ok;

    const std::size_t center = ((static_cast<std::size_t>(32) * 64U) + 32U) * 4U;
    ok = expect(
             exported.rgba[center + 0] == 0 && exported.rgba[center + 1] == 255 && exported.rgba[center + 2] == 0,
             "the filled rectangle reaches the exported pixels"
         )
        && ok;
    ok = expect(exported.rgba[center + 3] == 255, "the exported image is opaque") && ok;
  }

  {
    // Text measures to a box whose baseline sits at the anchor's y.
    const markup::Annotation text{
        .tool = markup::AnnotationTool::Text,
        .width = 24.0,
        .stroke = {.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F},
        .fill = {.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F},
        .points = {{.x = 30.0, .y = 40.0}},
        .text = "Hello",
    };
    const markup::AnnotationRect box = markup::measureText(text);
    ok = expect(box.width > 0.0 && box.height > 0.0, "measureText reports non-empty extents") && ok;
    ok = expect(box.x < 30.0 && box.x + box.width > 30.0, "the label has room around its text") && ok;
    ok = expect(box.y < 40.0 && box.y + box.height > 40.0, "the anchor's baseline falls inside the measured box") && ok;

    const markup::Annotation empty{
        .tool = markup::AnnotationTool::Text,
        .width = 24.0,
        .stroke = text.stroke,
        .fill = text.fill,
        .points = {{.x = 30.0, .y = 40.0}},
        .text = {},
    };
    const markup::AnnotationRect emptyBox = markup::measureText(empty);
    ok = expect(emptyBox.height > 0.0, "empty text still reports a line height so the caret has a size") && ok;
  }

  {
    // Layer uploads must hand the renderer straight alpha; cairo stores
    // premultiplied.
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t* cr = cairo_create(surface);
    cairo_set_source_rgba(cr, 1.0, 0.0, 0.0, 0.5);
    cairo_paint(cr);
    cairo_destroy(cr);

    std::vector<std::uint8_t> out;
    markup::copyArgb32RectToRgba(surface, 0, 0, 4, 4, out);
    ok = expect(out.size() == 4U * 4U * 4U, "copyArgb32RectToRgba fills the requested rect") && ok;
    ok = expect(out[0] >= 254, "a half-transparent red un-premultiplies back to full red") && ok;
    ok = expect(out[3] >= 127 && out[3] <= 128, "the alpha channel is preserved") && ok;

    std::vector<std::uint8_t> outOfBounds;
    markup::copyArgb32RectToRgba(surface, 2, 2, 4, 4, outOfBounds);
    ok = expect(outOfBounds.empty(), "a rect past the surface edge yields nothing") && ok;
    cairo_surface_destroy(surface);
  }

  return ok ? 0 : 1;
}
