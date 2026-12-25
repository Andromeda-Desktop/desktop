#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace markup {

  enum class AnnotationTool : std::uint8_t {
    Move,
    Brush,
    Highlighter,
    Line,
    Arrow,
    Rectangle,
    Circle,
    Text,
    Numbering,
    Blur,
    Eraser,
    Crop,
  };

  inline constexpr std::size_t kAnnotationToolCount = 12;

  [[nodiscard]] std::string_view annotationToolName(AnnotationTool tool) noexcept;
  [[nodiscard]] std::optional<AnnotationTool> annotationToolFromName(std::string_view name) noexcept;
  // Shapes are two-point drags: {start, end}.
  [[nodiscard]] bool annotationToolIsShape(AnnotationTool tool) noexcept;
  // Tools that never produce an annotation of their own.
  [[nodiscard]] bool annotationToolIsNonDrawing(AnnotationTool tool) noexcept;
  [[nodiscard]] double annotationToolDefaultWidth(AnnotationTool tool) noexcept;

  struct AnnotationPoint {
    double x = 0.0;
    double y = 0.0;
  };

  struct AnnotationColor {
    float r = 0.0F;
    float g = 0.0F;
    float b = 0.0F;
    float a = 1.0F;

    bool operator==(const AnnotationColor&) const = default;
  };

  struct Annotation {
    AnnotationTool tool = AnnotationTool::Brush;
    double width = 6.0; // logical px; Text: font px; Numbering: circle diameter
    AnnotationColor stroke{};
    AnnotationColor fill{.r = 0.0F, .g = 0.0F, .b = 0.0F, .a = 0.0F}; // Rectangle/Circle; a == 0 means no fill
    std::vector<AnnotationPoint> points;
    std::string text;       // Text: content; Numbering: label
    std::uint32_t seed = 0; // Blur: its soft shapes; push() gives each mark its own
  };

  struct AnnotationRect {
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;

    bool operator==(const AnnotationRect&) const = default;
  };

  // Freehand/shape editing model with one undo step per pointer gesture.
  class AnnotationDocument {
  public:
    static constexpr std::size_t kHistoryLimit = 50;

    // What an undo of the interaction brings back.
    enum class Undoes : std::uint8_t { Marks, MarksAndCrop };

    [[nodiscard]] const std::vector<Annotation>& annotations() const noexcept { return m_annotations; }
    [[nodiscard]] std::optional<AnnotationRect> crop() const noexcept { return m_crop; }
    // Part of the undo history only inside an interaction that undoes the crop
    // too.
    void setCrop(std::optional<AnnotationRect> crop);

    void beginInteraction(Undoes undoes = Undoes::Marks);
    void discardInteraction();
    [[nodiscard]] bool interactionOpen() const noexcept { return m_interactionOpen; }
    void endInteraction() noexcept { m_interactionOpen = false; }

    Annotation& push(Annotation annotation);
    [[nodiscard]] Annotation* active();
    // A mark that is already there, to change its color, size or text inside an
    // interaction; call touch() after.
    [[nodiscard]] Annotation* at(std::size_t index);
    void erase(std::size_t index);
    // Removes every annotation the segment touches, topmost first. Returns the
    // number removed.
    std::size_t eraseAlong(AnnotationPoint from, AnnotationPoint to, double radius);
    [[nodiscard]] std::optional<std::size_t> hitTest(AnnotationPoint point, double tolerance) const;
    void offset(std::size_t index, double dx, double dy);
    // Drags one of annotationHandles(); the opposite corner or the other end
    // stays.
    void moveHandle(std::size_t index, std::size_t handle, AnnotationPoint point);

    [[nodiscard]] bool undo();
    [[nodiscard]] bool redo();
    [[nodiscard]] bool canUndo() const noexcept { return !m_undo.empty(); }
    [[nodiscard]] bool canRedo() const noexcept { return !m_redo.empty(); }

    // Relabels Numbering annotations 1..n in list order.
    void renumber();
    void clear();

    // Bumps on every mutation; the overlay compares it to decide on a full
    // re-raster.
    [[nodiscard]] std::uint64_t generation() const noexcept { return m_generation; }
    void touch() noexcept { ++m_generation; }

  private:
    struct Step {
      std::vector<Annotation> annotations;
      std::optional<AnnotationRect> crop;
      Undoes undoes = Undoes::Marks;
    };
    [[nodiscard]] Step now(Undoes undoes) const {
      return {.annotations = m_annotations, .crop = m_crop, .undoes = undoes};
    }
    bool stepBack(std::deque<Step>& from, std::deque<Step>& to);

    std::vector<Annotation> m_annotations;
    std::deque<Step> m_undo;
    std::deque<Step> m_redo;
    std::uint32_t m_pushed = 0;
    std::optional<AnnotationRect> m_crop;
    std::uint64_t m_generation = 0;
    bool m_interactionOpen = false;
  };

  // Bounds include the stroke width and, for Arrow, the head. Text measures
  // through markup::measureText (annotation_raster.h).
  [[nodiscard]] AnnotationRect annotationBounds(const Annotation& annotation);
  // Where a selected mark can be grabbed to change its size: the four corners of
  // a rectangle, circle or blur, clockwise from the first point of its drag, and
  // the two ends of a line or arrow. Other marks only move.
  [[nodiscard]] std::vector<AnnotationPoint> annotationHandles(const Annotation& annotation);
  [[nodiscard]] bool
  annotationIntersectsSegment(const Annotation& annotation, AnnotationPoint a, AnnotationPoint b, double radius);
  // An arrow bows a little: the control point of its curve from start to end.
  [[nodiscard]] AnnotationPoint arrowBend(AnnotationPoint start, AnnotationPoint end);
  // The length of each side of an arrow's head.
  [[nodiscard]] double arrowHead(const Annotation& annotation);
  [[nodiscard]] AnnotationPoint snapAngle45(AnnotationPoint start, AnnotationPoint end);
  [[nodiscard]] AnnotationPoint snapSquare(AnnotationPoint start, AnnotationPoint end);
  // True when `candidate` deviates less than `tolerance` from the anchor..next
  // segment and does not reverse direction, so it can be replaced by `next`
  // instead of appended.
  [[nodiscard]] bool
  canSimplifyPoint(AnnotationPoint anchor, AnnotationPoint candidate, AnnotationPoint next, double tolerance);
  [[nodiscard]] AnnotationRect unionRect(const AnnotationRect& a, const AnnotationRect& b);

} // namespace markup
