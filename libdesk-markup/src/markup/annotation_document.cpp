#include "markup/annotation_document.h"

#include "markup/annotation_raster.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace markup {
  namespace {

    struct ToolName {
      AnnotationTool tool;
      std::string_view name;
    };

    constexpr std::array<ToolName, kAnnotationToolCount> kToolNames = {{
        {AnnotationTool::Move, "move"},
        {AnnotationTool::Brush, "brush"},
        {AnnotationTool::Highlighter, "highlighter"},
        {AnnotationTool::Line, "line"},
        {AnnotationTool::Arrow, "arrow"},
        {AnnotationTool::Rectangle, "rectangle"},
        {AnnotationTool::Circle, "circle"},
        {AnnotationTool::Text, "text"},
        {AnnotationTool::Numbering, "numbering"},
        {AnnotationTool::Blur, "blur"},
        {AnnotationTool::Eraser, "eraser"},
        {AnnotationTool::Crop, "crop"},
    }};

    [[nodiscard]] double distanceToSegment(double px, double py, double x0, double y0, double x1, double y1) {
      const double dx = x1 - x0;
      const double dy = y1 - y0;
      const double lengthSquared = (dx * dx) + (dy * dy);
      if (lengthSquared <= 0.0001) {
        return std::hypot(px - x0, py - y0);
      }
      const double t = std::clamp((((px - x0) * dx) + ((py - y0) * dy)) / lengthSquared, 0.0, 1.0);
      return std::hypot(px - (x0 + (t * dx)), py - (y0 + (t * dy)));
    }

    // Liang-Barsky segment/rect overlap.
    [[nodiscard]] bool segmentIntersectsRect(
        double x0, double y0, double x1, double y1, double left, double top, double right, double bottom
    ) {
      if ((x0 >= left && x0 <= right && y0 >= top && y0 <= bottom)
          || (x1 >= left && x1 <= right && y1 >= top && y1 <= bottom)) {
        return true;
      }

      const double dx = x1 - x0;
      const double dy = y1 - y0;
      double t0 = 0.0;
      double t1 = 1.0;

      if (std::abs(dx) < 0.0001) {
        if (x0 < left || x0 > right) {
          return false;
        }
      } else {
        double txMin = (left - x0) / dx;
        double txMax = (right - x0) / dx;
        if (txMin > txMax) {
          std::swap(txMin, txMax);
        }
        t0 = std::max(t0, txMin);
        t1 = std::min(t1, txMax);
        if (t0 > t1) {
          return false;
        }
      }

      if (std::abs(dy) < 0.0001) {
        if (y0 < top || y0 > bottom) {
          return false;
        }
      } else {
        double tyMin = (top - y0) / dy;
        double tyMax = (bottom - y0) / dy;
        if (tyMin > tyMax) {
          std::swap(tyMin, tyMax);
        }
        t0 = std::max(t0, tyMin);
        t1 = std::min(t1, tyMax);
        if (t0 > t1) {
          return false;
        }
      }

      return true;
    }

    [[nodiscard]] AnnotationRect shapeRect(const Annotation& annotation) {
      const AnnotationPoint start = annotation.points.front();
      const AnnotationPoint end = annotation.points.back();
      return AnnotationRect{
          .x = std::min(start.x, end.x),
          .y = std::min(start.y, end.y),
          .width = std::abs(end.x - start.x),
          .height = std::abs(end.y - start.y),
      };
    }

  } // namespace

  std::string_view annotationToolName(AnnotationTool tool) noexcept {
    for (const auto& entry : kToolNames) {
      if (entry.tool == tool) {
        return entry.name;
      }
    }
    return "brush";
  }

  std::optional<AnnotationTool> annotationToolFromName(std::string_view name) noexcept {
    for (const auto& entry : kToolNames) {
      if (entry.name == name) {
        return entry.tool;
      }
    }
    return std::nullopt;
  }

  bool annotationToolIsShape(AnnotationTool tool) noexcept {
    return tool == AnnotationTool::Line
        || tool == AnnotationTool::Arrow
        || tool == AnnotationTool::Rectangle
        || tool == AnnotationTool::Circle
        || tool == AnnotationTool::Blur;
  }

  bool annotationToolIsNonDrawing(AnnotationTool tool) noexcept {
    return tool == AnnotationTool::Move || tool == AnnotationTool::Eraser || tool == AnnotationTool::Crop;
  }

  double annotationToolDefaultWidth(AnnotationTool tool) noexcept {
    switch (tool) {
    case AnnotationTool::Highlighter:
      return 24.0;
    case AnnotationTool::Eraser:
      return 28.0;
    case AnnotationTool::Blur:
      return 32.0;
    case AnnotationTool::Text:
      return 24.0;
    case AnnotationTool::Numbering:
      return 32.0;
    case AnnotationTool::Move:
    case AnnotationTool::Crop:
    case AnnotationTool::Brush:
    case AnnotationTool::Line:
    case AnnotationTool::Arrow:
    case AnnotationTool::Rectangle:
    case AnnotationTool::Circle:
      break;
    }
    return 6.0;
  }

  void AnnotationDocument::setCrop(std::optional<AnnotationRect> crop) {
    m_crop = crop;
    ++m_generation;
  }

  void AnnotationDocument::beginInteraction(Undoes undoes) {
    m_undo.push_back(now(undoes));
    while (m_undo.size() > kHistoryLimit) {
      m_undo.pop_front();
    }
    m_redo.clear();
    m_interactionOpen = true;
  }

  void AnnotationDocument::discardInteraction() {
    m_interactionOpen = false;
    if (m_undo.empty()) {
      return;
    }
    m_annotations = std::move(m_undo.back().annotations);
    if (m_undo.back().undoes == Undoes::MarksAndCrop) {
      m_crop = m_undo.back().crop;
    }
    m_undo.pop_back();
    ++m_generation;
  }

  Annotation& AnnotationDocument::push(Annotation annotation) {
    ++m_pushed;
    if (annotation.seed == 0) {
      annotation.seed = m_pushed;
    }
    m_annotations.push_back(std::move(annotation));
    ++m_generation;
    return m_annotations.back();
  }

  Annotation* AnnotationDocument::active() {
    if (!m_interactionOpen || m_annotations.empty()) {
      return nullptr;
    }
    return &m_annotations.back();
  }

  Annotation* AnnotationDocument::at(std::size_t index) {
    return index < m_annotations.size() ? &m_annotations[index] : nullptr;
  }

  void AnnotationDocument::erase(std::size_t index) {
    if (index >= m_annotations.size()) {
      return;
    }
    m_annotations.erase(m_annotations.begin() + static_cast<std::ptrdiff_t>(index));
    ++m_generation;
  }

  std::size_t AnnotationDocument::eraseAlong(AnnotationPoint from, AnnotationPoint to, double radius) {
    std::size_t removed = 0;
    for (std::size_t i = m_annotations.size(); i > 0; --i) {
      if (annotationIntersectsSegment(m_annotations[i - 1], from, to, radius)) {
        m_annotations.erase(m_annotations.begin() + static_cast<std::ptrdiff_t>(i - 1));
        ++removed;
      }
    }
    if (removed > 0) {
      renumber();
      ++m_generation;
    }
    return removed;
  }

  std::optional<std::size_t> AnnotationDocument::hitTest(AnnotationPoint point, double tolerance) const {
    for (std::size_t i = m_annotations.size(); i > 0; --i) {
      if (annotationIntersectsSegment(m_annotations[i - 1], point, point, tolerance)) {
        return i - 1;
      }
    }
    return std::nullopt;
  }

  void AnnotationDocument::offset(std::size_t index, double dx, double dy) {
    if (index >= m_annotations.size()) {
      return;
    }
    for (auto& point : m_annotations[index].points) {
      point.x += dx;
      point.y += dy;
    }
    ++m_generation;
  }

  void AnnotationDocument::moveHandle(std::size_t index, std::size_t handle, AnnotationPoint point) {
    Annotation* mark = at(index);
    if (mark == nullptr || handle >= annotationHandles(*mark).size()) {
      return;
    }
    AnnotationPoint& start = mark->points.front();
    AnnotationPoint& end = mark->points.back();
    const bool line = mark->tool == AnnotationTool::Line || mark->tool == AnnotationTool::Arrow;
    // Corners, clockwise: start, (end.x, start.y), end, (start.x, end.y).
    const bool startX = handle == 0 || (!line && handle == 3);
    const bool startY = handle == 0 || (!line && handle == 1);
    (startX ? start : end).x = point.x;
    (startY ? start : end).y = point.y;
    ++m_generation;
  }

  bool AnnotationDocument::stepBack(std::deque<Step>& from, std::deque<Step>& to) {
    if (from.empty()) {
      return false;
    }
    Step step = std::move(from.back());
    from.pop_back();
    to.push_back(now(step.undoes));
    while (to.size() > kHistoryLimit) {
      to.pop_front();
    }
    m_annotations = std::move(step.annotations);
    if (step.undoes == Undoes::MarksAndCrop) {
      m_crop = step.crop;
    }
    renumber();
    ++m_generation;
    return true;
  }

  bool AnnotationDocument::undo() { return stepBack(m_undo, m_redo); }

  bool AnnotationDocument::redo() { return stepBack(m_redo, m_undo); }

  void AnnotationDocument::renumber() {
    int count = 0;
    for (auto& annotation : m_annotations) {
      if (annotation.tool == AnnotationTool::Numbering) {
        ++count;
        annotation.text = std::to_string(count);
      }
    }
  }

  void AnnotationDocument::clear() {
    m_annotations.clear();
    m_undo.clear();
    m_redo.clear();
    m_crop.reset();
    m_interactionOpen = false;
    ++m_generation;
  }

  AnnotationRect annotationBounds(const Annotation& annotation) {
    if (annotation.points.empty()) {
      return AnnotationRect{};
    }

    const double halfWidth = annotation.width / 2.0;

    if (annotation.tool == AnnotationTool::Numbering) {
      const AnnotationPoint anchor = annotation.points.front();
      return AnnotationRect{
          .x = anchor.x - halfWidth,
          .y = anchor.y - halfWidth,
          .width = annotation.width,
          .height = annotation.width,
      };
    }

    if (annotation.tool == AnnotationTool::Text) {
      return measureText(annotation);
    }

    if (annotation.tool == AnnotationTool::Blur && annotation.points.size() >= 2) {
      return shapeRect(annotation);
    }

    double minX = annotation.points.front().x;
    double minY = annotation.points.front().y;
    double maxX = minX;
    double maxY = minY;
    for (const auto& point : annotation.points) {
      minX = std::min(minX, point.x);
      minY = std::min(minY, point.y);
      maxX = std::max(maxX, point.x);
      maxY = std::max(maxY, point.y);
    }

    // The arrow head extends past the end point, so grow the box by its reach. A curve stays within its control points.
    if (annotation.tool == AnnotationTool::Arrow && annotation.points.size() >= 2) {
      const AnnotationPoint bend = arrowBend(annotation.points.front(), annotation.points.back());
      minX = std::min(minX, bend.x);
      minY = std::min(minY, bend.y);
      maxX = std::max(maxX, bend.x);
      maxY = std::max(maxY, bend.y);
      const double head = arrowHead(annotation);
      minX -= head;
      minY -= head;
      maxX += head;
      maxY += head;
    }

    return AnnotationRect{
        .x = minX - halfWidth,
        .y = minY - halfWidth,
        .width = (maxX - minX) + annotation.width,
        .height = (maxY - minY) + annotation.width,
    };
  }

  std::vector<AnnotationPoint> annotationHandles(const Annotation& annotation) {
    if (!annotationToolIsShape(annotation.tool) || annotation.points.size() < 2) {
      return {};
    }
    const AnnotationPoint start = annotation.points.front();
    const AnnotationPoint end = annotation.points.back();
    if (annotation.tool == AnnotationTool::Line || annotation.tool == AnnotationTool::Arrow) {
      return {start, end};
    }
    return {start, {.x = end.x, .y = start.y}, end, {.x = start.x, .y = end.y}};
  }

  bool annotationIntersectsSegment(const Annotation& annotation, AnnotationPoint a, AnnotationPoint b, double radius) {
    if (annotation.points.empty()) {
      return false;
    }

    const double reach = radius + (annotation.width / 2.0);

    if (annotation.tool == AnnotationTool::Text) {
      if (annotation.text.empty()) {
        return false;
      }
      const AnnotationRect box = measureText(annotation);
      return segmentIntersectsRect(
          a.x, a.y, b.x, b.y, box.x - radius, box.y - radius, box.x + box.width + radius, box.y + box.height + radius
      );
    }

    if (annotation.tool == AnnotationTool::Numbering) {
      const AnnotationPoint center = annotation.points.front();
      return distanceToSegment(center.x, center.y, a.x, a.y, b.x, b.y) <= reach;
    }

    if (annotationToolIsShape(annotation.tool) && annotation.points.size() >= 2) {
      const AnnotationPoint start = annotation.points.front();
      const AnnotationPoint end = annotation.points.back();
      const double left = std::min(start.x, end.x);
      const double right = std::max(start.x, end.x);
      const double top = std::min(start.y, end.y);
      const double bottom = std::max(start.y, end.y);

      switch (annotation.tool) {
      case AnnotationTool::Arrow: {
        Annotation curve{.tool = AnnotationTool::Brush, .width = annotation.width};
        const AnnotationPoint bend = arrowBend(start, end);
        constexpr int kStretches = 16;
        for (int i = 0; i <= kStretches; ++i) {
          const double t = static_cast<double>(i) / kStretches;
          const double u = 1.0 - t;
          curve.points.push_back(
              {.x = (u * u * start.x) + (2.0 * u * t * bend.x) + (t * t * end.x),
               .y = (u * u * start.y) + (2.0 * u * t * bend.y) + (t * t * end.y)}
          );
        }
        return annotationIntersectsSegment(curve, a, b, radius);
      }
      case AnnotationTool::Line:
        return distanceToSegment(start.x, start.y, a.x, a.y, b.x, b.y) <= reach
            || distanceToSegment(end.x, end.y, a.x, a.y, b.x, b.y) <= reach
            || distanceToSegment(a.x, a.y, start.x, start.y, end.x, end.y) <= reach
            || distanceToSegment(b.x, b.y, start.x, start.y, end.x, end.y) <= reach;
      case AnnotationTool::Blur:
        return segmentIntersectsRect(a.x, a.y, b.x, b.y, left, top, right, bottom);
      case AnnotationTool::Rectangle: {
        const std::array<AnnotationPoint, 2> probes{a, b};
        return std::ranges::any_of(probes, [&](const auto& probe) {
          return distanceToSegment(probe.x, probe.y, left, top, right, top) <= reach
              || distanceToSegment(probe.x, probe.y, right, top, right, bottom) <= reach
              || distanceToSegment(probe.x, probe.y, right, bottom, left, bottom) <= reach
              || distanceToSegment(probe.x, probe.y, left, bottom, left, top) <= reach;
        });
      }
      case AnnotationTool::Circle: {
        const double centerX = (start.x + end.x) / 2.0;
        const double centerY = (start.y + end.y) / 2.0;
        const double radiusX = std::max(std::abs(end.x - start.x) / 2.0, 0.0001);
        const double radiusY = std::max(std::abs(end.y - start.y) / 2.0, 0.0001);
        const std::array<AnnotationPoint, 2> probes{a, b};
        return std::ranges::any_of(probes, [&](const auto& probe) {
          const double nx = (probe.x - centerX) / radiusX;
          const double ny = (probe.y - centerY) / radiusY;
          const double distance = std::abs(std::hypot(nx, ny) - 1.0) * std::min(radiusX, radiusY);
          return distance <= reach;
        });
      }
      default:
        break;
      }
    }

    // Points on a straight stretch of a stroke are left out, so the stretches
    // count, not only the points.
    const auto near = [&](AnnotationPoint p, AnnotationPoint from, AnnotationPoint to) {
      return distanceToSegment(p.x, p.y, from.x, from.y, to.x, to.y) <= reach;
    };
    const std::vector<AnnotationPoint>& points = annotation.points;
    if (near(points.front(), a, b)) {
      return true;
    }
    for (std::size_t i = 1; i < points.size(); ++i) {
      if (near(points[i], a, b) || near(a, points[i - 1], points[i]) || near(b, points[i - 1], points[i])) {
        return true;
      }
    }
    return false;
  }

  AnnotationPoint arrowBend(AnnotationPoint start, AnnotationPoint end) {
    constexpr double kBow = 0.22; // of its length
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    // Always up, as a thrown ball flies; a steep arrow bows to the right.
    const double side = dx >= 0.0 ? 1.0 : -1.0;
    return {
        .x = ((start.x + end.x) / 2.0) + (side * dy * kBow),
        .y = ((start.y + end.y) / 2.0) - (side * dx * kBow),
    };
  }

  double arrowHead(const Annotation& annotation) { return std::max(12.0, annotation.width * 3.5); }

  AnnotationPoint snapAngle45(AnnotationPoint start, AnnotationPoint end) {
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    if (std::abs(dx) < 0.0001 && std::abs(dy) < 0.0001) {
      return end;
    }
    constexpr double kStep = std::numbers::pi / 4.0;
    const double distance = std::hypot(dx, dy);
    const double angle = std::round(std::atan2(dy, dx) / kStep) * kStep;
    return AnnotationPoint{
        .x = start.x + (std::cos(angle) * distance),
        .y = start.y + (std::sin(angle) * distance),
    };
  }

  AnnotationPoint snapSquare(AnnotationPoint start, AnnotationPoint end) {
    const double dx = end.x - start.x;
    const double dy = end.y - start.y;
    if (std::abs(dx) < 0.0001 && std::abs(dy) < 0.0001) {
      return end;
    }
    const double side = std::max(std::abs(dx), std::abs(dy));
    return AnnotationPoint{
        .x = start.x + (dx < 0.0 ? -side : side),
        .y = start.y + (dy < 0.0 ? -side : side),
    };
  }

  bool canSimplifyPoint(AnnotationPoint anchor, AnnotationPoint candidate, AnnotationPoint next, double tolerance) {
    const double segmentX = next.x - anchor.x;
    const double segmentY = next.y - anchor.y;
    const double segmentLength = std::hypot(segmentX, segmentY);
    const double incomingX = candidate.x - anchor.x;
    const double incomingY = candidate.y - anchor.y;
    const double outgoingX = next.x - candidate.x;
    const double outgoingY = next.y - candidate.y;

    if (segmentLength <= 0.0001 || ((incomingX * outgoingX) + (incomingY * outgoingY)) < 0.0) {
      return false;
    }

    const double deviation =
        std::abs((segmentX * (anchor.y - candidate.y)) - ((anchor.x - candidate.x) * segmentY)) / segmentLength;
    return deviation <= tolerance;
  }

  AnnotationRect unionRect(const AnnotationRect& a, const AnnotationRect& b) {
    if (a.width <= 0.0 || a.height <= 0.0) {
      return b;
    }
    if (b.width <= 0.0 || b.height <= 0.0) {
      return a;
    }
    const double left = std::min(a.x, b.x);
    const double top = std::min(a.y, b.y);
    const double right = std::max(a.x + a.width, b.x + b.width);
    const double bottom = std::max(a.y + a.height, b.y + b.height);
    return AnnotationRect{.x = left, .y = top, .width = right - left, .height = bottom - top};
  }

} // namespace markup
