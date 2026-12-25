#pragma once

#include "markup/annotation_document.h"
#include "markup/picture.h"

#include <cairo.h>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace markup {

  // Draws one annotation in canvas-logical coordinates; the caller has already
  // applied cairo_scale(scale, scale). `background` is the picture as a cairo
  // ARGB32 surface in device pixels at the same scale, or nullptr (live mode,
  // where Blur draws nothing). Blur covers whole device pixels and never reads
  // them (annotation_redact.h).
  void renderAnnotation(cairo_t* cr, const Annotation& annotation, cairo_surface_t* background, double scale);
  // All of them. A blur also takes no color from what another blur or the crop
  // `shown` hides.
  void renderAnnotations(
      cairo_t* cr, std::span<const Annotation> annotations, cairo_surface_t* background, double scale,
      std::optional<AnnotationRect> shown = std::nullopt
  );

  // Logical extents of the label of a Text annotation: x/y are the top-left, the first
  // baseline sits at annotation.points[0].y.
  [[nodiscard]] AnnotationRect measureText(const Annotation& annotation);

  // Straight-alpha RGBA -> cairo ARGB32 (premultiplied, device pixels). Caller
  // destroys.
  [[nodiscard]] cairo_surface_t* toCairo(const Picture& image);

  // Background image plus annotations, cropped when the document carries a crop
  // rect. `logicalWidth`/`logicalHeight` describe the canvas the annotation
  // coordinates live in; the result keeps the background's native pixel
  // resolution. Straight RGBA, ready for encodePng. Empty when any mark could not be
  // drawn.
  [[nodiscard]] Picture composeExport(
      const Picture& background, double logicalWidth, double logicalHeight, const AnnotationDocument& document
  );

  // Copies a device-pixel rect of a cairo ARGB32 surface into tightly packed
  // straight RGBA. The Image shader premultiplies its texels, so the
  // premultiplication cairo applied is undone here.
  void
  copyArgb32RectToRgba(cairo_surface_t* source, int x, int y, int width, int height, std::vector<std::uint8_t>& out);

} // namespace markup
